#include "CloudSaveManager.h"
#include "CloudSavePath.h"
#include "SavePathResolver.h"
#include "WebDavClient.h"
#include "omni_check.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "OmniPlatform/OmniPaths.h"

#if defined(_WIN32)
#include <windows.h>
#endif
namespace fs = std::filesystem;

namespace Manager {
void RestoreDirectoryTree(const std::string& remoteAppDir, const std::string& localDir,
                          const std::function<WebDavResponse(const std::string&)>& propFindFn,
                          const std::function<WebDavResponse(const std::string&)>& downloadFn, size_t& restoredFiles,
                          size_t& totalBytes);
} // namespace Manager

void TestSavePathResolver() {
    std::string steamDir = Manager::SavePathResolver::GetSteamInstallDirectory();
    std::cout << "[INFO] Detected Steam Directory: " << steamDir << "\n";
    // Function executes without crash across platforms; every discovered
    // location must carry a non-empty key, unique within the result.
    auto locs = Manager::SavePathResolver::LocateSaveDirectories(1361510);
    std::vector<std::string> seenKeys;
    for (const auto& loc : locs) {
        OMNI_CHECK(!loc.key.empty());
        OMNI_CHECK(std::find(seenKeys.begin(), seenKeys.end(), loc.key) == seenKeys.end());
        seenKeys.push_back(loc.key);
    }

    // Drive the VDF seam directly with a fake userdata tree so resolution is
    // asserted, not just "does not crash" (LocateSaveDirectories itself reads
    // the real Steam install and cannot be pointed at a fixture).
    ScopedTempDir fakeSteam("test_omnisteam_resolver");
    const std::string fakeSteamDir = fakeSteam.path().generic_string();
    const uint32_t appId = 999999;
    const std::string accountId = "123456";
    const std::string appUserData = fakeSteamDir + "/userdata/" + accountId + "/" + std::to_string(appId);
    fs::create_directories(appUserData + "/remote");
    const std::string vdfPath = appUserData + "/remotecache.vdf";
    {
        std::ofstream out(vdfPath);
        out << "\"" << appId << "\"\n"
            << "{\n"
            << "\t\"savegame.sav\"\n"
            << "\t{\n"
            << "\t\t\"root\"\t\t\"0\"\n"
            << "\t\t\"size\"\t\t\"2048\"\n"
            << "\t}\n"
#if defined(OMNI_PLATFORM_WINDOWS)
            << "\t\"GameDir/save.dat\"\n"
            << "\t{\n"
            << "\t\t\"root\"\t\t\"WinAppDataLocal\"\n"
            << "\t}\n"
#elif defined(OMNI_PLATFORM_MACOS)
            << "\t\"GameDir/save.dat\"\n"
            << "\t{\n"
            << "\t\t\"root\"\t\t\"MacAppSupport\"\n"
            << "\t}\n"
            << "\t\"docsave.dat\"\n"
            << "\t{\n"
            << "\t\t\"root\"\t\t\"MacDocuments\"\n"
            << "\t}\n"
#else
            << "\t\"GameDir/save.dat\"\n"
            << "\t{\n"
            << "\t\t\"root\"\t\t\"WinAppDataLocal\"\n"
            << "\t}\n"
#endif
            << "}\n";
    }

    std::vector<Manager::SaveLocation> parsed;
#if defined(OMNI_PLATFORM_WINDOWS)
    const fs::path fakeLocalAppData = fakeSteam.path() / "appdata_local";
    fs::create_directories(fakeLocalAppData / "GameDir");
    ScopedEnv localEnv("LOCALAPPDATA", fakeLocalAppData.generic_string());
    Manager::SavePathResolver::ParseRemoteCacheLocations(vdfPath, appId, fakeSteamDir, accountId, parsed);
    OMNI_CHECK(parsed.size() == 2);
    bool sawUserdata = false;
    bool sawUfsLocal = false;
    for (const auto& loc : parsed) {
        if (loc.key == "ufs_userdata") {
            sawUserdata = true;
            OMNI_CHECK(loc.path == appUserData + "/remote");
            OMNI_CHECK(loc.exists);
        } else if (loc.key == "ufs_winappdatalocal") {
            sawUfsLocal = true;
            OMNI_CHECK(loc.path == (fakeLocalAppData / "GameDir").generic_string());
        }
    }
    OMNI_CHECK(sawUserdata);
    OMNI_CHECK(sawUfsLocal);
#elif defined(OMNI_PLATFORM_MACOS)
    const fs::path fakeHome = fakeSteam.path() / "home";
    fs::create_directories(fakeHome / "Library" / "Application Support" / "GameDir");
    fs::create_directories(fakeHome / "Documents");
    ScopedEnv homeEnv("HOME", fakeHome.generic_string());
    Manager::SavePathResolver::ParseRemoteCacheLocations(vdfPath, appId, fakeSteamDir, accountId, parsed);
    OMNI_CHECK(parsed.size() == 3);
    bool sawMacAppSupport = false;
    bool sawMacDocuments = false;
    for (const auto& loc : parsed) {
        if (loc.key == "ufs_macappsupport") {
            sawMacAppSupport = true;
            OMNI_CHECK(loc.path == (fakeHome / "Library" / "Application Support" / "GameDir").generic_string());
        } else if (loc.key == "ufs_macdocuments") {
            sawMacDocuments = true;
            OMNI_CHECK(loc.path == (fakeHome / "Documents").generic_string());
        }
    }
    OMNI_CHECK(sawMacAppSupport);
    OMNI_CHECK(sawMacDocuments);
#else
    const fs::path compatGameDir = fakeSteam.path() / "steamapps" / "compatdata" / std::to_string(appId) / "pfx" /
                                   "drive_c" / "users" / "steamuser" / "AppData" / "Local" / "GameDir";
    fs::create_directories(compatGameDir);
    Manager::SavePathResolver::ParseRemoteCacheLocations(vdfPath, appId, fakeSteamDir, accountId, parsed);
    OMNI_CHECK(parsed.size() == 2);
    bool sawProtonUfs = false;
    for (const auto& loc : parsed) {
        if (loc.key == "ufs_winappdatalocal") {
            sawProtonUfs = true;
            OMNI_CHECK(loc.path == compatGameDir.generic_string());
        }
    }
    OMNI_CHECK(sawProtonUfs);
#endif

    // Same UFS root discovered under a second account must not collide: the
    // key gains the account suffix instead of overwriting the first entry.
    const std::string secondAccount = "654321";
    const std::string secondUserData = fakeSteamDir + "/userdata/" + secondAccount + "/" + std::to_string(appId);
    fs::create_directories(secondUserData + "/remote");
    const std::string secondVdf = secondUserData + "/remotecache.vdf";
    {
        std::ofstream out(secondVdf);
        out << "\"" << appId << "\"\n{\n\t\"savegame.sav\"\n\t{\n\t\t\"root\"\t\t\"0\"\n\t}\n}\n";
    }
    const size_t beforeSecond = parsed.size();
    Manager::SavePathResolver::ParseRemoteCacheLocations(secondVdf, appId, fakeSteamDir, secondAccount, parsed);
    OMNI_CHECK(parsed.size() == beforeSecond + 1);
    OMNI_CHECK(parsed.back().key == "ufs_userdata_" + secondAccount);
    OMNI_CHECK(parsed.back().path == secondUserData + "/remote");
    std::vector<std::string> parsedKeys;
    for (const auto& loc : parsed) {
        OMNI_CHECK(std::find(parsedKeys.begin(), parsedKeys.end(), loc.key) == parsedKeys.end());
        parsedKeys.push_back(loc.key);
    }

    std::cout << "[PASS] TestSavePathResolver (Found " << locs.size() << " potential save paths)\n";
}

