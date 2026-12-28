#include "DlcStore.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>
#include <set>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "OmniPlatform/JsonField.h"
#include "OmniPlatform/OmniEndpoints.h"
#include "OmniPlatform/OmniPlatform.h"
#include "OmniPlatform/SteamTypes.h"

namespace fs = std::filesystem;

namespace Metadata {

namespace {
std::mutex g_dlcMutex;
std::unordered_set<uint32_t> g_knownDlcs;
std::unordered_map<uint32_t, std::vector<uint32_t>> g_baseAppToDlcs;
std::unordered_set<uint32_t> g_pendingFetches;
// Bases whose metadata was read successfully, including those that turned
// out to have no DLC. Without this an app with no DLC is re-queried on
// every CheckAppOwnership call - observed re-querying one app 7 times in
// 35s. A FAILED lookup is deliberately not recorded, so it retries.
std::unordered_set<uint32_t> g_completedFetches;
bool g_initialized = false;

std::string GetDlcCachePath() {
    std::string cacheDir = OmniPlatform::Paths::GetCacheDirectory();
    try {
        if (!fs::exists(cacheDir)) {
            fs::create_directories(cacheDir);
        }
    } catch (...) {
    }
    return (fs::path(cacheDir) / "dlc_cache.bin").generic_string();
}

} // namespace

// Store details drop pre-order and delisted DLC entirely: appdetails answers
// {"<appid>":{"success":false}} for a retired application, and for a live one it
// lists only the DLC that has a store page. Public PICS keeps both - measured on
// 3920610, store listed 2 DLC where PICS listofdlc listed 6, and 4532590 is
// retired yet still has a readable PICS record.
std::vector<uint32_t> DlcStoreParse::StoreDlcArray(const std::string& body) {
    std::vector<uint32_t> ids;
    std::regex dlcArrayRegex(R"regex("dlc"\s*:\s*\[([^\]]*)\])regex");
    std::smatch match;
    if (!std::regex_search(body, match, dlcArrayRegex) || match.size() <= 1) {
        return ids;
    }
    const std::string listStr = match[1].str();
    std::regex idRegex(R"regex((\d+))regex");
    for (auto it = std::sregex_iterator(listStr.begin(), listStr.end(), idRegex); it != std::sregex_iterator(); ++it) {
        try {
            uint32_t id = static_cast<uint32_t>(std::stoul(it->str()));
            if (id > 0) {
                ids.push_back(id);
            }
        } catch (...) {
        }
    }
    return ids;
}

namespace {
// Walks a PICS document to "<appid>": { ... } and returns it with braces.
// Mirrors the manager's FindPicsAppBlock: the exact app root, not the first
// numeric-looking object, and brace-balanced so nested objects stay intact.
std::string FindPicsAppBlock(const std::string& json, uint32_t appId) {
    const std::string rootKey = "\"" + std::to_string(appId) + "\"";
    size_t searchFrom = 0;
    while (true) {
        const size_t keyPos = json.find(rootKey, searchFrom);
        if (keyPos == std::string::npos) {
            return "";
        }
        searchFrom = keyPos + rootKey.size();
        size_t pos = searchFrom;
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
            pos++;
        }
        if (pos >= json.size() || json[pos] != ':') {
            continue;
        }
        pos++;
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
            pos++;
        }
        if (pos >= json.size() || json[pos] != '{') {
            continue;
        }
        const size_t close = OmniPlatform::JsonField::FindContainerEnd(json, pos);
        if (close != std::string::npos) {
            return json.substr(pos, close - pos + 1);
        }
    }
}

} // namespace

// PICS keeps listofdlc as a comma-separated string under "extended".
std::vector<uint32_t> DlcStoreParse::PicsDlcList(const std::string& json, uint32_t appId, bool* outRetired) {
    std::vector<uint32_t> ids;
    const std::string block = FindPicsAppBlock(json, appId);
    if (block.empty()) {
        return ids;
    }
    if (outRetired) {
        *outRetired = OmniPlatform::JsonField::GetString(OmniPlatform::JsonField::ObjectText(block, "common"),
                                                         "app_retired_publisher_request") == "1";
    }
    const std::string list =
        OmniPlatform::JsonField::GetString(OmniPlatform::JsonField::ObjectText(block, "extended"), "listofdlc");
    if (list.empty()) {
        return ids;
    }
    std::regex idRegex(R"regex((\d+))regex");
    for (auto it = std::sregex_iterator(list.begin(), list.end(), idRegex); it != std::sregex_iterator(); ++it) {
        try {
            uint32_t id = static_cast<uint32_t>(std::stoul(it->str()));
            if (id > 0) {
                ids.push_back(id);
            }
        } catch (...) {
        }
    }
    return ids;
}

