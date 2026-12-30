#include "LuaConfig.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"
extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <spdlog/spdlog.h>
namespace fs = std::filesystem;

namespace {

// Double-buffered: readers see a complete snapshot while hot-reload rebuilds the
// inactive slot, then swaps under the mutex.
struct LuaData {
    std::unordered_set<uint32_t> unlockedApps;
    std::unordered_map<uint32_t, std::vector<uint8_t>> depotKeys;
    std::unordered_map<uint32_t, std::string> manifestIds;
    std::unordered_map<uint32_t, std::string> accessTokens;
    std::unordered_map<uint32_t, std::vector<std::string>> injectModules;
    std::unordered_map<uint32_t, std::string> statSteamIds;
    std::unordered_map<uint32_t, std::string> legacyCdKeys;
    std::string eticketUrl;
    // Base games from the script filename ("105600.lua" -> 105600). unlockedApps also
    // holds depot ids (keyed addappid registers both); only games have DLC.
    std::unordered_set<uint32_t> baseApps;
};

std::mutex g_luaMutex;
std::mutex g_reloadMutex;
LuaData g_slots[2];
size_t g_activeSlot = 0;

LuaData& MutableActive() {
    return g_slots[g_activeSlot];
}

int* RegistryTargetKey() {
    static int key = 0;
    return &key;
}

LuaData* TargetFromRegistry(lua_State* L) {
    lua_pushlightuserdata(L, RegistryTargetKey());
    lua_gettable(L, LUA_REGISTRYINDEX);
    auto* target = static_cast<LuaData*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return target ? target : &MutableActive();
}

static int Lua_AddAppId(lua_State* L) {
    int n = lua_gettop(L);
    if (n < 1)
        return 0;

    uint32_t appId = static_cast<uint32_t>(lua_tointeger(L, 1));
    std::string keyHex;
    if (n >= 3 && lua_isstring(L, 3)) {
        keyHex = lua_tostring(L, 3);
    } else if (n >= 2 && lua_isstring(L, 2) && !lua_isnumber(L, 2)) {
        keyHex = lua_tostring(L, 2);
    }

    auto* target = TargetFromRegistry(L);
    std::lock_guard<std::mutex> lock(g_luaMutex);
    if (!keyHex.empty()) {
        auto bytes = OmniPlatform::Encoding::HexToBytes(keyHex);
        target->depotKeys[appId] = bytes;
        // Upstream semantics: keyed addappid = decryption key AND unlock. The
        // GetOrAddAppData skip-flag hook shields the pipeline from depot placeholders.
        target->unlockedApps.insert(appId);
        spdlog::info("Lua: adddepot/key {} ({} bytes)", appId, bytes.size());
    } else {
        target->unlockedApps.insert(appId);
        spdlog::info("Lua: addappid {}", appId);
    }
    return 0;
}

static int Lua_AddToken(lua_State* L) {
    if (lua_gettop(L) < 2)
        return 0;
    uint32_t appId = static_cast<uint32_t>(lua_tointeger(L, 1));
    const char* token = lua_tostring(L, 2);
    if (token && *token) {
        auto* target = TargetFromRegistry(L);
        std::lock_guard<std::mutex> lock(g_luaMutex);
        target->accessTokens[appId] = token;
        spdlog::info("Lua: addtoken for app {}", appId);
    }
    return 0;
}

static int Lua_SetManifestId(lua_State* L) {
    if (lua_gettop(L) < 2)
        return 0;
    uint32_t depotId = static_cast<uint32_t>(lua_tointeger(L, 1));
    const char* manifestId = lua_tostring(L, 2);
    if (manifestId) {
        auto* target = TargetFromRegistry(L);
        std::lock_guard<std::mutex> lock(g_luaMutex);
        target->manifestIds[depotId] = manifestId;
        spdlog::info("Lua: setManifestid for depot {}", depotId);
    }
    return 0;
}

static int Lua_SetAppTicket(lua_State* L) {
    if (lua_gettop(L) < 2)
        return 0;
    uint32_t appId = static_cast<uint32_t>(lua_tointeger(L, 1));
    const char* hex = lua_tostring(L, 2);
    if (hex) {
        OmniPlatform::CredentialStore::WriteTicket(appId, "AppTicket", hex);
        spdlog::info("Lua: setAppTicket for app {}", appId);
    }
    return 0;
}

static int Lua_SetETicket(lua_State* L) {
    if (lua_gettop(L) < 2)
        return 0;
    uint32_t appId = static_cast<uint32_t>(lua_tointeger(L, 1));
    const char* hex = lua_tostring(L, 2);
    if (hex) {
        OmniPlatform::CredentialStore::WriteTicket(appId, "ETicket", hex);
        spdlog::info("Lua: setETicket for app {}", appId);
    }
    return 0;
}

static int Lua_SetStatSteamId(lua_State* L) {
    if (lua_gettop(L) < 2)
        return 0;
    uint32_t appId = static_cast<uint32_t>(lua_tointeger(L, 1));
    const char* steamId = lua_tostring(L, 2);
    if (steamId && *steamId) {
        auto* target = TargetFromRegistry(L);
        std::lock_guard<std::mutex> lock(g_luaMutex);
        target->statSteamIds[appId] = steamId;
        spdlog::info("Lua: setStat for app {}", appId);
    }
    return 0;
}

static int Lua_AddInject(lua_State* L) {
    int n = lua_gettop(L);
    if (n < 1)
        return 0;
    uint32_t appId = 0;
    const char* path = nullptr;
    if (n >= 2 && lua_isnumber(L, 1) && lua_isstring(L, 2)) {
        appId = static_cast<uint32_t>(lua_tointeger(L, 1));
        path = lua_tostring(L, 2);
    } else if (n == 1 && lua_isstring(L, 1)) {
        path = lua_tostring(L, 1);
    }
    if (path) {
        auto* target = TargetFromRegistry(L);
        std::lock_guard<std::mutex> lock(g_luaMutex);
        target->injectModules[appId].emplace_back(path);
        spdlog::info("Lua: addinject for app {} = {}", appId, path);
    }
    return 0;
}

static int Lua_SetCDKey(lua_State* L) {
    if (lua_gettop(L) < 2)
        return 0;
    uint32_t appId = static_cast<uint32_t>(lua_tointeger(L, 1));
    const char* key = lua_tostring(L, 2);
    if (key && *key) {
        auto* target = TargetFromRegistry(L);
        std::lock_guard<std::mutex> lock(g_luaMutex);
        target->legacyCdKeys[appId] = key;
        spdlog::info("Lua: setcdkey for app {}", appId);
    }
    return 0;
}

static int Lua_SetEticketUrl(lua_State* L) {
    if (lua_gettop(L) < 1)
        return 0;
    const char* url = lua_tostring(L, 1);
    if (url && *url) {
        auto* target = TargetFromRegistry(L);
        std::lock_guard<std::mutex> lock(g_luaMutex);
        target->eticketUrl = url;
        spdlog::info("Lua: seteticketurl = {}", url);
    }
    return 0;
}
void SanitizeLuaEnvironment(lua_State* L) {
    // Globals that allow file/code loading or OS interaction.
    for (const char* name : {"dofile", "loadfile", "load", "loadstring", "io", "require", "module", "debug"}) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }

    lua_getglobal(L, "os");
    if (lua_istable(L, -1)) {
        for (const char* field : {"execute", "remove", "rename", "exit", "setlocale", "tmpname", "getenv"}) {
            lua_pushnil(L);
            lua_setfield(L, -2, field);
        }
    }
    lua_pop(L, 1);

    // IMPORTANT: luaL_openlibs stores io/os/debug in package.preload regardless of
    // global nil-ing. `require('io')` used to restore io.open/io.popen/os.execute!
    // Wipe package.preload, disable searchers, and clear search paths so neither
    // require() nor C module loaders can recover any dangerous library.
    lua_getglobal(L, "package");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        lua_setfield(L, -2, "loadlib");
        lua_pushnil(L);
        lua_setfield(L, -2, "loadfile");

        // Replace package.preload with a fresh empty table (drops preloaded io/os/debug).
        lua_newtable(L);
        lua_setfield(L, -2, "preload");

        // Empty searcher table (both Lua 5.2+ 'searchers' and Lua 5.1 'loaders').
        lua_newtable(L);
        lua_setfield(L, -2, "searchers");
        lua_newtable(L);
        lua_setfield(L, -2, "loaders");

        lua_pushstring(L, "");
        lua_setfield(L, -2, "path");
        lua_pushstring(L, "");
        lua_setfield(L, -2, "cpath");
        lua_newtable(L);
        lua_setfield(L, -2, "loaded"); // drop package.loaded['io'] / ['os'] cache
    }
    lua_pop(L, 1);

    // Remove `package` global entirely so neither package.loaded nor any
    // future mutation of package internals is reachable from scripts.
    lua_pushnil(L);
    lua_setglobal(L, "package");
}

