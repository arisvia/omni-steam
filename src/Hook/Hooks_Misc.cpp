#include "Hooks_Misc.h"

#include <fstream>
#if defined(OMNI_PLATFORM_WINDOWS)
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <spdlog/spdlog.h>
#include <string>

#include "OmniPlatform/OmniPaths.h"
#include "OmniPlatform/OmniPlatform.h"
#include "OmniPlatform/SteamTypes.h"

#include "Utils/Config/LuaConfig.h"
#include "Utils/Metadata/PatternLoader.h"
#include "Utils/Process/ProcessInjector.h"

#include "Hook/HookMacros.h"
#include "Hook/Hooks_Package.h"

namespace fs = std::filesystem;

namespace {

std::atomic<AppId_t> g_OnlineFixRealAppId{0};
std::atomic<AppId_t> g_activeRunningAppId{0};
// Claimed PIDs: overlapping SpawnProcess events / duplicate watchers never double-inject.
std::mutex g_attemptedMutex;
std::set<uint32_t> g_attemptedPids;

bool ClaimPid(uint32_t pid) {
    std::lock_guard<std::mutex> lock(g_attemptedMutex);
    return g_attemptedPids.insert(pid).second;
}

void MonitorGameLifecycle(AppId_t appId, const char* exePath) {
    if (appId == 0 || !exePath)
        return;

    std::string exeName = fs::path(exePath).filename().string();
    if (exeName.empty()) {
        return;
    }

    const bool hasAppModules = !LuaConfig::GetInjectModules(appId).empty();
    const bool hasGlobalModules = !LuaConfig::GetInjectModules(0).empty();
    const bool needsInject = hasAppModules || hasGlobalModules;

    auto baseline = OmniPlatform::Process::FindProcessIdsByName(exeName);

    OmniPlatform::Thread::StartDetached([appId, exeName, baseline, needsInject]() {
        constexpr int kMaxPolls = 75; // ~15s at 200ms intervals
        OmniPlatform::Thread::Sleep(500);
        uint32_t targetPid = 0;
        for (int i = 0; i < kMaxPolls; ++i) {
            for (uint32_t pid : OmniPlatform::Process::FindProcessIdsByName(exeName)) {
                if (std::find(baseline.begin(), baseline.end(), pid) != baseline.end())
                    continue;
                if (!ClaimPid(pid))
                    return;
                targetPid = pid;
                if (needsInject) {
                    Process::ProcessInjector::InjectForApp(appId, pid);
                }
                break;
            }
            if (targetPid != 0)
                break;
            OmniPlatform::Thread::Sleep(200);
        }

        if (targetPid == 0) {
            return;
        }

#if defined(OMNI_PLATFORM_WINDOWS)
        HANDLE hProc = OpenProcess(SYNCHRONIZE, FALSE, targetPid);
        if (hProc) {
            WaitForSingleObject(hProc, INFINITE);
            CloseHandle(hProc);
        }
#else
        while (OmniPlatform::Process::IsProcessRunning(targetPid)) {
            OmniPlatform::Thread::Sleep(1000);
        }
#endif

        if (g_activeRunningAppId.load() == appId) {
            g_activeRunningAppId.store(0);
        }
        spdlog::info("Hooks_Misc: Game process '{}' (AppID {}, PID {}) terminated", exeName, appId, targetPid);

        // 1. Event file in <cache>/events/game_exit/ for the daemon to consume
        bool eventWritten = false;
        try {
            std::string eventsDir =
                (fs::path(OmniPlatform::Paths::GetCacheDirectory()) / "events" / "game_exit").generic_string();
            fs::create_directories(eventsDir);
            std::string eventPath = eventsDir + "/" + std::to_string(appId) + "_" + std::to_string(targetPid) + ".json";
            std::ofstream out(eventPath, std::ios::trunc);
            if (out) {
                out << "{\"appId\":" << appId << ",\"pid\":" << targetPid << ",\"timestamp\":" << std::time(nullptr)
                    << "}\n";
                eventWritten = true;
                spdlog::info("Hooks_Misc: Emitted game exit event file: {}", eventPath);
            }
        } catch (...) {
        }

        // 2. CLI fallback: with an event file written, delay and let the manager dedupe via
        //    --if-stale so one exit does not produce two sequential backups.
        std::string managerExe = OmniPlatform::Paths::GetManagerExecutablePath();
        if (!managerExe.empty()) {
            if (eventWritten) {
                OmniPlatform::Thread::Sleep(8000);
            }
            std::string cmd = "\"" + managerExe + "\" backup " + std::to_string(appId) + " --silent";
            if (eventWritten) {
                cmd += " --if-stale 30";
            }
#if defined(OMNI_PLATFORM_WINDOWS)
            STARTUPINFOA si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                               &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                spdlog::info("Hooks_Misc: Dispatched silent cloud save backup for AppID {} via fallback process",
                             appId);
            }
#else
            std::string bgCmd = cmd + " >/dev/null 2>&1 &";
            std::system(bgCmd.c_str());
            spdlog::info("Hooks_Misc: Dispatched silent cloud save backup for AppID {}", appId);
#endif
        }
    });
}

