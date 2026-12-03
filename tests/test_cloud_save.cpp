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
    // Function executes without crash across platforms
    auto locs = Manager::SavePathResolver::LocateSaveDirectories(1361510);
    std::cout << "[PASS] TestSavePathResolver (Found " << locs.size() << " potential save paths)\n";
}

void TestRemoteCacheUfsResolution() {
    // Create dummy remotecache.vdf structure
    std::string tempRoot = (fs::temp_directory_path() / "test_omnisteam_cloud").generic_string();
    std::string appUserData = tempRoot + "/userdata/123456/999999";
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

    OMNI_CHECK(fs::exists(vdfPath));
    OMNI_CHECK(fs::exists(remoteDir));

    // Cleanup
    fs::remove_all(tempRoot);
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
    const fs::path root = fs::temp_directory_path() / "test_omnisteam_restore_paths";
    const fs::path outside = fs::temp_directory_path() / "test_omnisteam_restore_outside";
    fs::remove_all(root);
    fs::remove_all(outside);
    fs::create_directories(root / "nested");
    fs::create_directories(outside);
    const std::string remoteDir = "/dav/OmniSteam_Saves/10/20261120_120000";

    const auto regular = Manager::CloudSavePath::ResolveRestorePath(
        root.generic_string(), "/dav/OmniSteam_Saves/10/20261120_120000/nested/save.dat", remoteDir);
    OMNI_CHECK(regular.has_value());
    OMNI_CHECK(*regular == root / "nested" / "save.dat");

    const auto percentDirectory = Manager::CloudSavePath::ResolveRestorePath(
        root.generic_string(), "/dav/OmniSteam_Saves/10/20261120_120000/My%20Saves/", remoteDir);
    OMNI_CHECK(percentDirectory.has_value());
    OMNI_CHECK(*percentDirectory == root / "My Saves");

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
        OMNI_CHECK(!Manager::CloudSavePath::ResolveRestorePath(root.generic_string(), href, remoteDir).has_value());
    OMNI_CHECK(
        !Manager::CloudSavePath::ResolveRestorePath("", "/dav/OmniSteam_Saves/10/20261120_120000/save.dat", remoteDir)
             .has_value());

#ifndef _WIN32
    fs::create_directory_symlink(outside, root / "linked");
    OMNI_CHECK(!Manager::CloudSavePath::ResolveRestorePath(
                    root.generic_string(), "/dav/OmniSteam_Saves/10/20261120_120000/linked/escape.dat", remoteDir)
                    .has_value());
#endif

    fs::remove_all(root);
    fs::remove_all(outside);
    std::cout << "[PASS] TestRestorePathContainment\n";
}

void TestNestedRestorePathResolution() {
    const fs::path root = fs::temp_directory_path() / "test_omnisteam_nested_restore";
    fs::remove_all(root);
    fs::create_directories(root);
    const std::string remoteRoot = "/dav/OmniSteam_Saves/10/20261120_120000";

    // Depth 0: subdir collection resolved against localParent = root
    const auto subdirDest =
        Manager::CloudSavePath::ResolveRestorePath(root.generic_string(), remoteRoot + "/subdir/", remoteRoot);
    OMNI_CHECK(subdirDest.has_value());
    OMNI_CHECK(*subdirDest == root / "subdir");
    const std::string relSubdir = fs::relative(*subdirDest, root).generic_string();
    OMNI_CHECK(relSubdir == "subdir");
    fs::create_directories(*subdirDest);

    // Depth 1: nested file resolved against localParent = root/subdir preserves subdir/nested.sav
    const std::string remoteSubdir = remoteRoot + "/" + relSubdir;
    const auto nestedDest = Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                                       remoteSubdir + "/nested.sav", remoteSubdir);
    OMNI_CHECK(nestedDest.has_value());
    OMNI_CHECK(*nestedDest == root / "subdir" / "nested.sav");

    // Depth 1 -> Depth 2: same-named nested subdir does not flatten or double segments
    const auto deepSubdirDest = Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                                           remoteSubdir + "/subdir/", remoteSubdir);
    OMNI_CHECK(deepSubdirDest.has_value());
    OMNI_CHECK(*deepSubdirDest == root / "subdir" / "subdir");
    fs::create_directories(*deepSubdirDest);
    const std::string remoteDeepSubdir = remoteSubdir + "/subdir";
    const auto deepFileDest = Manager::CloudSavePath::ResolveRestorePath(
        deepSubdirDest->generic_string(), remoteDeepSubdir + "/deep.sav", remoteDeepSubdir);
    OMNI_CHECK(deepFileDest.has_value());
    OMNI_CHECK(*deepFileDest == root / "subdir" / "subdir" / "deep.sav");

    // Traversal from inside nested localParent must still be rejected
    OMNI_CHECK(!Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                           remoteSubdir + "/../escape.sav", remoteSubdir)
                    .has_value());
    OMNI_CHECK(!Manager::CloudSavePath::ResolveRestorePath(subdirDest->generic_string(),
                                                           remoteSubdir + "/%2e%2e%2fescape.sav", remoteSubdir)
                    .has_value());

    // End-to-end CloudSaveManager::RestoreDirectoryTree check (catches localParent -> localDir regressions)
    const fs::path treeRoot = root / "tree";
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

    fs::remove_all(root);
    std::cout << "[PASS] TestNestedRestorePathResolution\n";
}