void DlcStore::Initialize() {
    std::lock_guard<std::mutex> lock(g_dlcMutex);
    if (g_initialized)
        return;
    g_initialized = true;

    std::string cachePath = GetDlcCachePath();
    if (!fs::exists(cachePath)) {
        return;
    }

    try {
        std::ifstream in(cachePath, std::ios::binary);
        if (!in)
            return;

        uint32_t magic = 0;
        uint32_t version = 0;
        uint32_t entryCount = 0;

        in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
        in.read(reinterpret_cast<char*>(&version), sizeof(version));
        in.read(reinterpret_cast<char*>(&entryCount), sizeof(entryCount));

        if (magic != kSteamDlcCacheMagic || version != kSteamDlcCacheVersion) {
            spdlog::warn("DlcStore: Cache file format mismatch or outdated (magic=0x{:X})", magic);
            return;
        }

        for (uint32_t i = 0; i < entryCount && in.good(); ++i) {
            uint32_t baseAppId = 0;
            uint32_t dlcCount = 0;
            if (!in.read(reinterpret_cast<char*>(&baseAppId), sizeof(baseAppId)) ||
                !in.read(reinterpret_cast<char*>(&dlcCount), sizeof(dlcCount))) {
                break;
            }

            if (dlcCount > 10000)
                break; // Boundary sanity check

            std::vector<uint32_t> dlcs(dlcCount);
            if (dlcCount > 0) {
                in.read(reinterpret_cast<char*>(dlcs.data()), sizeof(uint32_t) * dlcCount);
                for (uint32_t dlcId : dlcs) {
                    // Redistributable entries in legacy caches are dropped on
                    // load so stale pollution self-heals without a manual wipe.
                    if (!IsValveRedistributionAppId(dlcId)) {
                        g_knownDlcs.insert(dlcId);
                    }
                }
            }
            g_baseAppToDlcs[baseAppId] = std::move(dlcs);
        }

        spdlog::info("DlcStore: Initialized with {} known DLCs across {} base games", g_knownDlcs.size(),
                     g_baseAppToDlcs.size());
    } catch (const std::exception& e) {
        spdlog::warn("DlcStore: Exception loading cache: {}", e.what());
    }
}

bool DlcStore::IsKnownDlc(uint32_t appId) {
    if (appId == 0)
        return false;

    std::lock_guard<std::mutex> lock(g_dlcMutex);
    return g_knownDlcs.contains(appId);
}

std::vector<uint32_t> DlcStore::GetAllKnownDlcs() {
    std::lock_guard<std::mutex> lock(g_dlcMutex);
    return std::vector<uint32_t>(g_knownDlcs.begin(), g_knownDlcs.end());
}

std::vector<uint32_t> DlcStore::GetDlcsForBases(const std::set<uint32_t>& baseApps) {
    std::lock_guard<std::mutex> lock(g_dlcMutex);
    std::vector<uint32_t> out;
    for (uint32_t base : baseApps) {
        auto it = g_baseAppToDlcs.find(base);
        if (it == g_baseAppToDlcs.end())
            continue;
        for (uint32_t dlcId : it->second) {
            if (std::find(out.begin(), out.end(), dlcId) == out.end()) {
                out.push_back(dlcId);
            }
        }
    }
    return out;
}

void DlcStore::RegisterDlcs(uint32_t baseAppId, const std::vector<uint32_t>& dlcIds) {
    if (baseAppId == 0 || dlcIds.empty())
        return;

    {
        std::lock_guard<std::mutex> lock(g_dlcMutex);
        auto& list = g_baseAppToDlcs[baseAppId];
        for (uint32_t dlcId : dlcIds) {
            // Store pages list Valve redistributables (VC++ runtimes etc.) as
            // "DLC" - never persist or unlock them.
            if (IsValveRedistributionAppId(dlcId) || std::find(list.begin(), list.end(), dlcId) != list.end()) {
                continue;
            }
            list.push_back(dlcId);
            g_knownDlcs.insert(dlcId);
        }
    }

    SaveCache();
}

size_t DlcStore::Count() {
    std::lock_guard<std::mutex> lock(g_dlcMutex);
    return g_knownDlcs.size();
}

