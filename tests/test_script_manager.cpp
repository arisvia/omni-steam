#include "ScriptManager.h"
#include "omni_check.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace Manager {
bool WriteAppManifestToDir(const std::string& steamAppsDir, uint32_t appId, const std::string& appName);
} // namespace Manager

void TestScriptGeneration() {
    Manager::UnlockGameSpec spec;
    spec.appId = 1361510;
    spec.gameName = "Cyberpunk 2077";
    spec.dlcAppIds = {2138330, 2564880};
    spec.accessToken = "123456789";

    std::string lua = Manager::ScriptManager::GenerateLuaScript(spec);
    OMNI_CHECK(lua.find("addappid(1361510)") != std::string::npos);
    OMNI_CHECK(lua.find("addtoken(1361510, \"123456789\")") != std::string::npos);
    OMNI_CHECK(lua.find("addappid(2138330)") != std::string::npos);
    OMNI_CHECK(lua.find("addappid(2564880)") != std::string::npos);
    std::cout << "[PASS] TestScriptGeneration\n";
}

void TestScriptLifecycle() {
    std::string tempDir = (fs::temp_directory_path() / "test_omnisteam_lua").string();
    fs::create_directories(tempDir);

    Manager::UnlockGameSpec spec;
    spec.appId = 9999;
    spec.gameName = "TestGame";

    bool saved = Manager::ScriptManager::SaveGameUnlock(spec, tempDir);
    OMNI_CHECK(saved);

    auto list = Manager::ScriptManager::ListScripts(tempDir);
    OMNI_CHECK(!list.empty());
    OMNI_CHECK(list[0].primaryAppId == 9999);
    OMNI_CHECK(list[0].enabled);

    // Test toggle
    bool toggled = Manager::ScriptManager::ToggleScript(list[0].fullPath, false);
    OMNI_CHECK(toggled);

    auto listAfterToggle = Manager::ScriptManager::ListScripts(tempDir);
    OMNI_CHECK(!listAfterToggle.empty());
    OMNI_CHECK(!listAfterToggle[0].enabled);
    // Test DeleteScript
    bool deleted = Manager::ScriptManager::DeleteScript(listAfterToggle[0].fullPath);
    OMNI_CHECK(deleted);
    auto listAfterDelete = Manager::ScriptManager::ListScripts(tempDir);
    OMNI_CHECK(listAfterDelete.empty());

    // Clean up
    fs::remove_all(tempDir);
    std::cout << "[PASS] TestScriptLifecycle\n";
}

void TestScriptDeduplicationWithDepotKeys() {
    Manager::UnlockGameSpec spec;
    spec.appId = 1086940; // Baldur's Gate 3
    spec.gameName = "Baldur's Gate 3";
    spec.depotKeyHex = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
    spec.dlcAppIds = {2138330, 2564880};
    spec.depotOwners[2138330] = 2138330;
    spec.depotKeys[2138330] = "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899";
    spec.appTicketHex = "112233445566";
    spec.eTicketHex = "deadbeefcafebabe";

    std::string lua = Manager::ScriptManager::GenerateLuaScript(spec);

    // 1. Keyed primary app is emitted
    OMNI_CHECK(lua.find("addappid(1086940, 0, \"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\")") !=
               std::string::npos);
    // 2. Bare duplicate must NOT be present
    OMNI_CHECK(lua.find("addappid(1086940)\n") == std::string::npos);

    // 3. Keyed DLC is emitted with key
    OMNI_CHECK(lua.find("addappid(2138330, 0, \"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\")") !=
               std::string::npos);
    // 4. Bare DLC without key is emitted normally
    OMNI_CHECK(lua.find("addappid(2564880)") != std::string::npos);

    // 5. AppOwnershipTicket and ETicket are emitted
    OMNI_CHECK(lua.find("setAppTicket(1086940, \"112233445566\")") != std::string::npos);
    OMNI_CHECK(lua.find("setETicket(1086940, \"deadbeefcafebabe\")") != std::string::npos);

    std::cout << "[PASS] TestScriptDeduplicationWithDepotKeys\n";
}

void TestDlcOwnedDepotGeneration() {
    Manager::UnlockGameSpec spec;
    spec.appId = 3920610;
    spec.gameName = "FATAL FRAME II: Crimson Butterfly REMAKE";
    spec.dlcAppIds = {4123370, 4123380, 4423570};
    spec.depotOwners[4123380] = 4123380;
    spec.depotKeys[4123380] = "373ac671ea014e7cf29c347bbb4f27efa8fb93238f339504fa412757e9bd6b0a";

    const std::string lua = Manager::ScriptManager::GenerateLuaScript(spec);
    OMNI_CHECK(lua.find("addappid(4123380, 0, \"373ac671ea014e7cf29c347bbb4f27efa8fb93238f339504fa412757e9bd6b0a\")") !=
               std::string::npos);
    OMNI_CHECK(lua.find("addappid(4123370)\n") != std::string::npos);
    OMNI_CHECK(lua.find("addappid(4423570)\n") != std::string::npos);
    OMNI_CHECK(lua.find("addappid(4123380)\n") == std::string::npos);
    std::cout << "[PASS] TestDlcOwnedDepotGeneration\n";
}

