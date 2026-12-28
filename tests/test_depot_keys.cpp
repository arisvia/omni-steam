#include "DepotKeyStore.h"
#include "omni_check.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

void TestDepotKeyStoreInvalidPaths() {
    ScopedTempDir tempDir("test_omnisteam_depot_keys_invalid");

    const fs::path emptyFile = tempDir.path() / "empty_depotkeys.bin";
    {
        std::ofstream out(emptyFile, std::ios::binary | std::ios::trunc);
    }
    OMNI_CHECK(fs::is_directory(tempDir.path()));
    OMNI_CHECK(fs::is_regular_file(emptyFile));
    OMNI_CHECK(fs::file_size(emptyFile) == 0);

    // Passing a directory, 0-byte file, or missing file must not throw or allocate from tellg() <= 0.
    Manager::DepotKeyStore::Initialize(tempDir.path().generic_string());
    Manager::DepotKeyStore::Initialize(emptyFile.generic_string());
    Manager::DepotKeyStore::Initialize((tempDir.path() / "nonexistent_depotkeys.bin").generic_string());

    std::cout << "[PASS] TestDepotKeyStoreInvalidPaths\n";
}

void TestDepotKeyStore() {
    Manager::DepotKeyStore::Initialize();
    std::cout << "[INFO] Loaded Depot Keys count: " << Manager::DepotKeyStore::Count() << "\n";
    OMNI_CHECK(Manager::DepotKeyStore::Count() > 0);
    // Check known depot key from depotkeys.bin (depot 1)
    std::string key1 = Manager::DepotKeyStore::GetKeyForDepot(1);
    OMNI_CHECK(!key1.empty());
    OMNI_CHECK(key1 == "b465d45ab2a7c396f7d1c08a6644e68529ec86b14da77e18588abbbcd2412060");

    // Check binary search on a higher depot ID
    OMNI_CHECK(Manager::DepotKeyStore::HasKey(1));
    OMNI_CHECK(!Manager::DepotKeyStore::HasKey(999999999));

    // Check multi-depot resolution for App 2358720 (Black Myth: Wukong) with DLCs (2672610, 3288260)
    auto wukongKeys = Manager::DepotKeyStore::FindDepotKeysForApp(2358720, {2672610, 3288260});
    OMNI_CHECK(!wukongKeys.empty());
    OMNI_CHECK(wukongKeys.count(2358720) > 0 || wukongKeys.count(2358721) > 0);
    OMNI_CHECK(wukongKeys.count(2672611) > 0); // DLC 1 Depot
    OMNI_CHECK(wukongKeys.count(3288261) > 0); // DLC 2 Depot 1
    OMNI_CHECK(wukongKeys.count(3288262) > 0); // DLC 2 Depot 2
    std::cout << "[INFO] Verified Black Myth Wukong & DLC Depots matched (" << wukongKeys.size() << " keys)\n";

    // Hollow Knight: the scan must stop at its own contiguous depot block and
    // never swallow the Starbound-Unstable block (367540+) that sits inside
    // the +25 window - that misfile previously surfaced a foreign game in the
    // Steam library via keyed-addappid unlock registration.
    auto hkKeys = Manager::DepotKeyStore::FindDepotKeysForApp(367520, {598190, 916000});
    OMNI_CHECK(hkKeys.count(367520) > 0);
    OMNI_CHECK(hkKeys.count(367521) > 0);
    OMNI_CHECK(hkKeys.count(367523) > 0);
    OMNI_CHECK(hkKeys.count(916001) > 0);  // Gods & Nightmares depot
    OMNI_CHECK(hkKeys.count(367540) == 0); // foreign app block excluded
    OMNI_CHECK(hkKeys.count(367545) == 0);
    std::cout << "[INFO] Verified Hollow Knight scan boundary (" << hkKeys.size() << " keys)\n";
    // Verify precise lookup via FindKeysForDepotIds
    std::vector<uint32_t> requestedDepots = {1, 367520, 367521, 999999999};
    auto exactKeys = Manager::DepotKeyStore::FindKeysForDepotIds(requestedDepots);
    OMNI_CHECK(exactKeys.size() == 3);
    OMNI_CHECK(exactKeys.count(1) > 0);
    OMNI_CHECK(exactKeys.count(367520) > 0);
    OMNI_CHECK(exactKeys.count(367521) > 0);
    OMNI_CHECK(exactKeys.count(999999999) == 0);

    // When an exact target list is supplied, only those official depots are
    // returned; DLC-owned depots must be enumerated into that list by caller.
    auto wukongUnlockKeys =
        Manager::DepotKeyStore::FindKeysForUnlock(2358720, {2672610, 3288260}, {2358721, 2672611, 3288261});
    OMNI_CHECK(wukongUnlockKeys.size() == 3);
    OMNI_CHECK(wukongUnlockKeys.count(2358721) > 0);
    OMNI_CHECK(wukongUnlockKeys.count(2672611) > 0);
    OMNI_CHECK(wukongUnlockKeys.count(3288261) > 0);
    auto driverKeys = Manager::DepotKeyStore::FindKeysForUnlock(920490, {920630}, {920491, 920630});
    OMNI_CHECK(driverKeys.size() == 2);
    OMNI_CHECK(driverKeys.count(920491) > 0);
    OMNI_CHECK(driverKeys.count(920630) > 0);
    // An exact official list is authoritative. DLC AppIDs are not necessarily
    // DepotIDs, and numeric neighbors can belong to unrelated applications.
    std::vector<uint32_t> losslessDepots = {993091};
    auto losslessExact = Manager::DepotKeyStore::FindKeysForUnlock(993090, {}, losslessDepots);
    OMNI_CHECK(losslessExact.size() == 1);
    OMNI_CHECK(losslessExact.count(993091) > 0);
    OMNI_CHECK(losslessExact.count(993092) == 0);

    // Missing keys stay missing; an exact request must never invent a value
    // or substitute a neighboring numeric record.
    std::vector<uint32_t> artbookDepots = {4123380};
    auto artbookExact = Manager::DepotKeyStore::FindKeysForUnlock(4123380, {}, artbookDepots);
    OMNI_CHECK(artbookExact.empty());

    std::cout << "[PASS] TestDepotKeyStore (Binary format loaded & Depot 1 verified)\n";
}

int main() {
    std::cout << "Running OmniSteam DepotKeyStore Tests...\n";
    TestDepotKeyStoreInvalidPaths();
    TestDepotKeyStore();
    // Join the background refresh before returning: it rewrites the global
    // record vector, and letting it run into static destruction segfaulted
    // once the database grew to ~176k entries.
    Manager::DepotKeyStore::Shutdown();
    std::cout << "All DepotKeyStore Tests Passed!\n";
    return 0;
}