HOOK_FUNC(SpawnProcess, void*, void* pCUser, const char* pExePath, const char* pCommandLine, const char* pWorkingDir,
          CGameID* pGameID, void* a6, void* a7, void* a8, void* a9, void* a10, void* a11, void* a12, void* a13,
          void* a14, void* a15) {
    AppId_t realAppId = pGameID ? pGameID->AppID() : 0;
    if (realAppId != 0) {
        g_activeRunningAppId.store(realAppId);
    }
    if (pGameID && pCommandLine && std::strstr(pCommandLine, "-onlinefix")) {
        g_OnlineFixRealAppId.store(realAppId);
        pGameID->SetAppID(kOnlineFixAppId);
        spdlog::info("Hooks_Misc: SpawnProcess detected -onlinefix! Spoofing AppID {} -> {}", realAppId,
                     kOnlineFixAppId);
    } else {
        g_OnlineFixRealAppId.store(0);
    }

    void* result = oSpawnProcess ? oSpawnProcess(pCUser, pExePath, pCommandLine, pWorkingDir, pGameID, a6, a7, a8, a9,
                                                 a10, a11, a12, a13, a14, a15)
                                 : nullptr;
    MonitorGameLifecycle(realAppId, pExePath);
    return result;
}
HOOK_FUNC(OptedInMask, int64_t, void* pThis, AppId_t appId) {
    if (appId == kOnlineFixAppId) {
        AppId_t realAppId = g_OnlineFixRealAppId.load();
        if (realAppId != 0) {
            spdlog::debug("Hooks_Misc: OptedInMask rerouting AppID {} -> {} for native controller and overlay support",
                          appId, realAppId);
            appId = realAppId;
        }
    }
    return oOptedInMask ? oOptedInMask(pThis, appId) : 0;
}

// Entry past Valve's hot-patch thunk: its `jcc rel8` guard is what funchook refuses
// to relocate ("Could not fix ip-relative address. The size is not 32."), as encoded
// by both current Linux builds. Derivation publishes OptedInMaskImpl only after
// proving the thunk rewrites rdi and tail-calls (esi still carries the app id).
// Three params: the implementation reads edx; dropping it feeds Steam garbage.
HOOK_FUNC(OptedInMaskImpl, int64_t, void* pCache, AppId_t appId, int64_t a3) {
    if (appId == kOnlineFixAppId) {
        AppId_t realAppId = g_OnlineFixRealAppId.load();
        if (realAppId != 0) {
            spdlog::debug("Hooks_Misc: OptedInMask(impl) rerouting AppID {} -> {}", appId, realAppId);
            appId = realAppId;
        }
    }
    return oOptedInMaskImpl ? oOptedInMaskImpl(pCache, appId, a3) : 0;
}

} // namespace

