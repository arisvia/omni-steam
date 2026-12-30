// LuaConfig double-buffered store regression: script parsing semantics,
// hot-reload snapshot swap (no stale residue, no torn reads), accessor
// fallbacks and the sandboxed Lua environment. No hooks, no Steam.
#include "omni_check.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>
#include <string>
#include <thread>
#include <vector>

#include "OmniPlatform/OmniEndpoints.h"
#include "OmniPlatform/OmniPlatform.h"

#include "Utils/Config/Config.h"
#include "Utils/Config/LuaConfig.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

void WriteLua(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << text;
}

void TestParseSemantics() {
    ScopedTempDir dir("omni_lua_parse");
    WriteLua(dir.path() / "main.lua",
             "addappid(100)\n"
             "addAppId(200, 'aabbccddeeff00112233445566778899')\n" // keyed add = unlock + depot key
             "addappid(300, 0, '00112233445566778899aabbccddeeff')\n"
             "addappid(400, 1)\n" // numeric arg2 is not a key
             "addtoken(100, 'tok-100')\n"
             "addtoken(101, '')\n" // empty token ignored
             "setManifestid(200, '1234567890')\n"
             "setStatSteamid(0, '76561198000000001')\n" // global fallback
             "setStatSteamid(100, '76561198000000002')\n"
             "setcdkey(100, 'ABCD1-EFGH2-IJKLM')\n"
             "seteticketurl('https://tickets.lan/eticket')\n"
             "addinject('global.dll')\n"
             "addinject(100, 'game.dll')\n"
             "addappid(0)\n"); // id 0 tolerated by parser, harmless downstream
    LuaConfig::ParseDirectory(dir.path().generic_string());

    OMNI_CHECK(LuaConfig::Has(100));
    OMNI_CHECK(LuaConfig::Has(200)); // keyed id matches both maps
    OMNI_CHECK(LuaConfig::Has(300));
    OMNI_CHECK(LuaConfig::Has(400));
    OMNI_CHECK(!LuaConfig::Has(999));

    auto key200 = LuaConfig::GetDecryptionKey(200);
    OMNI_CHECK(key200.size() == 16 && key200[0] == 0xAA && key200[15] == 0x99);
    auto key300 = LuaConfig::GetDecryptionKey(300);
    OMNI_CHECK(key300.size() == 16 && key300[0] == 0x00 && key300[15] == 0xFF);
    OMNI_CHECK(LuaConfig::GetDecryptionKey(400).empty()); // numeric arg2 stays unlock-only
    OMNI_CHECK(LuaConfig::GetDecryptionKey(999).empty());

    OMNI_CHECK(LuaConfig::GetAccessToken(100) == "tok-100");
    OMNI_CHECK(LuaConfig::GetAccessToken(101).empty());
    OMNI_CHECK(LuaConfig::GetManifestId(200) == "1234567890");
    OMNI_CHECK(LuaConfig::GetManifestId(201).empty());

    OMNI_CHECK(LuaConfig::GetStatSteamId(100) == "76561198000000002"); // per-app wins
    OMNI_CHECK(LuaConfig::GetStatSteamId(400) == "76561198000000001"); // global fallback
    auto cdKey = LuaConfig::GetLegacyCDKey(100);
    OMNI_CHECK(cdKey && *cdKey == "ABCD1-EFGH2-IJKLM");
    OMNI_CHECK(!LuaConfig::GetLegacyCDKey(400).has_value());
    OMNI_CHECK(LuaConfig::GetEticketUrl() == "https://tickets.lan/eticket");

    auto inject100 = LuaConfig::GetInjectModules(100);
    OMNI_CHECK(inject100.size() == 1 && inject100[0] == "game.dll");
    auto inject400 = LuaConfig::GetInjectModules(400); // global (id 0) fallback
    OMNI_CHECK(inject400.size() == 1 && inject400[0] == "global.dll");

    auto allIds = LuaConfig::GetAllDepotIds();
    std::sort(allIds.begin(), allIds.end());
    std::vector<uint32_t> expected{0, 100, 200, 300, 400};
    OMNI_CHECK(allIds == expected); // union of unlocks and keyed depots, deduplicated
}

