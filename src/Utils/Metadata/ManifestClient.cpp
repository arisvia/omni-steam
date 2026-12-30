#include "ManifestClient.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <spdlog/spdlog.h>
#include <string>
#include <unordered_map>
#include <vector>

#include "OmniPlatform/OmniEndpoints.h"
#include "OmniPlatform/OmniPlatform.h"

#include "Utils/Config/Config.h"
#include "Utils/Config/LuaConfig.h"

namespace fs = std::filesystem;

namespace ManifestClient {

namespace {

constexpr size_t kMaxCacheEntries = 65536;
constexpr auto kNegativeTtl = std::chrono::minutes(5);
// Upstream manifest request codes expire on CDN edges after ~15 minutes (stale
// codes cause HTTP 401 on manifest download). Keep a conservative 12-min TTL.
constexpr auto kPositiveTtl = std::chrono::minutes(12);
constexpr uint32_t kDiskMagic = 0x4D524351; // "QCRM"
constexpr uint32_t kDiskVersion = 2;        // v2 stores fetch timestamps alongside codes

std::mutex g_cacheMutex;
// manifestGid -> (code, fetch time). TTL-checked on every read.
struct PositiveEntry {
    uint64_t code = 0;
    std::chrono::steady_clock::time_point fetchedAt;
};
std::unordered_map<uint64_t, PositiveEntry> g_positiveCache;
std::unordered_map<uint64_t, std::chrono::steady_clock::time_point> g_negativeCache;
bool g_diskLoaded = false;

std::string GetDiskCachePath() {
    return (fs::path(OmniPlatform::Paths::GetCacheDirectory()) / "manifest_request_codes.bin").generic_string();
}

void RewriteDiskCacheLocked() {
    try {
        std::string path = GetDiskCachePath();
        fs::create_directories(fs::path(path).parent_path());
        const std::string tmp = path + ".tmp";
        std::vector<std::pair<uint64_t, std::pair<uint64_t, std::chrono::steady_clock::time_point>>> entries;
        entries.reserve(g_positiveCache.size());
        for (const auto& [g, e] : g_positiveCache)
            entries.push_back({g, {e.code, e.fetchedAt}});

        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out)
            return;
        out.write(reinterpret_cast<const char*>(&kDiskMagic), sizeof(kDiskMagic));
        out.write(reinterpret_cast<const char*>(&kDiskVersion), sizeof(kDiskVersion));
        const uint32_t count = static_cast<uint32_t>(entries.size());
        out.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& item : entries) {
            out.write(reinterpret_cast<const char*>(&item.first), sizeof(item.first));
            out.write(reinterpret_cast<const char*>(&item.second.first), sizeof(item.second.first));
            // Absolute Unix epoch seconds when fetched (derived from steady_clock
            // elapsed so time spent on disk counts towards TTL after restart).
            // Convert the elapsed steady duration into system_clock::duration explicitly:
            // system_clock period differs by platform (ns on MSVC/glibc, us on libc++)
            // and cannot implicitly construct time_point from a nano duration.
            const auto ageDur = std::chrono::steady_clock::now() - item.second.second;
            const auto fetchedSystem = std::chrono::system_clock::time_point(
                std::chrono::system_clock::now().time_since_epoch() -
                std::chrono::duration_cast<std::chrono::system_clock::duration>(ageDur));
            const int64_t epochSec = static_cast<int64_t>(std::chrono::system_clock::to_time_t(fetchedSystem));
            out.write(reinterpret_cast<const char*>(&epochSec), sizeof(epochSec));
        }
        out.close();
        if (out.fail())
            return;
        // std::filesystem::rename does not overwrite on Windows; copy+remove works.
        std::error_code rec;
        fs::copy_file(tmp, path, fs::copy_options::overwrite_existing, rec);
        fs::remove(tmp, rec);
    } catch (...) {
    }
}

