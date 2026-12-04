#include "SavePathResolver.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <spdlog/spdlog.h>
#include <string>
#include <vector>
#include <algorithm>
#include <set>

#include "OmniPlatform/OmniPlatform.h"

namespace fs = std::filesystem;

namespace Manager {

namespace {
std::vector<std::string> GetSteamLibraryFolders(const std::string& steamDir) {
    std::vector<std::string> libraries;
    libraries.push_back(steamDir);

    std::string vdfPath = steamDir + "/steamapps/libraryfolders.vdf";
    if (!fs::exists(vdfPath)) {
        vdfPath = steamDir + "/config/libraryfolders.vdf";
    }

    if (fs::exists(vdfPath)) {
        try {
            std::ifstream file(vdfPath);
            std::string line;
            std::regex pathRegex("\"path\"\\s+\"([^\"]+)\"", std::regex::icase);
            while (std::getline(file, line)) {
                std::smatch match;
                if (std::regex_search(line, match, pathRegex) && match.size() > 1) {
                    std::string libPath = match[1].str();
                    if (fs::exists(libPath) &&
                        std::find(libraries.begin(), libraries.end(), libPath) == libraries.end()) {
                        libraries.push_back(libPath);
                    }
                }
            }
        } catch (...) {
        }
    }
    return libraries;
}

// Maps arbitrary account/library names into a single safe path component.
std::string SanitizeKeyComponent(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (char c : value) {
        const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                          c == '_' || c == '.';
        out.push_back(safe ? c : '_');
    }
    while (!out.empty() && out.front() == '.')
        out.front() = '_';
    return out.empty() ? "unknown" : out;
}

// Keys must be unique within one LocateSaveDirectories result: on collision
// append the account id (UFS roots shared by several accounts), then numeric
// suffixes as a last resort.
void AssignUniqueKey(SaveLocation& loc, const std::string& baseKey, const std::string& accountId,
                     std::set<std::string>& usedKeys) {
    std::string candidate = SanitizeKeyComponent(baseKey);
    if (usedKeys.count(candidate) && !accountId.empty())
        candidate = SanitizeKeyComponent(baseKey + "_" + accountId);
    for (int suffix = 2; usedKeys.count(candidate); ++suffix)
        candidate = SanitizeKeyComponent(baseKey + "_" + accountId) + "_" + std::to_string(suffix);
    usedKeys.insert(candidate);
    loc.key = candidate;
}
} // namespace

void SavePathResolver::ParseRemoteCacheLocations(const std::string& vdfPath, uint32_t appId,
                                                 const std::string& steamDir, const std::string& accountId,
                                                 std::vector<SaveLocation>& locations) {
    if (!fs::exists(vdfPath))
        return;
    try {
        std::ifstream file(vdfPath);
        std::string line;
        std::string currentFile;
        std::string currentRoot;
        std::set<std::string> usedKeys;
        for (const auto& l : locations)
            usedKeys.insert(l.key);

        while (std::getline(file, line)) {
            size_t first = line.find_first_not_of(" \t");
            if (first == std::string::npos)
                continue;
            line = line.substr(first);

            if (line.front() == '"') {
                size_t q2 = line.find('"', 1);
                if (q2 != std::string::npos) {
                    std::string key = line.substr(1, q2 - 1);
                    if (key == "root") {
                        size_t q3 = line.find('"', q2 + 1);
                        if (q3 != std::string::npos) {
                            size_t q4 = line.find('"', q3 + 1);
                            if (q4 != std::string::npos) {
                                currentRoot = line.substr(q3 + 1, q4 - q3 - 1);
                            }
                        }
                    } else if (key != "ChangeNumber" && key != "OSType" && key != std::to_string(appId)) {
                        currentFile = key;
                    }
                }
            } else if (line.front() == '}' && !currentFile.empty() && !currentRoot.empty()) {
                std::string resolvedDir;
                std::string keyBase;
                const std::string rootLower = OmniPlatform::Encoding::ToLower(currentRoot);
                if (rootLower == "0" || rootLower == "steamuserdata") {
                    resolvedDir = steamDir + "/userdata/" + accountId + "/" + std::to_string(appId) + "/remote";
                    keyBase = "ufs_userdata";
                }
#if defined(OMNI_PLATFORM_WINDOWS)
                else if (rootLower == "winmydocuments") {
                    const char* prof = std::getenv("USERPROFILE");
                    if (prof)
                        resolvedDir = std::string(prof) + "/Documents";
                    keyBase = "ufs_winmydocuments";
                } else if (rootLower == "winappdatalocal") {
                    const char* local = std::getenv("LOCALAPPDATA");
                    if (local)
                        resolvedDir = local;
                    keyBase = "ufs_winappdatalocal";
                } else if (rootLower == "winappdataroaming") {
                    const char* app = std::getenv("APPDATA");
                    if (app)
                        resolvedDir = app;
                    keyBase = "ufs_winappdataroaming";
                } else if (rootLower == "winsavedgames") {
                    const char* prof = std::getenv("USERPROFILE");
                    if (prof)
                        resolvedDir = std::string(prof) + "/Saved Games";
                    keyBase = "ufs_winsavedgames";
                }
#elif defined(OMNI_PLATFORM_MACOS)
                else if (rootLower == "macappsupport" || rootLower == "machome" || rootLower == "macdocuments") {
                    const char* home = std::getenv("HOME");
                    if (home) {
                        if (rootLower == "macappsupport")
                            resolvedDir = std::string(home) + "/Library/Application Support";
                        else if (rootLower == "machome")
                            resolvedDir = home;
                        else
                            resolvedDir = std::string(home) + "/Documents";
                    }
                    keyBase = "ufs_" + rootLower;
                }
                // Windows UFS roots are deliberately ignored on macOS: the Steam
                // client there runs native builds, and mapping them onto a Proton
                // compatdata path would invent directories that never exist.
#else
                else if (rootLower == "winmydocuments" || rootLower == "winappdatalocal" ||
                         rootLower == "winappdataroaming" || rootLower == "winsavedgames") {
                    std::string compatPrefix =
                        steamDir + "/steamapps/compatdata/" + std::to_string(appId) + "/pfx/drive_c/users/steamuser";
                    if (rootLower == "winmydocuments") {
                        resolvedDir = compatPrefix + "/Documents";
                    } else if (rootLower == "winappdatalocal") {
                        resolvedDir = compatPrefix + "/AppData/Local";
                    } else if (rootLower == "winappdataroaming") {
                        resolvedDir = compatPrefix + "/AppData/Roaming";
                    } else if (rootLower == "winsavedgames") {
                        resolvedDir = compatPrefix + "/Saved Games";
                    }
                    keyBase = "ufs_" + rootLower;
                }
#endif
                if (!resolvedDir.empty()) {
                    fs::path saveFilePath = fs::path(resolvedDir) / currentFile;
                    fs::path saveDirPath = saveFilePath.parent_path();
                    std::string dirStr = saveDirPath.generic_string();
                    if (!dirStr.empty() && fs::exists(dirStr)) {
                        bool exists = false;
                        for (const auto& l : locations) {
                            if (l.path == dirStr) {
                                exists = true;
                                break;
                            }
                        }
                        if (!exists) {
                            SaveLocation loc;
                            loc.appId = appId;
                            loc.path = dirStr;
                            loc.description = "Steam Auto-Cloud UFS (" + currentRoot + ")";
                            loc.exists = true;
                            AssignUniqueKey(loc, keyBase, accountId, usedKeys);
                            locations.push_back(std::move(loc));
                        }
                    }
                }
                currentFile.clear();
                currentRoot.clear();
            }
        }
    } catch (...) {
    }
}

std::string SavePathResolver::GetSteamInstallDirectory() {
    return OmniPlatform::Paths::GetSteamInstallPath();
}

std::vector<SaveLocation> SavePathResolver::LocateSaveDirectories(uint32_t appId) {
    std::vector<SaveLocation> locations;
    std::string steamDir = GetSteamInstallDirectory();
    auto libraryFolders = GetSteamLibraryFolders(steamDir);

    // Assigns a collision-free key and appends; re-seeds from the current list
    // so keys stay unique even across ParseRemoteCacheLocations appends.
    auto addLocation = [&](SaveLocation loc, const std::string& baseKey, const std::string& accountId) {
        std::set<std::string> usedKeys;
        for (const auto& l : locations)
            usedKeys.insert(l.key);
        AssignUniqueKey(loc, baseKey, accountId, usedKeys);
        locations.push_back(std::move(loc));
    };

    // 1. Steam UserData Remote saves: <Steam>/userdata/<account_id>/<appid>
    std::string userDataPath = steamDir + "/userdata";
    if (fs::exists(userDataPath)) {
        for (const auto& accountEntry : fs::directory_iterator(userDataPath)) {
            if (accountEntry.is_directory()) {
                std::string appSavePath = accountEntry.path().string() + "/" + std::to_string(appId);
                SaveLocation loc;
                loc.appId = appId;
                loc.path = appSavePath;
                loc.description = "Steam UserData (" + accountEntry.path().filename().string() + ")";
                loc.exists = fs::exists(appSavePath);
                addLocation(loc, "userdata_" + accountEntry.path().filename().string(),
                            accountEntry.path().filename().string());
            }
        }
    }

    // 1b. Steam Auto-Cloud UFS resolution via remotecache.vdf
    if (fs::exists(userDataPath)) {
        for (const auto& accountEntry : fs::directory_iterator(userDataPath)) {
            if (accountEntry.is_directory()) {
                std::string accountId = accountEntry.path().filename().string();
                std::string vdfPath = accountEntry.path().string() + "/" + std::to_string(appId) + "/remotecache.vdf";
                ParseRemoteCacheLocations(vdfPath, appId, steamDir, accountId, locations);
            }
        }
    }
#if defined(OMNI_PLATFORM_WINDOWS)
    // 2. Windows Native Saved Games & AppData/Local/AppId paths
    const char* userProfile = std::getenv("USERPROFILE");
    const char* localAppData = std::getenv("LOCALAPPDATA");
    const char* appData = std::getenv("APPDATA");

    if (localAppData) {
        std::string localSavePath = std::string(localAppData) + "/" + std::to_string(appId);
        if (fs::exists(localSavePath)) {
            addLocation({appId, localSavePath, "Windows LocalAppData/" + std::to_string(appId), true, ""},
                        "native_local", "");
        }
    }
    if (appData) {
        std::string roamingSavePath = std::string(appData) + "/" + std::to_string(appId);
        if (fs::exists(roamingSavePath)) {
            addLocation({appId, roamingSavePath, "Windows AppData/Roaming/" + std::to_string(appId), true, ""},
                        "native_roaming", "");
        }
    }
    if (userProfile) {
        std::string savedGamesPath = std::string(userProfile) + "/Saved Games/" + std::to_string(appId);
        if (fs::exists(savedGamesPath)) {
            addLocation({appId, savedGamesPath, "Windows Saved Games/" + std::to_string(appId), true, ""},
                        "native_savedgames", "");
        }
        std::string docSavePath = std::string(userProfile) + "/Documents/My Games/" + std::to_string(appId);
        if (fs::exists(docSavePath)) {
            addLocation({appId, docSavePath, "Windows Documents/My Games/" + std::to_string(appId), true, ""},
                        "native_mygames", "");
        }
    }
#elif defined(OMNI_PLATFORM_MACOS)
    // 2. macOS native saves: probe common per-app roots under $HOME. UFS roots
    // (MacAppSupport/MacHome/MacDocuments) are resolved via remotecache.vdf above.
    const char* macHome = std::getenv("HOME");
    if (macHome) {
        const std::string homeStr(macHome);
        const std::vector<std::pair<std::string, std::string>> macRoots = {
            {homeStr + "/Library/Application Support/" + std::to_string(appId), "mac_appsupport"},
            {homeStr + "/Documents/" + std::to_string(appId), "mac_documents"},
            {homeStr + "/" + std::to_string(appId), "mac_home"}};
        for (const auto& [macPath, macKey] : macRoots) {
            if (fs::exists(macPath)) {
                SaveLocation loc;
                loc.appId = appId;
                loc.path = macPath;
                loc.description = "macOS native (" + macKey + ")";
                loc.exists = true;
                addLocation(std::move(loc), macKey, "");
            }
        }
    }
#else
    // 2. Linux / Steam Deck Proton CompatData (WINE Prefix) across all Steam library roots:
    // <LibraryRoot>/steamapps/compatdata/<appid>/pfx/drive_c/users/steamuser/
    for (const auto& libRoot : libraryFolders) {
        std::string compatDataPath =
            libRoot + "/steamapps/compatdata/" + std::to_string(appId) + "/pfx/drive_c/users/steamuser";
        if (fs::exists(compatDataPath)) {
            std::vector<std::pair<std::string, std::string>> subPaths = {
                {"/AppData/Local", "Proton AppData/Local (" + fs::path(libRoot).filename().string() + ")"},
                {"/AppData/Roaming", "Proton AppData/Roaming (" + fs::path(libRoot).filename().string() + ")"},
                {"/Saved Games", "Proton Saved Games (" + fs::path(libRoot).filename().string() + ")"},
                {"/Documents", "Proton Documents (" + fs::path(libRoot).filename().string() + ")"},
                {"/Documents/My Games", "Proton Documents/My Games (" + fs::path(libRoot).filename().string() + ")"}};

            for (const auto& [sub, desc] : subPaths) {
                std::string fullSub = compatDataPath + sub;
                if (fs::exists(fullSub)) {
                    SaveLocation loc;
                    loc.appId = appId;
                    loc.path = fullSub;
                    loc.description = desc;
                    loc.exists = true;
                    const std::string subKey =
                        SanitizeKeyComponent(OmniPlatform::Encoding::ToLower(sub.substr(1)));
                    addLocation(std::move(loc),
                                "proton_" + fs::path(libRoot).filename().string() + "_" + subKey, "");
                }
            }
        }
    }
#endif
    return locations;
}

std::vector<std::string> SavePathResolver::ScanSaveFiles(const std::string& saveDir) {
    std::vector<std::string> files;
    if (!fs::exists(saveDir))
        return files;

    try {
        for (const auto& entry : fs::recursive_directory_iterator(saveDir)) {
            if (entry.is_regular_file()) {
                files.push_back(entry.path().string());
            }
        }
    } catch (...) {
    }

    return files;
}

bool SavePathResolver::IsCloudSyncEnabled(uint32_t appId) {
    if (appId == 0)
        return false;

    std::string steamDir = GetSteamInstallDirectory();
    std::string userDataPath = steamDir + "/userdata";
    if (!fs::exists(userDataPath)) {
        return true;
    }

    try {
        for (const auto& accountEntry : fs::directory_iterator(userDataPath)) {
            if (accountEntry.is_directory()) {
                std::string localConfig = accountEntry.path().string() + "/config/localconfig.vdf";
                if (fs::exists(localConfig)) {
                    std::ifstream in(localConfig);
                    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    std::string appBlock = "\"" + std::to_string(appId) + "\"";
                    size_t pos = content.find(appBlock);
                    if (pos != std::string::npos) {
                        size_t openBrace = content.find('{', pos);
                        if (openBrace != std::string::npos) {
                            int depth = 1;
                            size_t i = openBrace + 1;
                            for (; i < content.size() && depth > 0; ++i) {
                                if (content[i] == '{')
                                    ++depth;
                                else if (content[i] == '}')
                                    --depth;
                            }
                            std::string block = content.substr(pos, i - pos);
                            const std::string lowerBlock = OmniPlatform::Encoding::ToLower(block);
                            if (lowerBlock.find("\"cloudenabled\"\t\t\"0\"") != std::string::npos ||
                                lowerBlock.find("\"cloudenabled\" \"0\"") != std::string::npos ||
                                lowerBlock.find("\"cloudenabled\"\t\"0\"") != std::string::npos) {
                                return false; // Explicitly disabled by user in Steam in-game properties
                            }
                        }
                    }
                }
            }
        }
    } catch (...) {
    }
    return true;
}

} // namespace Manager