void TestRemoteCacheUfsResolution() {
    // Drive the public VDF seam directly: root 0 must resolve to the account's
    // userdata remote dir, with a stable non-empty key.
    ScopedTempDir tempRoot("test_omnisteam_cloud");
    const std::string steamDir = tempRoot.path().generic_string();
    std::string appUserData = steamDir + "/userdata/123456/999999";
    std::string remoteDir = appUserData + "/remote";
    fs::create_directories(remoteDir);

    std::string vdfPath = appUserData + "/remotecache.vdf";
    std::ofstream out(vdfPath);
    out << "\"999999\"\n"
        << "{\n"
        << "\t\"savegame.sav\"\n"
        << "\t{\n"
        << "\t\t\"root\"\t\t\"0\"\n"
        << "\t\t\"size\"\t\t\"2048\"\n"
        << "\t}\n"
        << "}\n";
    out.close();

    std::vector<Manager::SaveLocation> locations;
    Manager::SavePathResolver::ParseRemoteCacheLocations(vdfPath, 999999, steamDir, "123456", locations);
    OMNI_CHECK(locations.size() == 1);
    OMNI_CHECK(locations[0].path == remoteDir);
    OMNI_CHECK(locations[0].exists);
    OMNI_CHECK(!locations[0].key.empty());

    // A second account sharing the same UFS root must get a distinct key.
    std::string appUserData2 = steamDir + "/userdata/777777/999999";
    fs::create_directories(appUserData2 + "/remote");
    std::ofstream out2(appUserData2 + "/remotecache.vdf");
    out2 << "\"999999\"\n{\n\t\"savegame.sav\"\n\t{\n\t\t\"root\"\t\t\"0\"\n\t}\n}\n";
    out2.close();
    Manager::SavePathResolver::ParseRemoteCacheLocations(appUserData2 + "/remotecache.vdf", 999999, steamDir,
                                                         "777777", locations);
    OMNI_CHECK(locations.size() == 2);
    OMNI_CHECK(locations[0].key != locations[1].key);

#if defined(OMNI_PLATFORM_MACOS)
    // macOS UFS roots resolve under $HOME, never a Proton compatdata path.
    ScopedEnv homeEnv("HOME", steamDir);
    fs::create_directories(steamDir + "/Library/Application Support");
    std::ofstream out3(appUserData + "/remotecache_mac.vdf");
    out3 << "\"999999\"\n{\n\t\"game.sav\"\n\t{\n\t\t\"root\"\t\t\"MacAppSupport\"\n\t}\n}\n";
    out3.close();
    std::vector<Manager::SaveLocation> macLocs;
    Manager::SavePathResolver::ParseRemoteCacheLocations(appUserData + "/remotecache_mac.vdf", 999999, steamDir,
                                                         "123456", macLocs);
    OMNI_CHECK(macLocs.size() == 1);
    OMNI_CHECK(macLocs[0].path == steamDir + "/Library/Application Support");
#endif

    std::cout << "[PASS] TestRemoteCacheUfsResolution\n";
}
void TestWebDavConfig() {
    Manager::WebDavConfig cfg;
    cfg.serverUrl = "https://dav.jianguoyun.com/dav/";
    cfg.username = "test_user";
    cfg.password = "test_pass";
    cfg.remoteRootPath = "OmniSteam_Saves";

    OMNI_CHECK(!cfg.serverUrl.empty());
    OMNI_CHECK(cfg.remoteRootPath == "OmniSteam_Saves");
    std::cout << "[PASS] TestWebDavConfig\n";
}