void LoadDiskCacheLocked() {
    if (g_diskLoaded)
        return;
    g_diskLoaded = true;

    std::string path = GetDiskCachePath();
    std::error_code ec;
    if (!fs::exists(path, ec))
        return;

    std::ifstream in(path, std::ios::binary);
    if (!in)
        return;

    uint32_t magic = 0, version = 0, count = 0;
    in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    in.read(reinterpret_cast<char*>(&version), sizeof(version));
    in.read(reinterpret_cast<char*>(&count), sizeof(count));
    if (magic != kDiskMagic)
        return;

    const auto now = std::chrono::steady_clock::now();
    const int64_t nowEpochSec =
        static_cast<int64_t>(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    bool dirty = false;

    if (version == 1) {
        // Legacy v1 records had no timestamp and cannot prove freshness: treat as
        // stale and drop them from disk so old 401 codes never resurface.
        uint64_t gid = 0, code = 0;
        while (in.read(reinterpret_cast<char*>(&gid), sizeof(gid)) &&
               in.read(reinterpret_cast<char*>(&code), sizeof(code))) {
        }
        dirty = true;
    } else if (version == 2) {
        while (in.good() && g_positiveCache.size() < kMaxCacheEntries) {
            uint64_t gid = 0, code = 0;
            int64_t epochSec = 0;
            in.read(reinterpret_cast<char*>(&gid), sizeof(gid));
            in.read(reinterpret_cast<char*>(&code), sizeof(code));
            in.read(reinterpret_cast<char*>(&epochSec), sizeof(epochSec));
            if (!in.good())
                break;
            if (gid == 0 || code == 0 || epochSec <= 0 || nowEpochSec - epochSec >= 12LL * 60 ||
                nowEpochSec < epochSec - 60) {
                dirty = true; // drop expired/invalid entries
                continue;
            }
            PositiveEntry pe;
            pe.code = code;
            pe.fetchedAt = now - std::chrono::seconds(nowEpochSec - epochSec);
            g_positiveCache.insert_or_assign(gid, pe);
        }
    }
    if (dirty) {
        in.close();
        RewriteDiskCacheLocked();
    }
    spdlog::info("ManifestClient: Loaded {} fresh manifest request codes from disk", g_positiveCache.size());
}

bool ParsePlainUint(const std::string& body, uint64_t* out) {
    if (body.empty() || body.size() > 64)
        return false;
    try {
        size_t pos = 0;
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\r' || body[pos] == '\n'))
            ++pos;
        size_t consumed = 0;
        uint64_t value = std::stoull(body.substr(pos), &consumed);
        if (value == 0)
            return false;
        *out = value;
        return true;
    } catch (...) {
        return false;
    }
}

struct UpstreamResult {
    bool success = false;
    uint64_t code = 0;
};

// Verified working providers (2026-12-30):
//  - wudrm (HTTPS): ~0.5s, CDN-verified codes.
//  - 20770407.xyz: ~2-3s, CDN-verified codes, requires depotId in path.
// Dead/broken upstreams (opensteamtool Cloudflare 403, steam.run 500/502) are
// REMOVED from the auto-failover chain so retries never waste seconds on them.
constexpr size_t kProviderCount = 2;
const char* const kManifestProviderChain[kProviderCount] = {
    OmniEndpoints::Manifest::kWuDrmUrl,
    OmniEndpoints::Manifest::k20770407Url,
};

std::mutex g_failoverMutex;
std::string g_lastGoodManifestBase;
int g_lastGoodCodeSource = -1;
int g_providerFailures[kProviderCount] = {0, 0};
std::chrono::steady_clock::time_point g_providerCooldownUntil[kProviderCount];

bool IsBuiltInProvider(const std::string& base) {
    for (const char* candidate : kManifestProviderChain) {
        if (base == candidate)
            return true;
    }
    return false;
}

UpstreamResult QueryProviderBase(const std::string& base, const std::string& gidStr, uint32_t depotId) {
    UpstreamResult r;
    if (base.empty())
        return r;
    std::string url = base;
    if (url.find("{depotId}") != std::string::npos) {
        if (depotId == 0)
            return r; // providers using {depotId} return 400 without it
        const size_t pos = url.find("{depotId}");
        url.replace(pos, 9, std::to_string(depotId));
    }
    if (url.find("{gid}") != std::string::npos) {
        const size_t pos = url.find("{gid}");
        url.replace(pos, 5, gidStr);
    } else {
        url += "/" + gidStr;
    }
    auto resp = OmniPlatform::Http::Get(url, 4500);
    if (resp.statusCode != 200 || resp.body.empty())
        return r;
    if (base == OmniEndpoints::Manifest::kSteamRunUrl) {
        size_t pos = resp.body.find("\"content\"");
        if (pos == std::string::npos)
            return r;
        size_t q1 = resp.body.find('"', pos + 9);
        if (q1 == std::string::npos)
            return r;
        size_t q2 = resp.body.find('"', q1 + 1);
        if (q2 == std::string::npos)
            return r;
        r.success = ParsePlainUint(resp.body.substr(q1 + 1, q2 - q1 - 1), &r.code);
        return r;
    }
    r.success = ParsePlainUint(resp.body, &r.code);
    return r;
}

} // namespace

