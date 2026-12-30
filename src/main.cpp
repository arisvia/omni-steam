#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <spdlog/spdlog.h>
#include <string>
#include <string_view>
#include <vector>

#include "OmniPlatform/OmniBuildInfo.h"
#include "OmniPlatform/OmniPlatform.h"

#include "Utils/Config/Config.h"
#include "Utils/Config/LuaConfig.h"
#include "Utils/Metadata/DlcStore.h"
#include "Utils/Metadata/PatternLoader.h"
#include "Utils/Security/AntiCheatGuard.h"

#include "Hook/HookManager.h"
#include "Hook/HookStatus.h"
#include "Hook/Hooks_Package.h"

namespace fs = std::filesystem;
namespace Log {
void Init(const std::string& componentName = "omnisteam_core");
}

namespace {
bool ReplaceFile(const fs::path& destination, std::string_view contents) {
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    if (ec) {
        spdlog::warn("Cannot create status directory {}: {}", destination.parent_path().string(), ec.message());
        return false;
    }

    fs::path temporary = destination;
    // PID alone is not unique: the process-exit writer (DllMain / library
    // destructor) can race the booting init thread, funnelling two different
    // payloads through one scratch file.
    static std::atomic<uint64_t> scratchSequence{0};
    temporary += "." + std::to_string(OmniPlatform::Process::GetCurrentProcessId()) + "." +
                 std::to_string(scratchSequence.fetch_add(1, std::memory_order_relaxed)) + ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) {
            spdlog::warn("Cannot open temporary status file: {}", temporary.string());
            return false;
        }
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        out.flush();
        if (!out) {
            spdlog::warn("Cannot write temporary status file: {}", temporary.string());
            out.close();
            fs::remove(temporary, ec);
            return false;
        }
    }

    fs::rename(temporary, destination, ec);
    if (!ec)
        return true;

    // std::filesystem::rename cannot replace an existing file on Windows.
    std::error_code removeError;
    fs::remove(destination, removeError);
    ec.clear();
    fs::rename(temporary, destination, ec);
    if (!ec)
        return true;

    spdlog::warn("Cannot replace status file {}: {}", destination.string(), ec.message());
    fs::remove(temporary, removeError);
    return false;
}

void UpdateCoreStatus(bool active, const std::string& targetModule = "", size_t luaCount = 0) {
    try {
        const fs::path statusPath = fs::path(OmniPlatform::Paths::GetCacheDirectory()) / "core_status.json";
        if (!active) {
            std::error_code ec;
            fs::remove(statusPath, ec);
            return;
        }

        const auto now =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        const std::string json = HookStatus::BuildCoreStatusJson(
            OmniPlatform::Process::GetCurrentProcessId(), OMNISTEAM_VERSION, OMNISTEAM_GIT_COMMIT, targetModule,
            luaCount, static_cast<int64_t>(now), HookManager::GetHookStates(), PatternLoader::GetResolvedAddresses(),
            HookStatus::SnapshotLayoutProbes());
        ReplaceFile(statusPath, json);
    } catch (const std::exception& ex) {
        spdlog::debug("Failed to update core status: {}", ex.what());
    } catch (...) {
        spdlog::debug("Failed to update core status: unknown error");
    }
}
} // namespace

// Exported standard metadata query symbols
extern "C" {
#if defined(OMNI_PLATFORM_WINDOWS)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const char* OmniSteam_GetVersion() {
    return OMNISTEAM_VERSION;
}

#if defined(OMNI_PLATFORM_WINDOWS)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const char* OmniSteam_GetCommitHash() {
    return OMNISTEAM_GIT_COMMIT;
}
}

static bool IsSteamHostProcess() {
    std::string exePath = OmniPlatform::Process::GetExecutablePath();
    size_t lastSlash = exePath.find_last_of("/\\");
    std::string exeName = (lastSlash != std::string::npos) ? exePath.substr(lastSlash + 1) : exePath;
    exeName = OmniPlatform::Encoding::ToLower(exeName);
    return exeName == "steam.exe" || exeName == "steam" || exeName == "steam_osx";
}

