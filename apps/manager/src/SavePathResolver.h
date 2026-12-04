#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Manager {

struct SaveLocation {
    uint32_t appId = 0;
    std::string path;
    std::string description; // e.g. "Proton CompatData", "Steam UserData", "Windows AppData"
    bool exists = false;
    // Stable per-location identifier, unique within one LocateSaveDirectories
    // result. Used as the namespace subdirectory in backups:
    // <appid>/<timestamp>/<key>/<relativePath>. Examples: "userdata_<account>",
    // "ufs_<root>", "native_local", "proton_<library>_<sub>", "mac_appsupport".
    std::string key;
};

class SavePathResolver {
public:
    static std::string GetSteamInstallDirectory();
    static std::vector<SaveLocation> LocateSaveDirectories(uint32_t appId);
    // Parses a remotecache.vdf and appends resolved UFS save directories.
    // Public seam so tests can drive VDF resolution without a real Steam install.
    static void ParseRemoteCacheLocations(const std::string& vdfPath, uint32_t appId, const std::string& steamDir,
                                          const std::string& accountId, std::vector<SaveLocation>& locations);
    static std::vector<std::string> ScanSaveFiles(const std::string& saveDir);
    static bool IsCloudSyncEnabled(uint32_t appId);
};

} // namespace Manager