void TestCloudSyncEnabledToggle() {
    // AppId 0 returns false
    OMNI_CHECK(!Manager::SavePathResolver::IsCloudSyncEnabled(0));

    // Non-zero default returns true when not explicitly disabled
    OMNI_CHECK(Manager::SavePathResolver::IsCloudSyncEnabled(1086940));

    std::cout << "[PASS] TestCloudSyncEnabledToggle\n";
}

void TestCloudSyncStatusPersistence() {
    Manager::CloudSyncStatus status;
    status.appId = 777777;
    status.action = "backup";
    status.status = "failed";
    status.timestamp = "20260929_123456";
    status.fileCount = 3;
    status.totalBytes = 4096;
    // Regression test: message with quotes, backslashes, and special characters
    status.message = R"(Upload failed "C:\Steam\games\save.bin" (404 / Not Found))";

    Manager::CloudSaveManager::RecordSyncStatus(status);

    auto retrieved = Manager::CloudSaveManager::GetSyncStatus(777777);
    OMNI_CHECK(retrieved.has_value());
    OMNI_CHECK(retrieved->appId == 777777);
    OMNI_CHECK(retrieved->action == "backup");
    OMNI_CHECK(retrieved->status == "failed");
    OMNI_CHECK(retrieved->fileCount == 3);
    OMNI_CHECK(retrieved->totalBytes == 4096);
    OMNI_CHECK(retrieved->message == status.message);

    auto all = Manager::CloudSaveManager::GetAllSyncStatuses();
    bool found = false;
    for (const auto& s : all) {
        if (s.appId == 777777) {
            found = true;
            OMNI_CHECK(s.message == status.message);
            break;
        }
    }
    OMNI_CHECK(found);

    std::cout << "[PASS] TestCloudSyncStatusPersistence (Round-trip escaped JSON OK)\n";
}

void TestManagerPathRegistration() {
    // Hermetic: snapshot prior registry state
    std::string priorRegValue;
    bool hadPriorReg = false;
#if defined(_WIN32)
    HKEY hKey = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\OmniSteam", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        char buf[MAX_PATH] = {};
        DWORD bufSize = sizeof(buf);
        DWORD type = REG_SZ;
        if (RegQueryValueExA(hKey, "ManagerPath", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bufSize) ==
            ERROR_SUCCESS) {
            hadPriorReg = true;
            priorRegValue = buf;
        }
        RegCloseKey(hKey);
    }
#endif

    std::string testPath = (fs::temp_directory_path() / "test_omnisteam_mgr.exe").generic_string();
    {
        std::ofstream dummy(testPath);
        dummy << "binary";
    }
    OMNI_CHECK(fs::exists(testPath));

    bool regOk = OmniPlatform::Paths::RegisterManagerExecutablePath(testPath);
    OMNI_CHECK(regOk);

    std::string resolved = OmniPlatform::Paths::GetManagerExecutablePath();
    OMNI_CHECK(!resolved.empty());
    OMNI_CHECK(fs::exists(resolved));

    fs::remove(testPath);

    // Restore prior registry state
#if defined(_WIN32)
    if (hadPriorReg) {
        HKEY hKeyWrite = nullptr;
        if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\OmniSteam", 0, KEY_SET_VALUE, &hKeyWrite) == ERROR_SUCCESS) {
            RegSetValueExA(hKeyWrite, "ManagerPath", 0, REG_SZ, reinterpret_cast<const BYTE*>(priorRegValue.c_str()),
                           static_cast<DWORD>(priorRegValue.size() + 1));
            RegCloseKey(hKeyWrite);
        }
    } else {
        HKEY hKeyWrite = nullptr;
        if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\OmniSteam", 0, KEY_SET_VALUE, &hKeyWrite) == ERROR_SUCCESS) {
            RegDeleteValueA(hKeyWrite, "ManagerPath");
            RegCloseKey(hKeyWrite);
        }
    }