void RegisterLuaApi(lua_State* L, LuaData* target) {
    lua_pushlightuserdata(L, RegistryTargetKey());
    lua_pushlightuserdata(L, target);
    lua_settable(L, LUA_REGISTRYINDEX);

    lua_register(L, "addappid", Lua_AddAppId);
    lua_register(L, "addAppId", Lua_AddAppId);
    lua_register(L, "addtoken", Lua_AddToken);
    lua_register(L, "addToken", Lua_AddToken);
    lua_register(L, "setManifestid", Lua_SetManifestId);
    lua_register(L, "setmanifestid", Lua_SetManifestId);
    lua_register(L, "setAppTicket", Lua_SetAppTicket);
    lua_register(L, "setappticket", Lua_SetAppTicket);
    lua_register(L, "setETicket", Lua_SetETicket);
    lua_register(L, "seteticket", Lua_SetETicket);
    lua_register(L, "addinject", Lua_AddInject);
    lua_register(L, "addInject", Lua_AddInject);
    lua_register(L, "inject", Lua_AddInject);
    lua_register(L, "setStatSteamid", Lua_SetStatSteamId);
    lua_register(L, "setstatsteamid", Lua_SetStatSteamId);
    lua_register(L, "setcdkey", Lua_SetCDKey);
    lua_register(L, "setCDKey", Lua_SetCDKey);
    lua_register(L, "seteticketurl", Lua_SetEticketUrl);
    lua_register(L, "setETicketUrl", Lua_SetEticketUrl);
}

void RunLuaFile(const std::string& filePath, LuaData* target) {
    // Recorded BEFORE the file runs: a parse failure must not leave the id half-registered.
    {
        const std::string stem = fs::path(filePath).stem().string();
        const bool numeric =
            !stem.empty() && stem.size() <= 10 &&
            std::all_of(stem.begin(), stem.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
        if (numeric) {
            try {
                const unsigned long parsed = std::stoul(stem);
                if (parsed > 0 && parsed <= 0xFFFFFFFFul) {
                    std::lock_guard<std::mutex> lock(g_luaMutex);
                    target->baseApps.insert(static_cast<uint32_t>(parsed));
                }
            } catch (...) {
            }
        }
    }

    lua_State* L = luaL_newstate();
    if (!L)
        return;
    luaL_openlibs(L);

    SanitizeLuaEnvironment(L);
    RegisterLuaApi(L, target);

    if (luaL_dofile(L, filePath.c_str()) != LUA_OK) {
        const char* err = lua_tostring(L, -1);
        spdlog::error("Lua parse error {}: {}", filePath, err ? err : "(non-string error object)");
    }

    lua_close(L);
}

} // namespace