void TestSandboxedEnvironment() {
    ScopedTempDir dir("omni_lua_sandbox");
    const std::string escapeMarker = (dir.path() / "escaped.txt").generic_string();
    // Every dangerous primitive must be nil; the script records that fact via
    // addappid instead of touching the filesystem.
    WriteLua(dir.path() / "sandbox.lua",
             "local function nilSafe(v) return v == nil end\n"
             "local preloadedIo = package and package.preload and package.preload['io']\n"
             "local loadedIo = package and package.loaded and package.loaded['io']\n"
             "if nilSafe(dofile) and nilSafe(loadfile) and nilSafe(io) and nilSafe(require)\n"
             "   and nilSafe(os.execute) and nilSafe(os.remove) and nilSafe(os.rename)\n"
             "   and nilSafe(debug) and nilSafe(load) and nilSafe(loadstring)\n"
             "   and nilSafe(os.exit) and nilSafe(os.setlocale) and nilSafe(package and package.loadlib)\n"
             "   and nilSafe(preloadedIo) and nilSafe(loadedIo) and nilSafe(package) then\n"
             "  addappid(777)\n"
             "end\n");
    LuaConfig::ReloadDirectories(dir.path().generic_string());
    OMNI_CHECK(LuaConfig::Has(777));
    OMNI_CHECK(!fs::exists(escapeMarker));

    // A runtime error mid-file must not poison the store: earlier statements
    // stay applied, later ones are skipped, reload keeps working afterwards.
    WriteLua(dir.path() / "broken.lua", "addappid(888)\n"
                                        "error('boom')\n"
                                        "addappid(889)\n");
    LuaConfig::ReloadDirectories(dir.path().generic_string());
    OMNI_CHECK(LuaConfig::Has(777));
    OMNI_CHECK(LuaConfig::Has(888));
    OMNI_CHECK(!LuaConfig::Has(889));
}

void TestTicketStatements() {
    // Sandbox the credential store: Windows writes real HKCU keys otherwise.
    // SetEnvironmentVariableA (not _putenv_s) so both the CRT and Win32 views
    // of the environment agree on every toolchain.
    ScopedTempDir sandbox("omni_lua_tickets");
#ifdef _WIN32
    SetEnvironmentVariableA("OMNISTEAM_CONFIG_DIR", sandbox.path().generic_string().c_str());
    SetEnvironmentVariableA("OMNISTEAM_CACHE_DIR", (sandbox.path() / "cache").generic_string().c_str());
#else
    setenv("OMNISTEAM_CONFIG_DIR", sandbox.path().generic_string().c_str(), 1);
    setenv("OMNISTEAM_CACHE_DIR", (sandbox.path() / "cache").generic_string().c_str(), 1);
#endif
    ScopedTempDir dir("omni_lua_ticket_scripts");
    WriteLua(dir.path() / "tickets.lua", "setAppTicket(910, '14000000aabbccdd')\n"
                                         "setETicket(910, 'deadbeef')\n");
    LuaConfig::ReloadDirectories(dir.path().generic_string());
#ifndef _WIN32
    // File backend is directly observable; on Windows the store is HKCU and
    // exercised by PlatformTests instead.
    OMNI_CHECK(OmniPlatform::CredentialStore::ReadTicket(910, "AppTicket") == "14000000aabbccdd");
    OMNI_CHECK(OmniPlatform::CredentialStore::ReadTicket(910, "ETicket") == "deadbeef");
#endif
}