#endif

    std::cout << "[PASS] TestManagerPathRegistration (Hermetic)\n";
}
void TestLocalSnapshotFallback() {
    // Verify that BackupAppSaves with empty WebDAV URL gracefully falls back to local snapshot
    Manager::WebDavConfig emptyConfig;
    uint32_t fakeAppId = 888888;
    // When no save directory exists, it returns false safely without throwing exceptions or deadlocking
    bool ok = Manager::CloudSaveManager::BackupAppSaves(fakeAppId, emptyConfig);
    OMNI_CHECK(!ok);

    auto status = Manager::CloudSaveManager::GetSyncStatus(fakeAppId);
    OMNI_CHECK(status.has_value());
    OMNI_CHECK(status->action == "backup");
    std::cout << "[PASS] TestLocalSnapshotFallback\n";
}

void TestRestorePathContainment() {
    ScopedTempDir root("test_omnisteam_restore_paths");
    ScopedTempDir outside("test_omnisteam_restore_outside");
    fs::create_directories(root.path() / "nested");
    const std::string remoteDir = "/dav/OmniSteam_Saves/10/20261120_120000";

    const auto regular = Manager::CloudSavePath::ResolveRestorePath(
        root.path().generic_string(), "/dav/OmniSteam_Saves/10/20261120_120000/nested/save.dat", remoteDir);
    OMNI_CHECK(regular.has_value());
    OMNI_CHECK(*regular == root.path() / "nested" / "save.dat");

    const auto percentDirectory = Manager::CloudSavePath::ResolveRestorePath(
        root.path().generic_string(), "/dav/OmniSteam_Saves/10/20261120_120000/My%20Saves/", remoteDir);
    OMNI_CHECK(percentDirectory.has_value());
    OMNI_CHECK(*percentDirectory == root.path() / "My Saves");

    const std::string hostilePaths[] = {
        "/dav/OmniSteam_Saves/10/20261120_120000/../escape.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000/%2e%2e%2fescape.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000/nested/%2E%2E%5cescape.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000//escape.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000/./escape.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000/C:/escape.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000/nested/%ZZ.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000/nested/%00.dat",
        "/dav/OmniSteam_Saves/10/20261120_120001/escape.dat",
        "/dav/OmniSteam_Saves/10/20261120_120000/",
    };
    for (const auto& href : hostilePaths)
        OMNI_CHECK(
            !Manager::CloudSavePath::ResolveRestorePath(root.path().generic_string(), href, remoteDir).has_value());
    OMNI_CHECK(
        !Manager::CloudSavePath::ResolveRestorePath("", "/dav/OmniSteam_Saves/10/20261120_120000/save.dat", remoteDir)
             .has_value());

#ifndef _WIN32
    fs::create_directory_symlink(outside.path(), root.path() / "linked");
    OMNI_CHECK(!Manager::CloudSavePath::ResolveRestorePath(root.path().generic_string(),
                                                           "/dav/OmniSteam_Saves/10/20261120_120000/linked/escape.dat",
                                                           remoteDir)
                    .has_value());
#endif

    std::cout << "[PASS] TestRestorePathContainment\n";
}

