#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace Metadata {

class DlcStore {
public:
    static void Initialize();
    static bool IsKnownDlc(uint32_t appId);
    static std::vector<uint32_t> GetAllKnownDlcs();
    // DLCs of the given base games only - keeps removed games' DLCs from
    // unlocking forever via stale cache entries.
    static std::vector<uint32_t> GetDlcsForBases(const std::set<uint32_t>& baseApps);
    static void RegisterDlcs(uint32_t baseAppId, const std::vector<uint32_t>& dlcIds);
    static void AsyncFetchAppDlcs(uint32_t baseAppId);
    static size_t Count();
    static void SaveCache();
};

// Metadata-source parsers, exposed so they can be exercised on recorded
// payloads without network access. AsyncFetchAppDlcs runs them on live
// responses; the shapes they must survive are the reason store and PICS are
// merged rather than used as fallbacks.
namespace DlcStoreParse {
// DLC ids from a store appdetails body. Empty for {"<appid>":{"success":false}},
// which is what a retired application returns.
std::vector<uint32_t> StoreDlcArray(const std::string& body);
// DLC ids from a PICS document's extended.listofdlc, plus the
// app_retired_publisher_request flag from common. Empty when the app has no
// PICS record at all.
std::vector<uint32_t> PicsDlcList(const std::string& json, uint32_t appId, bool* outRetired);
} // namespace DlcStoreParse

} // namespace Metadata