void DlcStore::SaveCache() {
    // Serialize the payload under the lock, then perform file I/O outside so
    // ownership hot paths are never blocked by disk latency.
    std::string serialized;
    {
        std::lock_guard<std::mutex> lock(g_dlcMutex);
        serialized.reserve(8 + g_baseAppToDlcs.size() * 8);
        auto appendU32 = [&serialized](uint32_t v) { serialized.append(reinterpret_cast<const char*>(&v), sizeof(v)); };
        appendU32(kSteamDlcCacheMagic);
        appendU32(kSteamDlcCacheVersion);
        appendU32(static_cast<uint32_t>(g_baseAppToDlcs.size()));
        for (const auto& [baseId, dlcs] : g_baseAppToDlcs) {
            appendU32(baseId);
            appendU32(static_cast<uint32_t>(dlcs.size()));
            if (!dlcs.empty()) {
                serialized.append(reinterpret_cast<const char*>(dlcs.data()), sizeof(uint32_t) * dlcs.size());
            }
        }
    }

    try {
        std::string cachePath = GetDlcCachePath();
        std::string tempPath = cachePath + ".tmp";
        {
            std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
            if (!out)
                return;
            out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
            out.flush();
        }
        std::error_code ec;
        fs::rename(tempPath, cachePath, ec);
        if (ec) {
            fs::copy_file(tempPath, cachePath, fs::copy_options::overwrite_existing, ec);
            fs::remove(tempPath, ec);
        }
    } catch (const std::exception& e) {
        spdlog::warn("DlcStore: Failed to save cache: {}", e.what());
    }
}

void DlcStore::AsyncFetchAppDlcs(uint32_t baseAppId) {
    if (baseAppId == 0)
        return;

    {
        std::lock_guard<std::mutex> lock(g_dlcMutex);
        if (g_baseAppToDlcs.contains(baseAppId) || g_pendingFetches.contains(baseAppId) ||
            g_completedFetches.contains(baseAppId)) {
            return;
        }
        g_pendingFetches.insert(baseAppId);
    }

    OmniPlatform::Thread::StartDetached([baseAppId]() {
        // Both sources are consulted and merged, not used as fallbacks: store
        // details and PICS disagree about what counts as DLC, and each knows
        // about ids the other omits. Measured on 3920610: store listed 2 DLC,
        // PICS listofdlc listed 6 (the extra 4 are pre-order). On 4532590 store
        // returns success=false while PICS still has the record.
        std::string storeUrl = std::string(OmniEndpoints::Steam::kAppDetailsApi) +
                               "?appids=" + std::to_string(baseAppId) + "&filters=basic,dlc";
        auto storeResp = OmniPlatform::Http::Get(storeUrl, 6000);
        const bool storeOk = storeResp.statusCode == 200 && !storeResp.body.empty();
        std::vector<uint32_t> storeDlcs;
        if (storeOk) {
            storeDlcs = DlcStoreParse::StoreDlcArray(storeResp.body);
        }

        std::string picsUrl = std::string(OmniEndpoints::Steam::kSteamCmdInfoApi) + std::to_string(baseAppId);
        auto picsResp = OmniPlatform::Http::Get(picsUrl, 8000);
        const bool picsOk = picsResp.statusCode == 200 && !picsResp.body.empty();
        bool retired = false;
        std::vector<uint32_t> picsDlcs;
        if (picsOk) {
            picsDlcs = DlcStoreParse::PicsDlcList(picsResp.body, baseAppId, &retired);
        }

        // Union, preserving store order first. A DLC known to either source is
        // a real DLC; RegisterDlcs still filters Valve redistributables.
        std::vector<uint32_t> fetchedDlcs = storeDlcs;
        for (uint32_t id : picsDlcs) {
            if (std::find(fetchedDlcs.begin(), fetchedDlcs.end(), id) == fetchedDlcs.end()) {
                fetchedDlcs.push_back(id);
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_dlcMutex);
            g_pendingFetches.erase(baseAppId);
            // Only a source that actually answered counts as done; a network
            // failure must stay retryable.
            if (storeOk || picsOk) {
                g_completedFetches.insert(baseAppId);
            }
        }

        if (!fetchedDlcs.empty()) {
            spdlog::info("DlcStore: Discovered {} DLCs for AppID {} (store: {}, PICS: {}{})", fetchedDlcs.size(),
                         baseAppId, storeDlcs.size(), picsDlcs.size(), retired ? ", retired" : "");
            RegisterDlcs(baseAppId, fetchedDlcs);
            return;
        }

        // Nothing found is now reported. This used to be silent, so a game whose
        // DLC could not be discovered looked exactly like a game that has none -
        // the DLC simply never unlocked and the log gave no reason.
        if (retired) {
            spdlog::warn("DlcStore: AppID {} is retired and exposes no DLC list; add its DLCs manually via "
                         "addappid() in a Lua script",
                         baseAppId);
        } else if (!storeOk && !picsOk) {
            spdlog::warn("DlcStore: Could not reach either metadata source for AppID {} (store HTTP {}, PICS HTTP {}); "
                         "DLCs must be added manually",
                         baseAppId, storeResp.statusCode, picsResp.statusCode);
        } else {
            spdlog::info("DlcStore: No DLC listed for AppID {} (store: {}, PICS: {})", baseAppId, storeDlcs.size(),
                         picsDlcs.size());
        }
    });
}

} // namespace Metadata