void TestNestedRestorePathResolution() {
    ScopedTempDir root("test_omnisteam_nested_restore");
    const std::string remoteRoot = "/dav/OmniSteam_Saves/10/20261120_120000";

    // Depth 0: subdir collection resolved against localParent = root
    const auto subdirDest =
        Manager::CloudSavePath::ResolveRestorePath(root.path().generic_string(), remoteRoot + "/subdir/", remoteRoot);
    OMNI_CHECK(subdirDest.has_value());
    OMNI_CHECK(*subdirDest == root.path() / "subdir");
    const std::string relSubdir = fs::relative(*subdirDest, root.path()).generic_string();
    OMNI_CHECK(relSubdir == "subdir");
    fs::create_directories(*subdirDest);

    // Depth 1: nested file resolved against localParent = root/subdir preserves subdir/nested.sav
    const std::string remoteSubdir = remoteRoot + "/" + relSubdir;
    const auto nestedDest = Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                                       remoteSubdir + "/nested.sav", remoteSubdir);
    OMNI_CHECK(nestedDest.has_value());
    OMNI_CHECK(*nestedDest == root.path() / "subdir" / "nested.sav");

    // Depth 1 -> Depth 2: same-named nested subdir does not flatten or double segments
    const auto deepSubdirDest = Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                                           remoteSubdir + "/subdir/", remoteSubdir);
    OMNI_CHECK(deepSubdirDest.has_value());
    OMNI_CHECK(*deepSubdirDest == root.path() / "subdir" / "subdir");
    fs::create_directories(*deepSubdirDest);
    const std::string remoteDeepSubdir = remoteSubdir + "/subdir";
    const auto deepFileDest = Manager::CloudSavePath::ResolveRestorePath(
        deepSubdirDest->generic_string(), remoteDeepSubdir + "/deep.sav", remoteDeepSubdir);
    OMNI_CHECK(deepFileDest.has_value());
    OMNI_CHECK(*deepFileDest == root.path() / "subdir" / "subdir" / "deep.sav");

    // Traversal from inside nested localParent must still be rejected
    OMNI_CHECK(!Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                           remoteSubdir + "/../escape.sav", remoteSubdir)
                    .has_value());
    OMNI_CHECK(!Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                           remoteSubdir + "/%2e%2e%2fescape.sav", remoteSubdir)
                    .has_value());

    // End-to-end CloudSaveManager::RestoreDirectoryTree check (catches localParent -> localDir regressions)
    const fs::path treeRoot = root.path() / "tree";
    fs::create_directories(treeRoot);
    const std::string remoteAppDir = "OmniSteam_Saves/10/20261120_120000";
    auto mockPropFind = [&](const std::string& dir) -> Manager::WebDavResponse {
        Manager::WebDavResponse resp;
        resp.statusCode = 207;
        if (dir == remoteAppDir) {
            resp.body = "<D:multistatus>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/root.sav</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/subdir/</D:href></D:response>"
                        "</D:multistatus>";
        } else if (dir == remoteAppDir + "/subdir") {
            resp.body = "<D:multistatus>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/subdir/</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/subdir/nested.sav</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/subdir/subdir/</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/subdir/../escape.sav</D:href></D:response>"
                        "</D:multistatus>";
        } else if (dir == remoteAppDir + "/subdir/subdir") {
            resp.body = "<D:multistatus>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/subdir/subdir/</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/subdir/subdir/deep.sav</D:href></D:response>"
                        "</D:multistatus>";
        } else {
            resp.statusCode = 404;
        }
        return resp;
    };
    auto mockDownload = [](const std::string& path) -> Manager::WebDavResponse {
        Manager::WebDavResponse resp;
        resp.statusCode = 200;
        resp.body = "payload:" + path;
        return resp;
    };

    size_t restoredFiles = 0;
    size_t totalBytes = 0;
    Manager::RestoreDirectoryTree(remoteAppDir, treeRoot.generic_string(), mockPropFind, mockDownload, restoredFiles,
                                  totalBytes);
    OMNI_CHECK(restoredFiles == 3);
    OMNI_CHECK(fs::exists(treeRoot / "root.sav"));
    OMNI_CHECK(fs::exists(treeRoot / "subdir" / "nested.sav"));
    OMNI_CHECK(!fs::exists(treeRoot / "nested.sav"));
    OMNI_CHECK(fs::exists(treeRoot / "subdir" / "subdir" / "deep.sav"));
    OMNI_CHECK(!fs::exists(treeRoot / "deep.sav"));
    OMNI_CHECK(!fs::exists(treeRoot / "escape.sav"));

    std::cout << "[PASS] TestNestedRestorePathResolution\n";
}

void TestPercentEncodedRestoreFilenames() {
    ScopedTempDir root("test_omnisteam_percent_restore");
    const std::string remoteDir = "/dav/OmniSteam_Saves/10/20261120_120000";

    const auto pct =
        Manager::CloudSavePath::ResolveRestorePath(root.path().generic_string(), remoteDir + "/100%25.sav", remoteDir);
    OMNI_CHECK(pct.has_value());
    OMNI_CHECK(*pct == root.path() / "100%.sav");

    // Single decode only: %2520 must become literal "%20", never space
    const auto pct20 = Manager::CloudSavePath::ResolveRestorePath(root.path().generic_string(),
                                                                  remoteDir + "/100%2520save.sav", remoteDir);
    OMNI_CHECK(pct20.has_value());
    OMNI_CHECK(*pct20 == root.path() / "100%20save.sav");

    const auto pctSub = Manager::CloudSavePath::ResolveRestorePath(root.path().generic_string(),
                                                                   remoteDir + "/sub%25dir/file%25.sav", remoteDir);
    OMNI_CHECK(pctSub.has_value());
    OMNI_CHECK(*pctSub == root.path() / "sub%dir" / "file%.sav");

    // Literal '+' in URL path must remain '+' (not decoded as form space)
    const auto plusName =
        Manager::CloudSavePath::ResolveRestorePath(root.path().generic_string(), remoteDir + "/save+1.sav", remoteDir);
    OMNI_CHECK(plusName.has_value());
    OMNI_CHECK(*plusName == root.path() / "save+1.sav");

    // End-to-end CloudSaveManager::RestoreDirectoryTree check for %25 and encoded download paths
    const fs::path treeRoot = root.path() / "tree";
    fs::create_directories(treeRoot);
    const std::string remoteAppDir = "OmniSteam_Saves/10/20261120_120000";
    std::vector<std::string> downloadedPaths;
    auto mockPropFind = [&](const std::string& dir) -> Manager::WebDavResponse {
        Manager::WebDavResponse resp;
        resp.statusCode = 207;
        if (dir == remoteAppDir) {
            resp.body = "<D:multistatus>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/100%25.sav?token=ignore</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/My%20Saves/</D:href></D:response>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/save+1.sav</D:href></D:response>"
                        "</D:multistatus>";
        } else if (dir == remoteAppDir + "/My%20Saves") {
            resp.body = "<D:multistatus>"
                        "<D:response><D:href>/dav/" +
                        remoteAppDir +
                        "/My%20Saves/100%2520slot.sav</D:href></D:response>"
                        "</D:multistatus>";
        } else {
            resp.statusCode = 404;
        }
        return resp;
    };
    auto mockDownload = [&](const std::string& path) -> Manager::WebDavResponse {
        downloadedPaths.push_back(path);
        Manager::WebDavResponse resp;
        resp.statusCode = 200;
        resp.body = "ok";
        return resp;
    };

    size_t restoredFiles = 0;
    size_t totalBytes = 0;
    Manager::RestoreDirectoryTree(remoteAppDir, treeRoot.generic_string(), mockPropFind, mockDownload, restoredFiles,
                                  totalBytes);
    OMNI_CHECK(restoredFiles == 3);
    OMNI_CHECK(fs::exists(treeRoot / "100%.sav"));
    OMNI_CHECK(fs::exists(treeRoot / "My Saves" / "100%20slot.sav"));
    OMNI_CHECK(fs::exists(treeRoot / "save+1.sav"));
    OMNI_CHECK(std::find(downloadedPaths.begin(), downloadedPaths.end(), remoteAppDir + "/100%25.sav") !=
               downloadedPaths.end());
    OMNI_CHECK(std::find(downloadedPaths.begin(), downloadedPaths.end(),
                         remoteAppDir + "/My%20Saves/100%2520slot.sav") != downloadedPaths.end());
    OMNI_CHECK(std::find(downloadedPaths.begin(), downloadedPaths.end(), remoteAppDir + "/save%2B1.sav") !=
               downloadedPaths.end());

    std::cout << "[PASS] TestPercentEncodedRestoreFilenames\n";
}