namespace LuaConfig {

void ParseFile(const std::string& filePath) {
    RunLuaFile(filePath, &MutableActive());
}

void ParseDirectoryInto(const std::string& dirPath, size_t slotIndex) {
    if (!fs::exists(dirPath)) {
        return;
    }
    try {
        for (const auto& entry : fs::recursive_directory_iterator(dirPath)) {
            if (entry.is_regular_file() && entry.path().extension() == ".lua") {
                spdlog::info("Loading Lua file: {}", entry.path().string());
                RunLuaFile(entry.path().string(), &g_slots[slotIndex]);
            }
        }
    } catch (const std::exception& e) {
        spdlog::warn("LuaConfig: Directory recursion error: {}", e.what());
    }
}

void ParseDirectory(const std::string& dirPath) {
    ParseDirectoryInto(dirPath, g_activeSlot);
}

void ReloadDirectories(const std::string& dirPath) {
    ReloadDirectories(std::vector<std::string>{dirPath});
}

void ReloadDirectories(const std::vector<std::string>& dirPaths) {
    std::lock_guard<std::mutex> reloadLock(g_reloadMutex);

    size_t stagingSlot = 0;
    {
        std::lock_guard<std::mutex> lock(g_luaMutex);
        stagingSlot = 1 - g_activeSlot;
        g_slots[stagingSlot] = LuaData{};
    }

    spdlog::info("LuaConfig: Rebuilding configuration snapshot from {} director(y/ies)", dirPaths.size());
    for (const auto& dirPath : dirPaths) {
        ParseDirectoryInto(dirPath, stagingSlot);
    }

    {
        std::lock_guard<std::mutex> lock(g_luaMutex);
        g_activeSlot = stagingSlot;
        size_t staleSlot = 1 - stagingSlot;
        g_slots[staleSlot] = LuaData{};
    }
    spdlog::info("LuaConfig: Configuration snapshot activated");
}

// Matches both maps: parsing files an id under either (depot key's appid, unlock's
// dlc list); callers only ask "did the user configure this id?".
bool Has(uint32_t id) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    return active.unlockedApps.find(id) != active.unlockedApps.end() ||
           active.depotKeys.find(id) != active.depotKeys.end();
}

bool IsConfiguredApp(uint32_t id) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    return active.baseApps.contains(id);
}
std::vector<uint8_t> GetDecryptionKey(uint32_t depotId) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    auto it = active.depotKeys.find(depotId);
    return it != active.depotKeys.end() ? it->second : std::vector<uint8_t>{};
}
std::unordered_map<uint32_t, std::vector<uint8_t>> GetDepotKeys() {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    return g_slots[g_activeSlot].depotKeys;
}

std::string GetManifestId(uint32_t depotId) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    auto it = active.manifestIds.find(depotId);
    return it != active.manifestIds.end() ? it->second : "";
}
std::unordered_map<uint32_t, std::string> GetManifestIds() {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    return g_slots[g_activeSlot].manifestIds;
}

std::string GetAccessToken(uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    auto it = active.accessTokens.find(appId);
    return it != active.accessTokens.end() ? it->second : "";
}

void SetAccessToken(uint32_t appId, const std::string& token) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    LuaData& active = g_slots[g_activeSlot];
    if (token.empty()) {
        active.accessTokens.erase(appId);
    } else {
        active.accessTokens[appId] = token;
    }
}

std::string GetStatSteamId(uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    auto it = active.statSteamIds.find(appId);
    if (it != active.statSteamIds.end())
        return it->second;
    auto itGlobal = active.statSteamIds.find(0);
    return itGlobal != active.statSteamIds.end() ? itGlobal->second : "";
}

void SetStatSteamId(uint32_t appId, const std::string& steamId) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    LuaData& active = g_slots[g_activeSlot];
    if (steamId.empty()) {
        active.statSteamIds.erase(appId);
    } else {
        active.statSteamIds[appId] = steamId;
    }
}

std::optional<std::string> GetLegacyCDKey(uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const auto& active = g_slots[g_activeSlot];
    auto it = active.legacyCdKeys.find(appId);
    if (it != active.legacyCdKeys.end()) {
        return it->second;
    }
    return std::nullopt;
}

std::string GetEticketUrl() {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    return g_slots[g_activeSlot].eticketUrl;
}
std::unordered_set<uint32_t> GetUnlockedApps() {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    return g_slots[g_activeSlot].unlockedApps;
}

std::vector<uint32_t> GetAllDepotIds() {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    std::unordered_set<uint32_t> unique(active.unlockedApps.begin(), active.unlockedApps.end());
    for (const auto& [depotId, _] : active.depotKeys) {
        unique.insert(depotId);
    }
    return std::vector<uint32_t>(unique.begin(), unique.end());
}
std::vector<std::string> GetInjectModules(uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_luaMutex);
    const LuaData& active = g_slots[g_activeSlot];
    auto it = active.injectModules.find(appId);
    if (it != active.injectModules.end()) {
        return it->second;
    }
    auto itGlobal = active.injectModules.find(0);
    if (itGlobal != active.injectModules.end()) {
        return itGlobal->second;
    }
    return {};
}

} // namespace LuaConfig
