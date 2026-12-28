#include "CoreInstaller.h"

#include "DownloadVerifier.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <spdlog/spdlog.h>
#include <string>
#include <utility>
#include <vector>

#include "OmniPlatform/JsonField.h"
#include "OmniPlatform/OmniBuildInfo.h"
#include "OmniPlatform/OmniEndpoints.h"
#include "OmniPlatform/OmniPlatform.h"

namespace fs = std::filesystem;

namespace Manager {
namespace {

#if defined(OMNI_PLATFORM_WINDOWS)
// Marks a Steam root whose dwmapi.dll / xinput1_4.dll were placed by this
// installer. dwmapi.dll is a name other tools also claim there, so uninstall
// only deletes it when this marker proves ownership. Every use sits inside a
// Windows guard, so the definition does too: outside it, the Linux and macOS
// legs see an unused constant and clang-tidy promotes that to an error via
// WarningsAsErrors: 'clang-diagnostic-*'.
constexpr const char* kDwmapiOwnershipMarker = "omnisteam-core.marker";
#endif

// Copies harvested signature TOMLs (tools/harvest_signatures.py output) from
// a deployment sibling directory into the cache so PatternLoader can consume
// them on the next Steam start.
void SyncSignatureFiles() {
    std::vector<std::string> searchDirs = {
        "signatures",
        "lib/signatures",
        "bin/signatures",
        (fs::path(OmniPlatform::Process::GetExecutablePath()).parent_path() / "signatures").generic_string(),
    };

    std::string targetDir = (fs::path(OmniPlatform::Paths::GetCacheDirectory()) / "signatures").generic_string();
    size_t copied = 0;

    for (const auto& dir : searchDirs) {
        std::error_code ec;
        if (!fs::exists(dir, ec))
            continue;
        // Repository layout is signatures/<platform>/<hash16>.toml (matching the
        // CDN layout PatternLoader's remote tier fetches from), so iteration must
        // be recursive and preserve the relative platform subdirectory.
        for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".toml")
                continue;
            try {
                std::string rel = fs::relative(entry.path(), dir).generic_string();
                std::string destination = (fs::path(targetDir) / rel).generic_string();
                fs::create_directories(fs::path(destination).parent_path());
                if (fs::copy_file(entry.path(), destination, fs::copy_options::overwrite_existing)) {
                    ++copied;
                }
            } catch (...) {
            }
        }
    }

    if (copied > 0) {
        spdlog::info("CoreInstaller: Deployed {} signature file(s) to {}", copied, targetDir);
    }
}
} // namespace

CoreStatusInfo CoreInstaller::GetStatus() {
    CoreStatusInfo info;
    info.steamInstallPath = OmniPlatform::Paths::GetSteamInstallPath();

#if defined(OMNI_PLATFORM_WINDOWS)
    // dwmapi.dll is the default entry point; xinput1_4.dll is an optional
    // fallback that is only built on request. Either proxy alongside the core
    // counts as installed, so an xinput-only deployment still reports true.
    std::string coreDll = (fs::path(info.steamInstallPath) / "libomnisteam.dll").generic_string();
    std::string dwmapiDll = (fs::path(info.steamInstallPath) / "dwmapi.dll").generic_string();
    std::string xinputDll = (fs::path(info.steamInstallPath) / "xinput1_4.dll").generic_string();
    info.installed = fs::exists(coreDll) || fs::exists(dwmapiDll) || fs::exists(xinputDll);
#elif defined(OMNI_PLATFORM_MACOS)
    std::string coreDylib = (fs::path(info.steamInstallPath) / "libomnisteam.dylib").generic_string();
    info.installed = fs::exists(coreDylib);
#else
    std::string coreSo = (fs::path(info.steamInstallPath) / "ubuntu12_64" / "libomnisteam.so").generic_string();
    info.installed = fs::exists(coreSo);
#endif

    // Read live heartbeat status if available
    std::string cacheDir = OmniPlatform::Paths::GetCacheDirectory();
    std::string statusJsonPath = (fs::path(cacheDir) / "core_status.json").generic_string();
    if (fs::exists(statusJsonPath)) {
        std::ifstream in(statusJsonPath);
        std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!json.empty()) {
            namespace Json = OmniPlatform::JsonField;
            info.active = Json::GetBool(json, "active");
            info.livePid = static_cast<uint32_t>(Json::GetUint(json, "pid"));
            info.installedVersion = Json::GetString(json, "version");
            info.installedCommit = Json::GetString(json, "commit");
            info.targetModule = Json::GetString(json, "targetModule");
            info.lastHeartbeat = Json::GetUint(json, "timestamp");

            // The core publishes the legacy hook flags inside "hooks" only
            // (BuildCoreStatusJson); read them from that map, not the root.
            const std::string hooks = Json::ObjectText(json, "hooks");
            info.checkAppOwnershipHook = Json::GetBool(hooks, "CheckAppOwnership");
            info.configStoreHook = Json::GetBool(hooks, "ConfigStore_GetBinary");
            info.ipcHook = Json::GetBool(hooks, "IPCProcessMessage");
            info.hooks = Json::GetBoolMap(json, "hooks");
            info.anchors = Json::GetStringMap(json, "anchors");
            info.layout = Json::GetUintMap(json, "layout");
        }
    }

    // Invalidate stale status if the target process is no longer alive
    if (info.active && (info.livePid == 0 || !OmniPlatform::Process::IsProcessRunning(info.livePid))) {
        info.active = false;
        info.livePid = 0;
        info.checkAppOwnershipHook = false;
        info.configStoreHook = false;
        info.ipcHook = false;
        info.hooks.clear();
        info.anchors.clear();
        info.layout.clear();
        std::error_code ec;
        fs::remove(statusJsonPath, ec);
    }

    if (info.installedVersion.empty() && info.installed) {
        info.installedVersion = OMNISTEAM_VERSION;
        info.installedCommit = OMNISTEAM_GIT_COMMIT;
    }

    return info;
}

