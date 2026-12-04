#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Manager {

struct UnlockGameSpec {
    uint32_t appId = 0;
    std::string gameName;
    std::vector<uint32_t> dlcAppIds;
    std::unordered_map<uint32_t, uint32_t> depotOwners;
    std::string accessToken;
    uint32_t customManifestDepotId = 0;
    std::string customManifestGid;
    std::unordered_map<uint32_t, std::string> depotManifestIds;
    std::string depotKeyHex;
    std::string appTicketHex;
    std::string eTicketHex;
    std::unordered_map<uint32_t, std::string> depotKeys;
};

struct ScriptFileInfo {
    std::string fileName;
    std::string fullPath;
    uint32_t primaryAppId = 0;
    std::string title;
    size_t fileSize = 0;
    bool enabled = true;
};

class ScriptManager {
public:
    static std::vector<std::string> GetCandidateLuaDirectories();
    static std::string GetDefaultLuaDirectory();
    static bool IsManagedScriptPath(const std::string& filePath);
    static std::string GenerateLuaScript(const UnlockGameSpec& spec);
    static bool SaveGameUnlock(const UnlockGameSpec& spec, const std::string& targetDir = "");
    static bool EnsureAppManifest(uint32_t appId, const std::string& appName = "");
    static std::vector<ScriptFileInfo> ListScripts(const std::string& targetDir = "");
    static bool ToggleScript(const std::string& filePath, bool enable);
    static bool DeleteScript(const std::string& filePath);
};

} // namespace Manager