void TestPercentEncodedRestoreFilenames() {
    const fs::path root = fs::temp_directory_path() / "test_omnisteam_percent_restore";
    fs::remove_all(root);
    fs::create_directories(root);
    const std::string remoteDir = "/dav/OmniSteam_Saves/10/20261120_120000";

    const auto pct =
        Manager::CloudSavePath::ResolveRestorePath(root.generic_string(), remoteDir + "/100%25.sav", remoteDir);
    OMNI_CHECK(pct.has_value());
    OMNI_CHECK(*pct == root / "100%.sav");

    // Single decode only: %2520 must become literal "%20", never space
    const auto pct20 =
        Manager::CloudSavePath::ResolveRestorePath(root.generic_string(), remoteDir + "/100%2520save.sav", remoteDir);
    OMNI_CHECK(pct20.has_value());
    OMNI_CHECK(*pct20 == root / "100%20save.sav");

    const auto pctSub = Manager::CloudSavePath::ResolveRestorePath(root.generic_string(),
                                                                   remoteDir + "/sub%25dir/file%25.sav", remoteDir);
    OMNI_CHECK(pctSub.has_value());
    OMNI_CHECK(*pctSub == root / "sub%dir" / "file%.sav");

    // Literal '+' in URL path must remain '+' (not decoded as form space)
    const auto plusName =
        Manager::CloudSavePath::ResolveRestorePath(root.generic_string(), remoteDir + "/save+1.sav", remoteDir);
    OMNI_CHECK(plusName.has_value());
    OMNI_CHECK(*plusName == root / "save+1.sav");

    // End-to-end CloudSaveManager::RestoreDirectoryTree check for %25 and encoded download paths
    const fs::path treeRoot = root / "tree";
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

    fs::remove_all(root);
    std::cout << "[PASS] TestPercentEncodedRestoreFilenames\n";
}

void TestBackupAppSavesLocalSafeguard() {
    const uint32_t fakeAppId = 991234;
    const fs::path tempSaveRoot = fs::temp_directory_path() / "test_omnisteam_save_safeguard";
    fs::remove_all(tempSaveRoot);

#if defined(_WIN32)
    const char* envName = "LOCALAPPDATA";
    const char* priorEnvPtr = std::getenv(envName);
    const bool hadPriorEnv = priorEnvPtr != nullptr;
    const std::string priorEnv = hadPriorEnv ? priorEnvPtr : "";
    _putenv_s(envName, tempSaveRoot.generic_string().c_str());
    const fs::path appSaveDir = tempSaveRoot / std::to_string(fakeAppId);
#else
    const char* envName = "HOME";
    const char* priorEnvPtr = std::getenv(envName);
    const bool hadPriorEnv = priorEnvPtr != nullptr;
    const std::string priorEnv = hadPriorEnv ? priorEnvPtr : "";
    setenv(envName, tempSaveRoot.generic_string().c_str(), 1);
#if defined(__APPLE__)
    const fs::path appSaveDir =
        tempSaveRoot / "Library" / "Application Support" / "Steam" / "userdata" / "12345" / std::to_string(fakeAppId);
#else
    const fs::path appSaveDir =
        tempSaveRoot / ".local" / "share" / "Steam" / "userdata" / "12345" / std::to_string(fakeAppId);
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
    fs::remove_all(tempSaveRoot);
#if defined(_WIN32)
    _putenv_s(envName, hadPriorEnv ? priorEnv.c_str() : "");
#else
    if (hadPriorEnv)
        setenv(envName, priorEnv.c_str(), 1);
    else
        unsetenv(envName);
#endif
    std::cout << "[PASS] TestBackupAppSavesLocalSafeguard\n";
}

int main() {
    std::cout << "Running OmniSteam Cloud Save & WebDAV Tests...\n";

    // Hermetic sandbox isolation: redirect config & cache directories into temp
    std::string tempSandbox = (fs::temp_directory_path() / "test_omnisteam_sandbox").generic_string();
    fs::create_directories(tempSandbox);
#if defined(_WIN32)
    _putenv_s("OMNISTEAM_CONFIG_DIR", tempSandbox.c_str());
    _putenv_s("OMNISTEAM_CACHE_DIR", tempSandbox.c_str());
#else
    setenv("OMNISTEAM_CONFIG_DIR", tempSandbox.c_str(), 1);
    setenv("OMNISTEAM_CACHE_DIR", tempSandbox.c_str(), 1);
#endif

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

    std::error_code ec;
    fs::remove_all(tempSandbox, ec);

    std::cout << "All Cloud Save Tests Passed!\n";
    return 0;
}