std::string CoreInstaller::GetLatestRemoteVersion(const std::string& channel) {
    if (channel == "nightly") {
        return "nightly-latest";
    }

    std::string apiUrl = OmniEndpoints::GitHub::kApiReleasesLatest;
    auto resp = OmniPlatform::Http::Get(apiUrl, 4000);
    if (resp.statusCode == 200 && !resp.body.empty()) {
        std::string tag = OmniPlatform::JsonField::GetString(resp.body, "tag_name");
        if (!tag.empty()) {
            return tag;
        }
    }
    return OMNISTEAM_VERSION;
}

InstallResult CoreInstaller::InstallCore(const std::string& channel) {
    // The nightly channel has no producer: no workflow publishes a `nightly`
    // branch or nightly assets, so every URL below would 404 and the user
    // would only see a generic download failure. Fail fast with the truth.
    if (channel == "nightly") {
        return {false, "Nightly 渠道暂未开放（没有发布流水线产出每夜构建）。请使用默认 release 渠道，"
                       "或从本地构建产物安装。"};
    }

    std::string steamPath = OmniPlatform::Paths::GetSteamInstallPath();
    if (steamPath.empty() || !fs::exists(steamPath)) {
        spdlog::error("CoreInstaller: Target Steam install path does not exist: {}", steamPath);
        return {false, "未检测到有效的 Steam 安装目录，请确认 Steam 客户端已安装并至少运行过一次。"};
    }

    spdlog::info("CoreInstaller: Initiating Core installation (channel: {}) to {}", channel, steamPath);

    // Determine candidate platform asset names
    std::vector<std::string> assetCandidates;
#if defined(OMNI_PLATFORM_WINDOWS)
    assetCandidates = {"omnisteam-core-windows-x64.zip", "omnisteam-windows-latest-x86_64.zip",
                       "omnisteam-core-windows.zip"};
#elif defined(OMNI_PLATFORM_MACOS)
    assetCandidates = {"omnisteam-core-macos-universal.tar.gz", "omnisteam-core-macos-arm64.tar.gz",
                       "omnisteam-macos-latest-arm64.tar.gz", "omnisteam-core-macos.tar.gz"};
#else
    assetCandidates = {"omnisteam-core-linux-x64.tar.gz", "omnisteam-ubuntu-latest-x86_64.tar.gz",
                       "omnisteam-core-linux.tar.gz"};
#endif

    // 1. Check local sibling binary files first (for developer or manual unpacked builds)
#if defined(OMNI_PLATFORM_WINDOWS)
    std::vector<std::string> localSearchDirs = {
        ".",
        "lib",
        "bin",
        "Release",
        "build/bin/Release",
        "build/bin/Debug",
        "build/lib",
        "cmake-build-debug",
        "cmake-build-release",
        (fs::path(OmniPlatform::Process::GetExecutablePath()).parent_path()).generic_string()};
    for (const auto& d : localSearchDirs) {
        std::string coreDll = (fs::path(d) / "libomnisteam.dll").generic_string();
        // dwmapi.dll is the required entry point (static import of SteamUI.dll,
        // resolved during UI bring-up). xinput1_4.dll is only built when
        // OMNISTEAM_BUILD_XINPUT_PROXY is on, so its absence is normal and must
        // not fail the deployment.
        std::string dwmapiDll = (fs::path(d) / "dwmapi.dll").generic_string();
        std::string xinputDll = (fs::path(d) / "xinput1_4.dll").generic_string();
        std::error_code existsError;
        if (!fs::exists(coreDll, existsError) || existsError || !fs::exists(dwmapiDll, existsError) || existsError) {
            continue;
        }

        std::error_code copyError;
        fs::copy_file(coreDll, fs::path(steamPath) / "libomnisteam.dll", fs::copy_options::overwrite_existing,
                      copyError);
        if (copyError)
            return {false, "Failed to deploy local Core: " + copyError.message()};
        fs::copy_file(dwmapiDll, fs::path(steamPath) / "dwmapi.dll", fs::copy_options::overwrite_existing, copyError);
        if (copyError)
            return {false, "Failed to deploy local dwmapi proxy: " + copyError.message()};

        std::string entryPoints = "dwmapi.dll";
        existsError.clear();
        if (fs::exists(xinputDll, existsError) && !existsError) {
            fs::copy_file(xinputDll, fs::path(steamPath) / "xinput1_4.dll", fs::copy_options::overwrite_existing,
                          copyError);
            if (copyError)
                return {false, "Failed to deploy local xinput1_4 proxy: " + copyError.message()};
            entryPoints += " + xinput1_4.dll";
        }

        // Record ownership so UninstallCore knows it may delete dwmapi.dll.
        {
            std::ofstream markerOut((fs::path(steamPath) / kDwmapiOwnershipMarker).generic_string(), std::ios::trunc);
            markerOut << "omnisteam";
        }

        SyncSignatureFiles();
        spdlog::info("CoreInstaller: Successfully deployed local Core binaries from {} to {}", d, steamPath);
        return {true, "已成功从本地构建产物 (" + d + ") 部署 Core 拦截引擎 (libomnisteam.dll + " + entryPoints +
                          ") 到 Steam 目录！"};
    }
#endif

    // 2. Fetch from GitHub releases with automatic fallback URLs and archive
    //    extraction. Only release assets exist: binaries are never committed to
    //    main/nightly branches, so raw-branch fallbacks would always 404.
    for (const auto& assetName : assetCandidates) {
        std::vector<std::string> downloadSources;
        downloadSources.push_back(std::string(OmniEndpoints::GitHub::kReleasesLatestDownload) + assetName);
        downloadSources.push_back(std::string(OmniEndpoints::GitHub::kReleasesDownloadBase) + "v" +
                                  std::string(OMNISTEAM_VERSION) + "/" + assetName);
        for (const auto& downloadUrl : downloadSources) {
            spdlog::info("CoreInstaller: Downloading Core asset from {}", downloadUrl);
            auto resp = OmniPlatform::Http::Get(downloadUrl, 30000);
            if (resp.statusCode == 200 && !resp.body.empty()) {
                std::string rejection;
                if (!VerifyDownloadChecksumIfPublished(downloadUrl, resp.body, &rejection)) {
                    spdlog::warn("CoreInstaller: Rejecting asset from {} ({})", downloadUrl, rejection);
                    continue;
                }
                std::string tempPackage =
                    (fs::path(OmniPlatform::Paths::GetCacheDirectory()) / assetName).generic_string();
                std::ofstream out(tempPackage, std::ios::binary | std::ios::trunc);
                if (!out) {
                    spdlog::warn("CoreInstaller: Cannot create package {}", tempPackage);
                    continue;
                }
                out.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
                out.close();
                if (!out) {
                    std::error_code removeError;
                    fs::remove(tempPackage, removeError);
                    spdlog::warn("CoreInstaller: Failed to persist package {}", tempPackage);
                    continue;
                }
                spdlog::info("CoreInstaller: Core package downloaded ({} bytes). Saved to {}", resp.body.size(),
                             tempPackage);

                // Automatically unpack archive into target Steam directory
#if defined(OMNI_PLATFORM_WINDOWS)
                std::string unpackCmd =
                    "tar -xf \"" + tempPackage + "\" -C \"" + steamPath +
                    "\" 2>nul || powershell -NoProfile -ExecutionPolicy Bypass -Command \"Expand-Archive -Path '" +
                    tempPackage + "' -DestinationPath '" + steamPath + "' -Force\"";
#else
                std::string unpackCmd = "tar -xzf \"" + tempPackage + "\" -C \"" + steamPath + "\" 2>/dev/null";
#endif
                int unpackResult = std::system(unpackCmd.c_str());
                spdlog::info("CoreInstaller: Archive extraction executed (result: {})", unpackResult);
                if (unpackResult != 0) {
                    spdlog::warn("CoreInstaller: Failed to unpack {}, trying the next download source", downloadUrl);
                    continue;
                }
#if defined(OMNI_PLATFORM_WINDOWS)
                // An extracted archive is this installer's deployment too, so
                // mark ownership for UninstallCore before reporting success.
                {
                    std::ofstream markerOut((fs::path(steamPath) / kDwmapiOwnershipMarker).generic_string(),
                                            std::ios::trunc);
                    markerOut << "omnisteam";
                }
#endif
                SyncSignatureFiles();
                return {true, "已成功从远程下载并解压部署 OmniSteam Core 引擎到 Steam 目录！"};
            }
        }
    }

    spdlog::warn("CoreInstaller: All remote asset candidate downloads failed");
    return {false, "未检测到远程每夜版资产（GitHub 仓库暂未发布 Release 产物）。如为本地源码开发，请先在 build/ "
                   "目录编译生成 Core 动态库 (libomnisteam.dll) 与注入入口 (dwmapi.dll) 后点击安装。"};
}

