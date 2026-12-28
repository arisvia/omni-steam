#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace LuaConfig {
void ParseDirectory(const std::string& dirPath);
void ReloadDirectories(const std::string& dirPath);
void ReloadDirectories(const std::vector<std::string>& dirPaths);
void ParseFile(const std::string& filePath);
// True when the id is a configured app OR depot.
bool Has(uint32_t id);
// True only for ids registered as apps (addappid without a key). Depot ids
// carry decryption keys and are not games, so callers that mean "is this a
// game the user asked for" must not treat them as apps.
bool IsConfiguredApp(uint32_t id);
std::vector<uint8_t> GetDecryptionKey(uint32_t depotId);
std::unordered_map<uint32_t, std::vector<uint8_t>> GetDepotKeys();
std::string GetManifestId(uint32_t depotId);
std::unordered_map<uint32_t, std::string> GetManifestIds();
std::string GetAccessToken(uint32_t appId);
void SetAccessToken(uint32_t appId, const std::string& token);
std::string GetStatSteamId(uint32_t appId);
void SetStatSteamId(uint32_t appId, const std::string& steamId);
std::optional<std::string> GetLegacyCDKey(uint32_t appId);
std::string GetEticketUrl();
std::unordered_set<uint32_t> GetUnlockedApps();
std::vector<uint32_t> GetAllDepotIds();
std::vector<std::string> GetInjectModules(uint32_t appId);
} // namespace LuaConfig