void TestDlcDepotWithDifferentIdGeneration() {
    Manager::UnlockGameSpec spec;
    spec.appId = 2358720;
    spec.gameName = "Black Myth: Wukong";
    spec.dlcAppIds = {2672610, 3288260};
    spec.depotOwners[2672611] = 2672610;
    spec.depotOwners[3288261] = 3288260;
    spec.depotKeys[2672611] = "9f7513ce3953f71d2f994a9a331b862c8a41aeae89b0ff0933336aeef1796220";
    spec.depotKeys[3288261] = "dd58656a765e3490f9479f111d16728b1ffa1b0b474076884b122c344153ff52";

    const std::string lua = Manager::ScriptManager::GenerateLuaScript(spec);
    OMNI_CHECK(lua.find("addappid(2672610)\naddappid(3288260)\n") != std::string::npos);
    OMNI_CHECK(lua.find("addappid(2672611, 0, \"9f7513ce3953f71d2f994a9a331b862c8a41aeae89b0ff0933336aeef1796220\")") !=
               std::string::npos);
    OMNI_CHECK(lua.find("addappid(3288261, 0, \"dd58656a765e3490f9479f111d16728b1ffa1b0b474076884b122c344153ff52\")") !=
               std::string::npos);
    OMNI_CHECK(lua.find("addappid(2672611)\n") == std::string::npos);
    std::cout << "[PASS] TestDlcDepotWithDifferentIdGeneration\n";
}

void TestEnsureAppManifestInvalidApp() {
    // AppId 0 must immediately fail
    bool res = Manager::ScriptManager::EnsureAppManifest(0);
    OMNI_CHECK(!res);
    std::cout << "[PASS] TestEnsureAppManifestInvalidApp\n";
}

void TestEnsureAppManifestSanitizesVdfName() {
    std::error_code ec;
    const fs::path tempDir = fs::temp_directory_path() / "test_omnisteam_appmanifest";
    fs::remove_all(tempDir, ec);
    fs::create_directories(tempDir, ec);

    const std::string maliciousName = "Evil \"Game\"\r\n\"InjectedKey\"\t\t\"1\"\\tail";
    bool ok = Manager::WriteAppManifestToDir(tempDir.generic_string(), 123456, maliciousName);
    OMNI_CHECK(ok);

    const fs::path acfPath = tempDir / "appmanifest_123456.acf";
    OMNI_CHECK(fs::is_regular_file(acfPath));

    std::ifstream in(acfPath);
    OMNI_CHECK(in.good());
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();

    // Special characters must be escaped/stripped so no extra VDF key line is injected.
    OMNI_CHECK(content.find("\n\"InjectedKey\"") == std::string::npos);
    OMNI_CHECK(content.find("\n\t\"InjectedKey\"") == std::string::npos);
    OMNI_CHECK(content.find("\t\"name\"\t\t\"Evil \\\"Game\\\"\\\"InjectedKey\\\"\t\t\\\"1\\\"\\\\tail\"\n") !=
               std::string::npos);
    OMNI_CHECK(content.find("\t\"installdir\"\t\t\"Evil _Game__InjectedKey_\t\t_1__tail\"\n") != std::string::npos);

    fs::remove_all(tempDir, ec);
    std::cout << "[PASS] TestEnsureAppManifestSanitizesVdfName\n";
}
void TestManifestPinGeneration() {
    // 1. Single custom manifest with explicit depot ID
    Manager::UnlockGameSpec specSingle;
    specSingle.appId = 1086940;
    specSingle.customManifestDepotId = 1086941;
    specSingle.customManifestGid = "123456789";
    std::string luaSingle = Manager::ScriptManager::GenerateLuaScript(specSingle);
    OMNI_CHECK(luaSingle.find("setManifestid(1086941, \"123456789\")") != std::string::npos);

    // 2. Multi-depot manifest pins mapping
    Manager::UnlockGameSpec specMulti;
    specMulti.appId = 1086940;
    specMulti.depotManifestIds[1086941] = "111111111";
    specMulti.depotManifestIds[1086942] = "222222222";
    std::string luaMulti = Manager::ScriptManager::GenerateLuaScript(specMulti);
    OMNI_CHECK(luaMulti.find("setManifestid(1086941, \"111111111\")") != std::string::npos);
    OMNI_CHECK(luaMulti.find("setManifestid(1086942, \"222222222\")") != std::string::npos);

    std::cout << "[PASS] TestManifestPinGeneration\n";
}

int main() {
    std::cout << "Running OmniSteam Script Manager Tests...\n";
    TestScriptGeneration();
    TestScriptLifecycle();
    TestScriptDeduplicationWithDepotKeys();
    TestDlcOwnedDepotGeneration();
    TestDlcDepotWithDifferentIdGeneration();
    TestEnsureAppManifestInvalidApp();
    TestEnsureAppManifestSanitizesVdfName();
    TestManifestPinGeneration();
    std::cout << "All Script Manager Tests Passed!\n";
    return 0;
}
