#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Manager {

struct SearchResultItem {
    uint32_t appId = 0;
    std::string name;
    std::string tinyImage;
    double price = 0.0;
    bool isFree = false;
};

struct DlcInfo {
    uint32_t dlcId = 0;
    std::string name;
    std::string source;
    bool availableOnStore = true;
    bool activationOnly = false;
};
struct AppDepotInfo {
    uint32_t depotId = 0;
    std::string name;
    bool isShared = false;
    bool hasManifests = false;
    uint32_t dlcAppId = 0;
};

struct AppDetails {
    uint32_t appId = 0;
    std::string name;
    std::string type; // "game", "dlc", "demo"
    std::string headerImage;
    std::string description;
    std::vector<uint32_t> dlcAppIds;
    std::vector<DlcInfo> dlcList;
    std::vector<AppDepotInfo> depots; // populated from PICS in GetAppDetails (no extra HTTP round-trip)
    bool isSuccess = false;
    bool storeAvailable = true;
    bool retired = false;
    bool hasPics = false;
    std::string nameSource;
};

class SteamApi {
public:
    static std::vector<SearchResultItem> SearchStore(const std::string& query, const std::string& language = "schinese",
                                                     const std::string& countryCode = "US");
    static AppDetails GetAppDetails(uint32_t appId, const std::string& language = "schinese");
    static AppDetails ParsePicsAppDetails(const std::string& json, uint32_t appId);
    static AppDetails MergeAppDetails(const AppDetails& store, const AppDetails& pics);
    static std::vector<AppDepotInfo> GetAppDepots(uint32_t appId);
    static std::vector<AppDepotInfo> ParsePicsDepots(const std::string& json, uint32_t appId);
    static std::string GetPicsAppName(uint32_t appId);
    // Resolves missing DLC names concurrently with a thread-safe memory cache.
    static void FillMissingDlcNames(std::vector<DlcInfo>& dlcList);
};

} // namespace Manager