void TestBackupAppSavesLocalSafeguard() {
    const uint32_t fakeAppId = 991234;
    ScopedTempDir tempSaveRoot("test_omnisteam_save_safeguard");

#if defined(_WIN32)
    ScopedEnv env("LOCALAPPDATA", tempSaveRoot.path().generic_string());
    const fs::path appSaveDir = tempSaveRoot.path() / std::to_string(fakeAppId);
#else
    ScopedEnv env("HOME", tempSaveRoot.path().generic_string());
#if defined(__APPLE__)
    const fs::path appSaveDir = tempSaveRoot.path() / "Library" / "Application Support" / "Steam" / "userdata" /
                                "12345" / std::to_string(fakeAppId);
#else
    const fs::path appSaveDir =
        tempSaveRoot.path() / ".local" / "share" / "Steam" / "userdata" / "12345" / std::to_string(fakeAppId);
#endif
#endif

    fs::create_directories(appSaveDir / "sub");
    {
        std::ofstream out(appSaveDir / "sub" / "slot1.sav", std::ios::binary);
        out << "SAVE_DATA_1234";
    }

    const fs::path backupRoot = Manager::CloudSaveManager::GetLocalBackupDirectory(fakeAppId);
    fs::remove_all(backupRoot);

    auto hasSnapshotFile = [&backupRoot]() {
        if (!fs::exists(backupRoot))
            return false;
        for (const auto& entry : fs::recursive_directory_iterator(backupRoot)) {
            if (entry.is_regular_file() && entry.path().filename() == "slot1.sav")
                return true;
        }
        return false;
    };

    // Direct local snapshot works
    OMNI_CHECK(Manager::CloudSaveManager::BackupAppSavesLocal(fakeAppId));
    OMNI_CHECK(hasSnapshotFile());

    // Clear snapshots and invoke BackupAppSaves with a non-empty unreachable WebDAV endpoint:
    // BackupAppSaves holds AppLockGuard and must still run the local snapshot safeguard without re-locking.
    fs::remove_all(backupRoot);
    Manager::WebDavConfig cfg;
    cfg.serverUrl = "http://127.0.0.1:1/dav/";
    cfg.remoteRootPath = "OmniSteam_Saves";
    const bool webdavOk = Manager::CloudSaveManager::BackupAppSaves(fakeAppId, cfg);
    OMNI_CHECK(!webdavOk);
    OMNI_CHECK(hasSnapshotFile());

    fs::remove_all(backupRoot);
    std::cout << "[PASS] TestBackupAppSavesLocalSafeguard\n";
}

