#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ManifestClient {

struct ManifestDownloadResult {
    bool success = false;
    uint32_t depotId = 0;
    uint64_t manifestId = 0;
    std::string requestUrl;
    std::string errorMessage;
    std::vector<uint8_t> payload;
};

ManifestDownloadResult RequestManifest(uint32_t depotId, uint64_t manifestId, const std::string& upstreamEndpoint = "");

// Preset tokens ("omnisteam", legacy "opensteamtool", "steamrun", "wudrm") -> provider
// base; other values pass through (self-hosted mirrors); empty -> loaded config.
std::string ResolveUpstreamBase(const std::string& upstreamEndpoint);
std::string QueryManifestIdByDepot(uint32_t depotId);
bool FetchManifestRequestCode(uint64_t manifestGid, uint64_t* outCode, uint32_t depotId = 0);
// Force-refresh a request code from upstream (ignores positive cache), used
// when a previously injected code was rejected by CDN or re-requested after TTL.
bool RefreshRequestCode(uint64_t manifestGid, uint64_t* outCode, uint32_t depotId = 0);
uint64_t GetCachedRequestCode(uint64_t manifestGid);
bool IsNegativeCached(uint64_t manifestGid);
void StoreRequestCode(uint64_t manifestGid, uint64_t code);
void MarkRequestCodeFailed(uint64_t manifestGid);

// Drops the code and rewrites the append-only disk cache without it; otherwise a
// CDN-rejected code would be served forever (FetchManifestRequestCode returns the
// cache before querying any provider).
void InvalidateRequestCode(uint64_t manifestGid);

} // namespace ManifestClient