void TestReloadSnapshotSwap() {
    ScopedTempDir dirA("omni_lua_reload_a");
    ScopedTempDir dirB("omni_lua_reload_b");
    WriteLua(dirA.path() / "a.lua", "addappid(100)\n"
                                    "addtoken(100, 'tok-100')\n"
                                    "setManifestid(200, '111')\n"
                                    "setcdkey(100, 'OLD-KEY')\n"
                                    "seteticketurl('https://old.lan')\n");
    LuaConfig::ReloadDirectories(dirA.path().generic_string());
    OMNI_CHECK(LuaConfig::Has(100));

    // Runtime setters write the ACTIVE slot; a reload must not resurrect them.
    LuaConfig::SetAccessToken(100, "runtime-token");
    LuaConfig::SetStatSteamId(100, "76561198000000009");
    OMNI_CHECK(LuaConfig::GetAccessToken(100) == "runtime-token");

    // New generation drops app 100 entirely and moves to another directory.
    WriteLua(dirB.path() / "b.lua", "addappid(500)\naddtoken(500, 'tok-500')\n");
    LuaConfig::ReloadDirectories(dirB.path().generic_string());
    OMNI_CHECK(!LuaConfig::Has(100)); // stale slot cleared, no residue
    OMNI_CHECK(LuaConfig::GetAccessToken(100).empty());
    OMNI_CHECK(LuaConfig::GetStatSteamId(100).empty());
    OMNI_CHECK(LuaConfig::GetManifestId(200).empty());
    OMNI_CHECK(!LuaConfig::GetLegacyCDKey(100).has_value());
    OMNI_CHECK(LuaConfig::GetEticketUrl().empty());
    OMNI_CHECK(LuaConfig::Has(500));
    OMNI_CHECK(LuaConfig::GetAccessToken(500) == "tok-500");

    // Multi-directory reload merges both roots in one snapshot.
    LuaConfig::ReloadDirectories(std::vector<std::string>{dirA.path().generic_string(), dirB.path().generic_string()});
    OMNI_CHECK(LuaConfig::Has(100) && LuaConfig::Has(500));
    OMNI_CHECK(LuaConfig::GetAccessToken(100) == "tok-100"); // script value, not the runtime one

    // Recursive hot reload: a nested script edit joins the next generation.
    WriteLua(dirA.path() / "nested" / "deep" / "c.lua", "addappid(600)\n");
    LuaConfig::ReloadDirectories(dirA.path().generic_string());
    OMNI_CHECK(LuaConfig::Has(600));
    OMNI_CHECK(!LuaConfig::Has(500)); // dirB no longer watched

    // Removing the nested script removes its ids on the next swap.
    fs::remove(dirA.path() / "nested" / "deep" / "c.lua");
    LuaConfig::ReloadDirectories(dirA.path().generic_string());
    OMNI_CHECK(!LuaConfig::Has(600));
    OMNI_CHECK(LuaConfig::Has(100));

    // Missing directory: reload yields an empty snapshot instead of keeping
    // the old one or crashing.
    LuaConfig::ReloadDirectories((dirA.path() / "does-not-exist").generic_string());
    OMNI_CHECK(LuaConfig::GetUnlockedApps().empty());
}

void TestConcurrentReadersSeeWholeSnapshots() {
    ScopedTempDir dir("omni_lua_concurrent");
    // Two generations that must never mix: gen A owns {1000,1001} with token
    // pair 'A', gen B owns {2000,2001} with token pair 'B'.
    const std::string genA = "addappid(1000)\naddappid(1001)\naddtoken(1000, 'A')\naddtoken(1001, 'A')\n";
    const std::string genB = "addappid(2000)\naddappid(2001)\naddtoken(2000, 'B')\naddtoken(2001, 'B')\n";
    WriteLua(dir.path() / "gen.lua", genA);
    LuaConfig::ReloadDirectories(dir.path().generic_string());

    std::atomic<bool> stop{false};
    std::atomic<int> tornReads{0};
    std::atomic<int> observations{0};
    std::thread reader([&]() {
        while (!stop.load()) {
            auto apps = LuaConfig::GetUnlockedApps();
            bool a = apps.count(1000) && apps.count(1001);
            bool b = apps.count(2000) && apps.count(2001);
            // A snapshot is either generation, never a blend or a partial.
            if (!((a && !b && apps.size() == 2) || (b && !a && apps.size() == 2))) {
                tornReads.fetch_add(1);
            }
            observations.fetch_add(1);
        }
    });

    for (int i = 0; i < 40; ++i) {
        WriteLua(dir.path() / "gen.lua", (i % 2 == 0) ? genB : genA);
        LuaConfig::ReloadDirectories(dir.path().generic_string());
    }
    stop.store(true);
    reader.join();
    OMNI_CHECK(tornReads.load() == 0);
    OMNI_CHECK(observations.load() > 0);
    LuaConfig::ReloadDirectories(dir.path().generic_string()); // settle on a known state
}

