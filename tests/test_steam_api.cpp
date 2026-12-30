#include "SteamApi.h"
#include "omni_check.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>
namespace {
const char* kPics =
    R"json({"data": {"3920610": {"appid":"3920610","common": {"name": "FATAL FRAME II: Crimson Butterfly REMAKE","type": "Game"},"extended": {"listofdlc": "4122450,4123350,4123360,4123370,4123380,4423570"},"depots":{"branches":{"public":{"buildid":"1"}},"228988":{"config":{"oslist":"windows"},"depotfromapp":"228980","sharedinstall":"1"},"3920611":{"manifests":{"public":{"gid":"1"}}},"4123380":{"dlcappid":"4123380","manifests":{"public":{"gid":"2"}}}}}}})json";
}

void TestPicsPreOrderDlc() {
    const auto pics = Manager::SteamApi::ParsePicsAppDetails(kPics, 3920610);
    OMNI_CHECK(pics.hasPics);
    OMNI_CHECK(pics.name == "FATAL FRAME II: Crimson Butterfly REMAKE");
    OMNI_CHECK(pics.dlcAppIds == std::vector<uint32_t>({4122450, 4123350, 4123360, 4123370, 4123380, 4423570}));
    OMNI_CHECK(!pics.retired);
    OMNI_CHECK(!pics.storeAvailable);

    Manager::AppDetails store;
    store.isSuccess = true;
    store.storeAvailable = true;
    store.name = "FATAL FRAME II: Crimson Butterfly REMAKE";
    store.dlcAppIds = {4123370, 4423570};
    store.dlcList = {{4123370, "Store DLC", "store", true, false}, {4423570, "Store DLC", "store", true, false}};
    const auto merged = Manager::SteamApi::MergeAppDetails(store, pics);
    OMNI_CHECK(merged.dlcAppIds == std::vector<uint32_t>({4122450, 4123350, 4123360, 4123370, 4123380, 4423570}));
    OMNI_CHECK(merged.isSuccess);
    OMNI_CHECK(merged.hasPics);
    OMNI_CHECK(merged.name == store.name);
    OMNI_CHECK(merged.dlcList[0].source == "pics");
    OMNI_CHECK(!merged.dlcList[0].availableOnStore);
    OMNI_CHECK(merged.dlcList[3].availableOnStore);
    std::cout << "[PASS] TestPicsPreOrderDlc\n";
}

void TestPicsDepotOwnership() {
    const auto depots = Manager::SteamApi::ParsePicsDepots(kPics, 3920610);
    OMNI_CHECK(depots.size() == 3);
    OMNI_CHECK(depots[0].depotId == 228988);
    OMNI_CHECK(depots[0].isShared);
    OMNI_CHECK(!depots[0].hasManifests);
    OMNI_CHECK(depots[1].depotId == 3920611);
    OMNI_CHECK(!depots[1].isShared);
    OMNI_CHECK(depots[1].hasManifests);
    OMNI_CHECK(depots[1].dlcAppId == 0);
    OMNI_CHECK(depots[2].depotId == 4123380);
    OMNI_CHECK(depots[2].dlcAppId == 4123380);
    std::cout << "[PASS] TestPicsDepotOwnership\n";
}

void TestRetiredAndMissingPics() {
    const std::string retired =
        R"json({"data": {"4532590": {"common": {"name": "BSide: Olivia Lin", "type": "Application", "app_retired_publisher_request": "1"}, "extended": {"developer": "miHoYo", "publisher": "miHoYo"}}}})json";
    const auto details = Manager::SteamApi::ParsePicsAppDetails(retired, 4532590);
    OMNI_CHECK(details.hasPics);
    OMNI_CHECK(details.isSuccess);
    OMNI_CHECK(details.retired);
    OMNI_CHECK(details.name == "BSide: Olivia Lin");
    OMNI_CHECK(details.dlcAppIds.empty());

    Manager::AppDetails store;
    store.storeAvailable = false;
    const auto merged = Manager::SteamApi::MergeAppDetails(store, details);
    OMNI_CHECK(merged.isSuccess);
    OMNI_CHECK(merged.storeAvailable == false);
    OMNI_CHECK(merged.retired);
    OMNI_CHECK(merged.name == "BSide: Olivia Lin");

    // New-style PICS header_image with a hash subfolder resolves to the exact hashed URL.
    const std::string hashedPics =
        R"json({"data": {"3527290": {"common": {"name": "PEAK", "type": "Game", "header_image": {"english": "31bac6b2eccf09b368f5e95ce510bae2baf3cfcd/header.jpg"}}}}})json";
    const auto picsHashed = Manager::SteamApi::ParsePicsAppDetails(hashedPics, 3527290);
    OMNI_CHECK(picsHashed.headerImage == "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/3527290/"
                                         "31bac6b2eccf09b368f5e95ce510bae2baf3cfcd/header.jpg");
    Manager::AppDetails emptyStore;
    const auto mergedHashed = Manager::SteamApi::MergeAppDetails(emptyStore, picsHashed);
    OMNI_CHECK(mergedHashed.headerImage == picsHashed.headerImage);

    const auto missing = Manager::SteamApi::ParsePicsAppDetails(R"json({"data":{}})json", 999999999);
    OMNI_CHECK(!missing.hasPics);
    OMNI_CHECK(!missing.isSuccess);
    OMNI_CHECK(Manager::SteamApi::ParsePicsDepots(R"json({"data":{}})json", 999999999).empty());
    std::cout << "[PASS] TestRetiredAndMissingPics\n";
}

void TestFormattedPicsNameScope() {
    const std::string json =
        R"json({"data": {"4532590": {"common": {"associations": {"0": {"name": "miHoYo", "type": "developer"}}, "app_retired_publisher_request": "1", "name": "BSide: Olivia Lin", "type": "Application"}, "extended": {"publisher": "miHoYo"}}}})json";
    const auto details = Manager::SteamApi::ParsePicsAppDetails(json, 4532590);
    OMNI_CHECK(details.name == "BSide: Olivia Lin");
    OMNI_CHECK(details.retired);
    std::cout << "[PASS] TestFormattedPicsNameScope\n";
}

int main() {
    std::cout << "Running OmniSteam Steam API Metadata Tests...\n";
    TestPicsPreOrderDlc();
    TestPicsDepotOwnership();
    TestRetiredAndMissingPics();
    TestFormattedPicsNameScope();
    std::cout << "All Steam API Metadata Tests Passed!\n";
    return 0;
}