void TestMultiLocationBackupRestoreRoundTrip() {
    ScopedTempDir sandbox("test_omnisteam_multiloc");
    ScopedEnv configEnv("OMNISTEAM_CONFIG_DIR", sandbox.path().generic_string());
    ScopedEnv cacheEnv("OMNISTEAM_CACHE_DIR", sandbox.path().generic_string());

    const uint32_t appId = 992345;
    // Two fake locations holding files with the SAME relative path but
    // different contents: namespacing must keep them apart end to end.
    const fs::path locA = sandbox.path() / "locA";
    const fs::path locB = sandbox.path() / "locB";
    fs::create_directories(locA / "sub");
    fs::create_directories(locB / "sub");
    {
        std::ofstream out(locA / "sub" / "slot1.sav", std::ios::binary);
        out << "CONTENT_FROM_A";
        std::ofstream out2(locB / "sub" / "slot1.sav", std::ios::binary);
        out2 << "CONTENT_FROM_B";
        std::ofstream out3(locA / "root.sav", std::ios::binary);
        out3 << "ROOT_FROM_A";
    }
    std::vector<Manager::SaveLocation> fakeLocations = {
        {appId, locA.generic_string(), "Fake A", true, "loc_a"},
        {appId, locB.generic_string(), "Fake B", true, "loc_b"}};
    Manager::CloudSaveManager::SetLocationProviderForTests(
        [fakeLocations](uint32_t) { return fakeLocations; });

    const fs::path backupRoot = fs::path(Manager::CloudSaveManager::GetLocalBackupDirectory(appId));
    fs::remove_all(backupRoot);

    OMNI_CHECK(Manager::CloudSaveManager::BackupAppSavesLocal(appId));

    // Both files must exist inside their own key subdirectory of the snapshot.
    std::vector<fs::path> snapshots;
    for (const auto& entry : fs::directory_iterator(backupRoot)) {
        if (entry.is_directory())
            snapshots.push_back(entry.path());
    }
    OMNI_CHECK(snapshots.size() == 1);
    const fs::path snapshot = snapshots.front();
    OMNI_CHECK(ReadTestFile(snapshot / "loc_a" / "sub" / "slot1.sav") == "CONTENT_FROM_A");
    OMNI_CHECK(ReadTestFile(snapshot / "loc_b" / "sub" / "slot1.sav") == "CONTENT_FROM_B");
    OMNI_CHECK(ReadTestFile(snapshot / "loc_a" / "root.sav") == "ROOT_FROM_A");
    OMNI_CHECK(!fs::exists(snapshot / "sub" / "slot1.sav")); // no flattened legacy copy

    // Corrupt the live saves, then restore with no target dir: each key must
    // route back to its own location without cross-contamination.
    {
        std::ofstream out(locA / "sub" / "slot1.sav", std::ios::trunc);
        out << "CLOBBERED";
        std::ofstream out2(locB / "sub" / "slot1.sav", std::ios::trunc);
        out2 << "CLOBBERED";
    }
    fs::remove(locA / "root.sav");
    Manager::WebDavConfig emptyCfg; // empty URL -> local snapshot restore
    OMNI_CHECK(Manager::CloudSaveManager::RestoreAppSaves(appId, emptyCfg));
    OMNI_CHECK(ReadTestFile(locA / "sub" / "slot1.sav") == "CONTENT_FROM_A");
    OMNI_CHECK(ReadTestFile(locB / "sub" / "slot1.sav") == "CONTENT_FROM_B");
    OMNI_CHECK(ReadTestFile(locA / "root.sav") == "ROOT_FROM_A");
    OMNI_CHECK(!fs::exists(locB / "root.sav"));
    OMNI_CHECK(!fs::exists(locA / "loc_a"));
    OMNI_CHECK(!fs::exists(locB / "loc_b"));

    // Unknown keys are skipped, never guessed: drop one location from the
    // provider and restore into fresh dirs - only the known key comes back.
    fs::remove_all(locA);
    fs::remove_all(locB);
    Manager::CloudSaveManager::SetLocationProviderForTests(
        [fakeLocations](uint32_t) { return std::vector<Manager::SaveLocation>{fakeLocations[1]}; });
    OMNI_CHECK(Manager::CloudSaveManager::RestoreAppSaves(appId, emptyCfg));
    OMNI_CHECK(ReadTestFile(locB / "sub" / "slot1.sav") == "CONTENT_FROM_B");
    OMNI_CHECK(!fs::exists(locA / "sub" / "slot1.sav"));
    OMNI_CHECK(!fs::exists(locA / "root.sav"));

    // Explicit targetLocalDir keeps legacy semantics: the whole snapshot tree,
    // key subdirectories included, lands under the chosen directory.
    const fs::path explicitTarget = sandbox.path() / "explicit";
    OMNI_CHECK(Manager::CloudSaveManager::RestoreAppSaves(appId, emptyCfg, explicitTarget.generic_string()));
    OMNI_CHECK(ReadTestFile(explicitTarget / "loc_a" / "sub" / "slot1.sav") == "CONTENT_FROM_A");
    OMNI_CHECK(ReadTestFile(explicitTarget / "loc_b" / "sub" / "slot1.sav") == "CONTENT_FROM_B");

    fs::remove_all(backupRoot);
    Manager::CloudSaveManager::SetLocationProviderForTests({});
    std::cout << "[PASS] TestMultiLocationBackupRestoreRoundTrip\n";
}