// Outside the anonymous namespace so the preset table is unit-testable (tests/test_ipc_metadata.cpp).
std::string ResolveUpstreamBase(const std::string& upstreamEndpoint) {
    std::string configured = upstreamEndpoint;
    if (configured.empty()) {
        configured = Config::GetManifestApiUrl();
    }

    // Preset tokens -> provider base; empty -> primary; anything else is a self-hosted base URL.
    if (configured.empty() || configured == OmniEndpoints::Manifest::kDefaultUpstream ||
        configured == OmniEndpoints::Manifest::kLegacyUpstream) {
        return OmniEndpoints::Manifest::kOpenSteamToolUrl;
    }
    if (configured == OmniEndpoints::Manifest::kSteamRunUpstream) {
        return OmniEndpoints::Manifest::kSteamRunUrl;
    }
    if (configured == OmniEndpoints::Manifest::kWuDrmUpstream) {
        return OmniEndpoints::Manifest::kWuDrmUrl;
    }
    return configured;
}

ManifestDownloadResult RequestManifest(uint32_t depotId, uint64_t manifestId, const std::string& upstreamEndpoint) {
    ManifestDownloadResult res;
    res.depotId = depotId;
    res.manifestId = manifestId;

    const std::string primary = ResolveUpstreamBase(upstreamEndpoint);

    // Sticky last-good, then configured primary, then remaining built-ins. Self-hosted
    // bases are authoritative: no implicit fallbacks (the operator controls mirroring).
    std::vector<std::string> candidates;
    {
        std::lock_guard<std::mutex> lock(g_failoverMutex);
        if (!g_lastGoodManifestBase.empty() && g_lastGoodManifestBase != primary)
            candidates.push_back(g_lastGoodManifestBase);
    }
    candidates.push_back(primary);
    if (IsBuiltInProvider(primary)) {
        for (const char* base : kManifestProviderChain) {
            // Manifest download endpoint differs from request-code template URLs;
            // skip request-code templates containing placeholders here.
            if (std::string(base).find("{") != std::string::npos)
                continue;
            if (std::find(candidates.begin(), candidates.end(), base) == candidates.end())
                candidates.emplace_back(base);
        }
    }

    for (const std::string& baseUrl : candidates) {
        // Only host-root providers (e.g. opensteamtool) expose the keyless /manifest/{depot}/{gid}
        // file endpoint; request-code-only providers (wudrm) return 400 for it and are skipped.
        if (baseUrl == OmniEndpoints::Manifest::kWuDrmUrl)
            continue;
        std::string requestUrl = baseUrl + "/manifest/" + std::to_string(depotId) + "/" + std::to_string(manifestId);
        res.requestUrl = requestUrl;
        spdlog::info("ManifestClient: Fetching manifest for depot {} (manifest_gid: {}) from {}", depotId, manifestId,
                     requestUrl);

        auto httpResp = OmniPlatform::Http::Get(requestUrl, 8000);
        if (httpResp.statusCode == 200 && !httpResp.body.empty()) {
            res.success = true;
            res.payload.assign(httpResp.body.begin(), httpResp.body.end());
            {
                std::lock_guard<std::mutex> lock(g_failoverMutex);
                g_lastGoodManifestBase = baseUrl;
            }
            spdlog::info("ManifestClient: Successfully downloaded manifest for depot {} ({} bytes)", depotId,
                         res.payload.size());
            return res;
        }
        res.errorMessage = httpResp.error.empty() ? ("HTTP " + std::to_string(httpResp.statusCode)) : httpResp.error;
        spdlog::warn("ManifestClient: Failed to fetch manifest for depot {} from {}: {}", depotId, baseUrl,
                     res.errorMessage);
    }

    spdlog::warn("ManifestClient: Failed to fetch manifest for depot {} across {} providers", depotId,
                 candidates.size());
    return res;
}

std::string QueryManifestIdByDepot(uint32_t depotId) {
    std::string luaManifest = LuaConfig::GetManifestId(depotId);
    if (!luaManifest.empty()) {
        return luaManifest;
    }
    return "";
}