static void InitializeOmniSteam() {
    if (!IsSteamHostProcess()) {
        return; // Never hook into steamwebhelper.exe or helper processes
    }

    // Unbuffered stderr breadcrumb: CI must tell "library never loaded" from
    // "host died before spdlog flushed". Accepted hosts only - every Steam
    // child inherits the preload, an unconditional line buries the signal.
    std::fprintf(stderr, "[omnisteam] attached pid=%u exe=%s\n", OmniPlatform::Process::GetCurrentProcessId(),
                 OmniPlatform::Process::GetExecutablePath().c_str());

    Log::Init();
    spdlog::info("OmniSteam cross-platform core initializing (Version: {}, Commit: {})...", OMNISTEAM_VERSION,
                 OMNISTEAM_GIT_COMMIT);

    std::string exePath = OmniPlatform::Process::GetExecutablePath();
    spdlog::info("Attached Process: {} (PID: {})", exePath, OmniPlatform::Process::GetCurrentProcessId());

    OmniPlatform::Thread::StartDetached([]() {
    // 1. Wait for Steam core module to be loaded by steam.exe
#if defined(OMNI_PLATFORM_WINDOWS)
        const std::string targetModule = "steamclient64.dll";
#elif defined(OMNI_PLATFORM_MACOS)
        const std::string targetModule = "steamclient.dylib";
#else
        const std::string targetModule = "steamclient.so";
#endif

        // The deadline must work WITHOUT configuration: SteamRT's
        // pressure-vessel scrubs the env entering the container, so an override
        // only reaches processes outside it. The default must outlast a cold CI
        // bootstrap (measured: Steam's own update check still running 2 minutes
        // after the old 60s deadline fired). Poll 100ms for the first 10s
        // (interactive launches map immediately), then 1s: the probe parses
        // /proc/self/maps - minutes of 100ms polling is pure churn.
        int deadlineMs = 600000;
        if (const char* envWait = std::getenv("OMNISTEAM_TARGET_MODULE_WAIT_SECONDS")) {
            const int seconds = std::atoi(envWait);
            if (seconds > 0 && seconds <= 3600) {
                deadlineMs = seconds * 1000;
            }
        }
        spdlog::info("Waiting for target module {} to load (max {}s)...", targetModule, deadlineMs / 1000);
        int waitedMs = 0;
        while (!OmniPlatform::DynamicLibrary::GetLoadedModule(targetModule)) {
            if (waitedMs >= deadlineMs) {
                break;
            }
            const int stepMs = (waitedMs < 10000) ? 100 : 1000;
            OmniPlatform::Thread::Sleep(stepMs);
            waitedMs += stepMs;
        }
        if (!OmniPlatform::DynamicLibrary::GetLoadedModule(targetModule)) {
            spdlog::error("Target module {} did not load within {}ms; aborting hook initialization", targetModule,
                          waitedMs);
            return;
        }
        spdlog::info("Target module {} ready (waited {}ms)", targetModule, waitedMs);

        // 2. Load Configuration, Security Guard, DLC Metadata Cache, and Pattern Signatures
        Config::Load(OmniPlatform::Paths::GetConfigPath());
        Security::AntiCheatGuard::Initialize();
        Metadata::DlcStore::Initialize();
        PatternLoader::Initialize();

        // 3. Parse Lua unlock scripts and watch for hot reloads (deduplicated)
        std::set<std::string> watchDirSet;
        auto luaDirs = OmniPlatform::Paths::GetCandidateLuaDirectories();
        for (const auto& dir : luaDirs) {
            if (fs::exists(dir)) {
                spdlog::info("Scanning Lua directory: {}", dir);
                LuaConfig::ParseDirectory(dir);
                watchDirSet.insert(fs::weakly_canonical(fs::path(dir)).generic_string());
            }
        }

        for (const auto& p : Config::GetLuaPaths()) {
            if (fs::exists(p)) {
                watchDirSet.insert(fs::weakly_canonical(fs::path(p)).generic_string());
            }
        }

        std::vector<std::string> watchDirs(watchDirSet.begin(), watchDirSet.end());
        if (!watchDirs.empty()) {
            OmniPlatform::DirectoryWatch::StartWatch(watchDirs, [watchDirs](const std::string& path, bool isDir) {
                static std::mutex reloadMutex;
                static auto lastReloadAt = std::chrono::steady_clock::time_point::min();
                if (!isDir && path.ends_with(".lua")) {
                    // Batch-burst guard: coalesce many .lua writes arriving in one burst
                    // without dropping the trailing write of a burst.
                    std::lock_guard<std::mutex> lock(reloadMutex);
                    const auto nowT = std::chrono::steady_clock::now();
                    if (nowT - lastReloadAt < std::chrono::milliseconds(250)) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    }
                    lastReloadAt = std::chrono::steady_clock::now();
                    spdlog::info("Hot reload: Lua configuration modified ({}), refreshing in-memory licenses...", path);
                    LuaConfig::ReloadDirectories(watchDirs);
                    Hooks_Package::NotifyLicenseChanged(); // schedules delta on a Steam thread
                }
            });
        }
        // 4. Install Detour Hooks
        HookManager::InstallHooks();
#if defined(OMNI_PLATFORM_WINDOWS)
        // Clean .bak files left behind when the previous Core DLL was hot-replaced
        // while locked by an older Steam process. This process loaded the new DLL,
        // so unmapped .bak files can now be deleted.
        OmniPlatform::Thread::StartDetached([]() {
            OmniPlatform::Thread::Sleep(10000);
            const std::string steamDir = OmniPlatform::Paths::GetSteamInstallPath();
            if (steamDir.empty())
                return;
            std::error_code ec;
            for (const auto& entry : fs::directory_iterator(steamDir, ec)) {
                const std::string name = entry.path().filename().string();
                if (name.rfind("libomnisteam.dll.bak", 0) == 0 || name.rfind("dwmapi.dll.bak", 0) == 0 ||
                    name.rfind("xinput1_4.dll.bak", 0) == 0) {
                    std::error_code remEc;
                    fs::remove(entry.path(), remEc);
                }
            }
        });
#endif
        OmniPlatform::Thread::StartDetached([targetModule]() {
            for (;;) {
                UpdateCoreStatus(true, targetModule, LuaConfig::GetUnlockedApps().size());
                OmniPlatform::Thread::Sleep(1000);
            }
        });
    });
}

#if defined(OMNI_PLATFORM_WINDOWS)
#include <windows.h>
BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID /*lpReserved*/) {
    if (dwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        InitializeOmniSteam();
    }
    // ponytail: leaving detours until teardown avoids rewriting live Steam code
    // under DllMain's loader lock; CoreInstaller invalidates the stale PID. Add
    // an explicit shutdown hook if DLL hot-unload is ever required.
    return TRUE;
}
#elif defined(OMNI_PLATFORM_LINUX) || defined(OMNI_PLATFORM_MACOS)
__attribute__((constructor)) static void LibraryInit() {
    InitializeOmniSteam();
}
#endif