namespace {

// ProcessPendingLicenseUpdates blocks until every Package 0 entry has appinfo, but
// Steam denies PICS tokens for client-side-only injected ids, so their appinfo stays
// a placeholder and unlocked games never appear. bSkipFlag makes Steam treat them
// like PICS unknown_appids and lets the pipeline finish.
// Trampoline is oGetOrAddAppDataHook (HOOK_FUNC + ATTACH_HOOK); a RESOLVE_FUNC
// pointer stays null here and turns every appinfo lookup into a hard client exit.
HOOK_FUNC(GetOrAddAppDataHook, CAppData*, void* pCache, AppId_t appId, bool bCreate) {
    CAppData* pData = oGetOrAddAppDataHook ? oGetOrAddAppDataHook(pCache, appId, bCreate) : nullptr;
    // Order matters: lock-free unresolved check first; the mutex-taking injected-set lookup stays rare.
    if (pData && !bCreate && pData->IsUnresolvedAppInfo() && Hooks_Package::IsInjectedAppId(appId)) {
        spdlog::debug("Hooks_Misc: GetOrAddAppData app {} unresolved -> setting skip flag (license unlock path)",
                      appId);
        pData->bSkipFlag = true;
    }
    return pData;
}

} // namespace

namespace Hooks_Misc {

void Install() {
    INSTALL_RESOLVED_HOOK("Hooks_Misc", "SpawnProcess", SpawnProcess);

    uintptr_t fnOptedIn = PatternLoader::GetFunctionAddress("OptedInMask");
    if (fnOptedIn) {
        ATTACH_HOOK(fnOptedIn, OptedInMask);
        if (HookManager::IsHookActive("OptedInMask")) {
            spdlog::info("Hooks_Misc: Successfully installed OptedInMask hook at {:p}",
                         reinterpret_cast<void*>(fnOptedIn));
        } else {
            spdlog::warn("Hooks_Misc: OptedInMask thunk at {:p} cannot be relocated; trying the implementation entry",
                         reinterpret_cast<void*>(fnOptedIn));
        }
    } else {
        spdlog::warn("Hooks_Misc: OptedInMask signature not resolved");
    }
    if (!HookManager::IsHookActive("OptedInMask")) {
        uintptr_t fnImpl = PatternLoader::GetFunctionAddress("OptedInMaskImpl");
        if (fnImpl) {
            oOptedInMaskImpl = reinterpret_cast<OptedInMaskImpl_t>(fnImpl);
            bool implAttached = OmniPlatform::Detour::Attach(reinterpret_cast<void**>(&oOptedInMaskImpl),
                                                             reinterpret_cast<void*>(hOptedInMaskImpl));
            // Report under the canonical name: the gate tracks behaviour, not the entry.
            HookManager::SetHookActive("OptedInMask", implAttached);
            if (implAttached) {
                spdlog::info("Hooks_Misc: Installed OptedInMask via implementation entry at {:p}",
                             reinterpret_cast<void*>(fnImpl));
            } else {
                spdlog::warn("Hooks_Misc: OptedInMask implementation hook failed at {:p}",
                             reinterpret_cast<void*>(fnImpl));
            }
        } else if (fnOptedIn == 0) {
            HookManager::SetHookActive("OptedInMask", false);
        }
    }

    INSTALL_RESOLVED_HOOK("Hooks_Misc", "GetOrAddAppData", GetOrAddAppDataHook);
}

void Uninstall() {
    uintptr_t fnSpawn = PatternLoader::GetFunctionAddress("SpawnProcess");
    if (fnSpawn) {
        DETACH_HOOK(fnSpawn, SpawnProcess);
    }
    uintptr_t fnOptedIn = PatternLoader::GetFunctionAddress("OptedInMask");
    if (fnOptedIn) {
        DETACH_HOOK(fnOptedIn, OptedInMask);
    }
    if (oOptedInMaskImpl != nullptr) {
        DETACH_HOOK(PatternLoader::GetFunctionAddress("OptedInMaskImpl"), OptedInMaskImpl);
    }
    uintptr_t fnAppData = PatternLoader::GetFunctionAddress("GetOrAddAppData");
    if (fnAppData) {
        DETACH_HOOK(fnAppData, GetOrAddAppDataHook);
    }
}

AppId_t GetActiveAppId() {
    return g_activeRunningAppId.load();
}

} // namespace Hooks_Misc
