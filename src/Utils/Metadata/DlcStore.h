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
    // Given bases only: removed games' DLCs must not unlock forever via stale cache.
    static std::vector<uint32_t> GetDlcsForBases(const std::set<uint32_t>& baseApps);
    static void RegisterDlcs(uint32_t baseAppId, const std::vector<uint32_t>& dlcIds);
    static void AsyncFetchAppDlcs(uint32_t baseAppId);
    static size_t Count();
    static void SaveCache();
};

// Parsers exposed for recorded-payload tests without network. The shapes they
// must survive are why store and PICS are merged, not used as fallbacks.
namespace DlcStoreParse {
// Store appdetails DLC ids; empty for retired apps ({"<appid>":{"success":false}}).
std::vector<uint32_t> StoreDlcArray(const std::string& body);
// PICS extended.listofdlc ids + common.app_retired_publisher_request flag;
// empty when the app has no PICS record.
std::vector<uint32_t> PicsDlcList(const std::string& json, uint32_t appId, bool* outRetired);
} // namespace DlcStoreParse

} // namespace Metadata