bool CoreInstaller::UninstallCore() {
    std::string steamPath = OmniPlatform::Paths::GetSteamInstallPath();
    if (steamPath.empty() || !fs::exists(steamPath)) {
        return false;
    }

    spdlog::info("CoreInstaller: Uninstalling Core from {}", steamPath);
    bool removedAny = false;

#if defined(OMNI_PLATFORM_WINDOWS)
    // dwmapi.dll is a name another tool may also claim in the Steam root, so it
    // is removed only when the install marker proves this installer put it
    // there. libomnisteam.dll is unambiguous and always removed.
    const std::string marker = (fs::path(steamPath) / kDwmapiOwnershipMarker).generic_string();
    std::vector<std::string> files = {"libomnisteam.dll"};
    std::error_code markerError;
    if (fs::exists(marker, markerError) && !markerError) {
        files.push_back("dwmapi.dll");
        files.push_back("xinput1_4.dll");
    }
    for (const auto& f : files) {
        std::string p = (fs::path(steamPath) / f).generic_string();
        if (fs::exists(p)) {
            try {
                fs::remove(p);
                removedAny = true;
                spdlog::info("CoreInstaller: Removed {}", p);
            } catch (...) {
            }
        }
    }
    if (fs::exists(marker, markerError) && !markerError) {
        std::error_code removeError;
        if (fs::remove(marker, removeError) && !removeError) {
            spdlog::info("CoreInstaller: Removed {}", marker);
        }
    }
#elif defined(OMNI_PLATFORM_MACOS)
    std::string dylibPath = (fs::path(steamPath) / "libomnisteam.dylib").generic_string();
    if (fs::exists(dylibPath)) {
        std::error_code removeError;
        const bool removed = fs::remove(dylibPath, removeError);
        removedAny = removedAny || (removed && !removeError);
    }
#else
    std::string soPath = (fs::path(steamPath) / "ubuntu12_64" / "libomnisteam.so").generic_string();
    if (fs::exists(soPath)) {
        std::error_code removeError;
        const bool removed = fs::remove(soPath, removeError);
        removedAny = removedAny || (removed && !removeError);
    }
#endif

    return removedAny;
}

} // namespace Manager