void TestLegacyFlatBackupRestore() {
    ScopedTempDir sandbox("test_omnisteam_flatrestore");
    ScopedEnv configEnv("OMNISTEAM_CONFIG_DIR", sandbox.path().generic_string());
    ScopedEnv cacheEnv("OMNISTEAM_CACHE_DIR", sandbox.path().generic_string());

    const uint32_t appId = 993456;
    const fs::path backupRoot = fs::path(Manager::CloudSaveManager::GetLocalBackupDirectory(appId));
    fs::remove_all(backupRoot);

    // Hand-craft an OLD flat snapshot: files directly under the timestamp dir,
    // no locationKey layer at all. Two timestamps exercise latest-selection.
    fs::create_directories(backupRoot / "20250101_000000");
    {
        std::ofstream out(backupRoot / "20250101_000000" / "old.sav");
        out << "OLD";
    }
    fs::create_directories(backupRoot / "20250102_000000" / "nested");
    {
        std::ofstream out(backupRoot / "20250102_000000" / "flat.sav");
        out << "FLAT_LATEST";
        std::ofstream out2(backupRoot / "20250102_000000" / "nested" / "deep.sav");
        out2 << "DEEP_LATEST";
    }

    // First location does not exist; restore must prefer the existing one.
    const fs::path missingDir = sandbox.path() / "missing";
    const fs::path liveDir = sandbox.path() / "live";
    fs::create_directories(liveDir);
    std::vector<Manager::SaveLocation> fakeLocations = {
        {appId, missingDir.generic_string(), "Missing", false, "ghost_key"},
        {appId, liveDir.generic_string(), "Live", true, "live_key"}};
    Manager::CloudSaveManager::SetLocationProviderForTests(
        [fakeLocations](uint32_t) { return fakeLocations; });

    Manager::WebDavConfig emptyCfg;
    OMNI_CHECK(Manager::CloudSaveManager::RestoreAppSaves(appId, emptyCfg));
    OMNI_CHECK(ReadTestFile(liveDir / "flat.sav") == "FLAT_LATEST");
    OMNI_CHECK(ReadTestFile(liveDir / "nested" / "deep.sav") == "DEEP_LATEST");
    OMNI_CHECK(!fs::exists(liveDir / "old.sav")); // latest timestamp wins
    OMNI_CHECK(!fs::exists(missingDir / "flat.sav"));

    fs::remove_all(backupRoot);
    Manager::CloudSaveManager::SetLocationProviderForTests({});
    std::cout << "[PASS] TestLegacyFlatBackupRestore\n";
}

void TestPruneTimestamps() {
    using Manager::PruneTimestamps;

    // Fewer than / exactly keep entries: nothing to delete.
    OMNI_CHECK(PruneTimestamps({}, 5).empty());
    OMNI_CHECK(PruneTimestamps({"20250101_000000"}, 5).empty());
    const std::vector<std::string> five = {"20250105_000000", "20250101_000000", "20250103_000000",
                                           "20250102_000000", "20250104_000000"};
    OMNI_CHECK(PruneTimestamps(five, 5).empty());

    // Eight unsorted timestamps: the three oldest are doomed, newest-first order.
    const std::vector<std::string> eight = {"20250103_000000", "20250108_000000", "20250101_000000",
                                            "20250106_000000", "20250102_000000", "20250107_000000",
                                            "20250104_000000", "20250105_000000"};
    const auto doomed = PruneTimestamps(eight, 5);
    OMNI_CHECK(doomed.size() == 3);
    OMNI_CHECK(doomed[0] == "20250103_000000");
    OMNI_CHECK(doomed[1] == "20250102_000000");
    OMNI_CHECK(doomed[2] == "20250101_000000");

    // Duplicates collapse instead of eating retention slots.
    const std::vector<std::string> dupes = {"20250102_000000", "20250102_000000", "20250101_000000",
                                            "20250103_000000", "20250103_000000", "20250104_000000"};
    const auto doomedDupes = PruneTimestamps(dupes, 3);
    OMNI_CHECK(doomedDupes.size() == 1);
    OMNI_CHECK(doomedDupes[0] == "20250101_000000");

    // keep = 0 deletes everything; ordering across midnight/date boundaries is
    // chronological because the format is fixed-width.
    OMNI_CHECK(PruneTimestamps({"20250101_235959", "20250102_000000"}, 0).size() == 2);
    const auto boundary = PruneTimestamps({"20250102_000000", "20250101_235959"}, 1);
    OMNI_CHECK(boundary.size() == 1);
    OMNI_CHECK(boundary[0] == "20250101_235959");

    std::cout << "[PASS] TestPruneTimestamps\n";
}

int main() {
    std::cout << "Running OmniSteam Cloud Save & WebDAV Tests...\n";

    // Hermetic sandbox isolation: redirect config & cache directories into temp
    ScopedTempDir tempSandbox("test_omnisteam_sandbox");
    ScopedEnv configEnv("OMNISTEAM_CONFIG_DIR", tempSandbox.path().generic_string());
    ScopedEnv cacheEnv("OMNISTEAM_CACHE_DIR", tempSandbox.path().generic_string());

    TestSavePathResolver();
    TestWebDavConfig();
    TestRemoteCacheUfsResolution();
    TestCloudSyncEnabledToggle();
    TestCloudSyncStatusPersistence();
    TestManagerPathRegistration();
    TestLocalSnapshotFallback();
    TestRestorePathContainment();
    TestNestedRestorePathResolution();
    TestPercentEncodedRestoreFilenames();
    TestBackupAppSavesLocalSafeguard();
    TestMultiLocationBackupRestoreRoundTrip();
    TestLegacyFlatBackupRestore();
    TestPruneTimestamps();

    std::cout << "All Cloud Save Tests Passed!\n";
    return 0;
}