void TestRuntimeSetterEraseSemantics() {
    ScopedTempDir dir("omni_lua_setters");
    WriteLua(dir.path() / "s.lua", "addappid(42)\n");
    LuaConfig::ReloadDirectories(dir.path().generic_string());

    LuaConfig::SetAccessToken(42, "t");
    OMNI_CHECK(LuaConfig::GetAccessToken(42) == "t");
    LuaConfig::SetAccessToken(42, "");
    OMNI_CHECK(LuaConfig::GetAccessToken(42).empty()); // empty erases

    LuaConfig::SetStatSteamId(42, "76561198000000042");
    OMNI_CHECK(LuaConfig::GetStatSteamId(42) == "76561198000000042");
    LuaConfig::SetStatSteamId(42, "");
    OMNI_CHECK(LuaConfig::GetStatSteamId(42).empty());
}

class CapturingSink : public spdlog::sinks::base_sink<std::mutex> {
protected:
    void sink_it_(const spdlog::details::log_msg& msg) override { levels.push_back(msg.level); }
    void flush_() override {}

public:
    std::vector<spdlog::level::level_enum> levels;
};

void TestMissingTomlKeepsDefaultsQuietly() {
    auto defaultLogger = spdlog::default_logger();
    const auto origLevel = defaultLogger->level();
    auto defaultSink = std::make_shared<CapturingSink>();
    defaultLogger->sinks().push_back(defaultSink);
    defaultLogger->set_level(spdlog::level::debug);

    ScopedTempDir dir("omni_config_missing");
    Config::Load((dir.path() / "omnisteam.toml").generic_string());

    // Missing file after a prior valid config: snapshot is preserved, not reset.
    const auto cfgPath = dir.path() / "omnisteam.toml";
    {
        std::ofstream out(cfgPath);
        out << "[stats]\nenable_api = false\n";
    }
    Config::Load(cfgPath.generic_string());
    fs::remove(cfgPath);
    Config::Load(cfgPath.generic_string());

    defaultLogger->sinks().pop_back();
    defaultLogger->set_level(origLevel);

    OMNI_CHECK(!Config::IsStatsApiEnabled());
    OMNI_CHECK(!defaultSink->levels.empty());
    for (auto lvl : defaultSink->levels) {
        OMNI_CHECK(lvl < spdlog::level::warn);
    }

    // Loading a valid TOML with only [lua] restores the default preset values.
    ScopedTempDir freshDir("omni_config_defaults");
    const auto freshPath = freshDir.path() / "defaults.toml";
    {
        std::ofstream out(freshPath);
        out << "[lua]\npaths = []\n";
    }
    Config::Load(freshPath.generic_string());
    OMNI_CHECK(Config::GetManifestApiUrl() == OmniEndpoints::Manifest::kDefaultUpstream);
    OMNI_CHECK(Config::IsStatsApiEnabled());
    OMNI_CHECK(Config::IsAutoUnlockDlcEnabled());
    OMNI_CHECK(Config::GetLuaPaths().empty());
}

} // namespace

int main() {
    try {
        TestParseSemantics();
        TestSandboxedEnvironment();
        TestTicketStatements();
        TestReloadSnapshotSwap();
        TestConcurrentReadersSeeWholeSnapshots();
        TestRuntimeSetterEraseSemantics();
        TestMissingTomlKeepsDefaultsQuietly();
    } catch (const std::exception& e) {
        // A throwing helper is a test failure, never a silent terminate.
        std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", e.what());
        return 1;
    }
    return 0;
}