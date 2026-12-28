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

// Expands a preset token ("omnisteam", the legacy "opensteamtool", "steamrun", "wudrm")
// into a provider base URL. Any other non-empty value is already a base URL and is
// returned unchanged, which is how self-hosted mirrors stay configurable. An empty
// argument falls back to the loaded configuration value.
std::string ResolveUpstreamBase(const std::string& upstreamEndpoint);
std::string QueryManifestIdByDepot(uint32_t depotId);
bool FetchManifestRequestCode(uint64_t manifestGid, uint64_t* outCode);
uint64_t GetCachedRequestCode(uint64_t manifestGid);
bool IsNegativeCached(uint64_t manifestGid);
void StoreRequestCode(uint64_t manifestGid, uint64_t code);
void MarkRequestCodeFailed(uint64_t manifestGid);

// Drops a cached request code and rewrites the disk cache without it, so the
// next lookup goes back upstream. The disk file is append-only, so without
// this a code the CDN has stopped accepting would be served forever: the
// caller has no way to overwrite the record, and FetchManifestRequestCode
// returns a cached code before it ever queries a provider.
void InvalidateRequestCode(uint64_t manifestGid);

} // namespace ManifestClient