uint64_t GetCachedRequestCode(uint64_t manifestGid) {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    LoadDiskCacheLocked();
    auto it = g_positiveCache.find(manifestGid);
    if (it == g_positiveCache.end())
        return 0;
    if (std::chrono::steady_clock::now() - it->second.fetchedAt >= kPositiveTtl) {
        g_positiveCache.erase(it); // expired: CDN will reject with 401
        return 0;
    }
    return it->second.code;
}

bool IsNegativeCached(uint64_t manifestGid) {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    auto it = g_negativeCache.find(manifestGid);
    if (it == g_negativeCache.end())
        return false;
    if (std::chrono::steady_clock::now() - it->second >= kNegativeTtl) {
        g_negativeCache.erase(it);
        return false;
    }
    return true;
}

void StoreRequestCode(uint64_t manifestGid, uint64_t code) {
    if (manifestGid == 0 || code == 0)
        return;
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    LoadDiskCacheLocked();
    g_negativeCache.erase(manifestGid);
    g_positiveCache.insert_or_assign(manifestGid, PositiveEntry{code, std::chrono::steady_clock::now()});
    // Rewrite disk cache WHILE holding g_cacheMutex (never iterate g_positiveCache unlocked).
    RewriteDiskCacheLocked();
}

void MarkRequestCodeFailed(uint64_t manifestGid) {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    g_negativeCache.emplace(manifestGid, std::chrono::steady_clock::now());
    if (g_negativeCache.size() > kMaxCacheEntries) {
        g_negativeCache.clear();
    }
}

void InvalidateRequestCode(uint64_t manifestGid) {
    if (manifestGid == 0)
        return;
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    LoadDiskCacheLocked();
    if (g_positiveCache.erase(manifestGid) == 0)
        return; // nothing cached for this GID
    RewriteDiskCacheLocked();
}

bool RefreshRequestCode(uint64_t manifestGid, uint64_t* outCode, uint32_t depotId) {
    if (!outCode || manifestGid == 0)
        return false;
    *outCode = 0;

    std::string gidStr = std::to_string(manifestGid);
    int start = 0;
    const auto nowT = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(g_failoverMutex);
        if (g_lastGoodCodeSource >= 0 && g_lastGoodCodeSource < static_cast<int>(kProviderCount))
            start = g_lastGoodCodeSource;
    }

    // Two passes: pass 0 skips providers in failure cooldown; pass 1 (only if all
    // failed in pass 0) retries any cooling provider as a last resort.
    for (size_t pass = 0; pass < 2; ++pass) {
        for (size_t step = 0; step < kProviderCount; ++step) {
            const size_t index = (static_cast<size_t>(start) + step) % kProviderCount;
            if (pass == 0) {
                std::lock_guard<std::mutex> lock(g_failoverMutex);
                if (nowT < g_providerCooldownUntil[index])
                    continue;
            }
            UpstreamResult r = QueryProviderBase(kManifestProviderChain[index], gidStr, depotId);
            if (!r.success) {
                std::lock_guard<std::mutex> lock(g_failoverMutex);
                ++g_providerFailures[index];
                if (g_providerFailures[index] >= 2)
                    g_providerCooldownUntil[index] = std::chrono::steady_clock::now() + std::chrono::minutes(5);
                continue;
            }
            StoreRequestCode(manifestGid, r.code);
            *outCode = r.code;
            {
                std::lock_guard<std::mutex> lock(g_failoverMutex);
                g_lastGoodCodeSource = static_cast<int>(index);
                g_providerFailures[index] = 0;
                g_providerCooldownUntil[index] = std::chrono::steady_clock::time_point::min();
            }
            spdlog::info("ManifestClient: Resolved fresh manifest request code {} for GID {} via {}", *outCode,
                         manifestGid, kManifestProviderChain[index]);
            return true;
        }
    }

    spdlog::warn("ManifestClient: Failed to resolve manifest request code for GID {} across all upstreams",
                 manifestGid);
    return false;
}

bool FetchManifestRequestCode(uint64_t manifestGid, uint64_t* outCode, uint32_t depotId) {
    if (!outCode || manifestGid == 0)
        return false;
    *outCode = 0;

    uint64_t cached = GetCachedRequestCode(manifestGid); // enforces 12-min TTL
    if (cached != 0) {
        *outCode = cached;
        return true;
    }

    if (IsNegativeCached(manifestGid))
        return false;
    return RefreshRequestCode(manifestGid, outCode, depotId);
}

} // namespace ManifestClient
