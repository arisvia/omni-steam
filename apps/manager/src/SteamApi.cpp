#include "SteamApi.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <iomanip>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "OmniPlatform/JsonField.h"
#include "OmniPlatform/OmniEndpoints.h"
#include "OmniPlatform/OmniPlatform.h"

namespace Manager {
namespace {
namespace Json = OmniPlatform::JsonField;

// Strict all-digits uint32 parse (no sign, no whitespace, no overflow).
bool ParseUint32(std::string_view text, uint32_t& out) {
    if (text.empty() || text.size() > 10)
        return false;
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + static_cast<uint64_t>(c - '0');
        if (value > 0xFFFFFFFFull)
            return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

// Expands a comma-separated DLC id list ("4122450,4123350,...") into
// id vector + placeholder DlcInfo entries tagged with their metadata source.
void AppendDlcIds(const std::string& idList, const char* source, bool availableOnStore, AppDetails& out) {
    static const std::regex idRegex("(\\d+)");
    for (auto it = std::sregex_iterator(idList.begin(), idList.end(), idRegex); it != std::sregex_iterator(); ++it) {
        uint32_t dlcId = 0;
        if (!ParseUint32((*it)[1].str(), dlcId))
            continue;
        out.dlcAppIds.push_back(dlcId);
        out.dlcList.push_back(DlcInfo{dlcId, "DLC " + std::to_string(dlcId), source, availableOnStore, false});
    }
}

// Legacy CDN path fallback (only used for PICS-only apps when no header hash exists).
std::string UnescapeJsonSlashes(std::string url) {
    size_t pos = 0;
    while ((pos = url.find("\\/", pos)) != std::string::npos) {
        url.erase(pos, 1);
        ++pos;
    }
    return url;
}

std::string CapsuleImageUrl(uint32_t appId) {
    return "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/" + std::to_string(appId) +
           "/capsule_231x87.jpg";
}

// Extracts the inner data object from Steam's {"<appId>":{"success":true,"data":{...}}}
// envelope. Previously callers queried the outer document and silently missed
// name/header_image/short_description.
std::string StoreDataBlock(const std::string& body, uint32_t appId) {
    const std::string root = Json::ObjectText(body, std::to_string(appId));
    if (root.empty() || !Json::GetBool(root, "success"))
        return "";
    return Json::ObjectText(root, "data");
}

// PICS common.header_image holds either "header.jpg" or "<hash>/header.jpg".
// Build a URL on the store_item_assets CDN base using the exact hashed path.
std::string PicsHeaderImageUrl(const std::string& commonBlock) {
    const std::string headerObj = Json::ObjectText(commonBlock, "header_image");
    std::string rel = Json::GetString(headerObj, "english");
    if (rel.empty())
        rel = Json::GetString(commonBlock, "header_image");
    if (rel.empty())
        return "";
    if (rel.rfind("http://", 0) == 0 || rel.rfind("https://", 0) == 0)
        return rel;
    // Find the appid from "appid":"..." or caller prepends path separately.
    return rel; // relative asset path; resolved by caller with appId
}

std::string ResolvePicsHeaderImage(const std::string& commonBlock, uint32_t appId) {
    std::string rel = PicsHeaderImageUrl(commonBlock);
    if (rel.empty())
        return "";
    if (rel.rfind("http://", 0) == 0 || rel.rfind("https://", 0) == 0)
        return rel;
    return "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/" + std::to_string(appId) + "/" + rel;
}

// The exact "<appId>": { ... } root in a PICS document, braces included
// ("" when absent) - not the first numeric-looking object.
std::string FindPicsAppBlock(const std::string& json, uint32_t appId) {
    const std::string rootKey = "\"" + std::to_string(appId) + "\"";
    size_t searchFrom = 0;
    while (true) {
        const size_t keyPos = json.find(rootKey, searchFrom);
        if (keyPos == std::string::npos)
            return "";
        searchFrom = keyPos + rootKey.size();
        size_t pos = searchFrom;
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n'))
            pos++;
        if (pos >= json.size() || json[pos] != ':')
            continue;
        pos++;
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n'))
            pos++;
        if (pos >= json.size() || json[pos] != '{')
            continue;
        const size_t close = Json::FindContainerEnd(json, pos);
        if (close != std::string::npos)
            return json.substr(pos, close - pos + 1);
    }
}
} // namespace

std::vector<SearchResultItem> SteamApi::SearchStore(const std::string& query, const std::string& language,
                                                    const std::string& countryCode) {
    std::vector<SearchResultItem> results;
    std::set<uint32_t> seenAppIds;
    if (query.empty())
        return results;

    // 1. Direct AppID lookup if query is purely numeric. Store details reject
    // retired applications even while their public PICS record remains readable.
    std::regex numericRegex("^\\d{3,10}$");
    if (std::regex_match(query, numericRegex)) {
        try {
            uint32_t directId = static_cast<uint32_t>(std::stoul(query));
            auto details = GetAppDetails(directId, language);
            if (!details.name.empty()) {
                SearchResultItem item;
                item.appId = directId;
                item.name = details.name;
                item.tinyImage = details.headerImage.empty() ? CapsuleImageUrl(directId) : details.headerImage;
                results.push_back(item);
                return results;
            }
        } catch (...) {
        }
    }

    std::string encodedQ = OmniPlatform::Encoding::UrlEncode(query);
    std::string effectiveCc = countryCode.empty() ? "US" : countryCode;

    // 2. Primary: Store Search API
    std::string url = std::string(OmniEndpoints::Steam::kStoreSearchApi) + "?term=" + encodedQ + "&l=" + language +
                      "&cc=" + effectiveCc;

    spdlog::info("SteamApi: Querying store search: {}", url);
    auto resp = OmniPlatform::Http::Get(url, 8000);
    if (resp.statusCode == 200 && !resp.body.empty()) {
        const std::string& body = resp.body;
        size_t searchPos = 0;
        while ((searchPos = body.find("\"id\":", searchPos)) != std::string::npos) {
            size_t idStart = searchPos + 5;
            while (idStart < body.size() && (body[idStart] == ' ' || body[idStart] == '\t'))
                idStart++;
            size_t idEnd = idStart;
            while (idEnd < body.size() && std::isdigit(static_cast<unsigned char>(body[idEnd])))
                idEnd++;

            if (idEnd > idStart) {
                try {
                    uint32_t appId = static_cast<uint32_t>(std::stoul(body.substr(idStart, idEnd - idStart)));
                    if (!seenAppIds.contains(appId)) {
                        // Extract the containing item JSON object by balancing braces
                        const size_t blockStart = body.rfind('{', searchPos);
                        const size_t blockEnd = blockStart == std::string::npos
                                                    ? std::string::npos
                                                    : Json::FindContainerEnd(body, blockStart);
                        if (blockStart != std::string::npos && blockEnd != std::string::npos) {
                            const std::string block = body.substr(blockStart, blockEnd - blockStart + 1);
                            std::string name = Json::GetString(block, "name");
                            if (!name.empty()) {
                                seenAppIds.insert(appId);
                                SearchResultItem item;
                                item.appId = appId;
                                item.name = std::move(name);
                                // Use Steam's real tiny_image URL: it includes the
                                // asset hash subfolder for new-style store assets.
                                const std::string tiny = UnescapeJsonSlashes(Json::GetString(block, "tiny_image"));
                                item.tinyImage = tiny.empty() ? CapsuleImageUrl(appId) : tiny;
                                results.push_back(std::move(item));
                            }
                        }
                    }
                } catch (...) {
                }
            }
            searchPos = idEnd;
        }
    }
    // 3. Fallback: Search Suggest API (effective for Chinese / non-Latin terms)
    if (results.empty()) {
        std::string suggestUrl = std::string(OmniEndpoints::Steam::kStoreSuggestApi) + "?term=" + encodedQ +
                                 "&f=games&cc=" + effectiveCc + "&l=" + language;
        auto suggestResp = OmniPlatform::Http::Get(suggestUrl, 6000);
        if (suggestResp.statusCode == 200 && !suggestResp.body.empty()) {
            static const std::regex kSuggestRegex(
                R"regex(data-ds-appid="(\d+)"[^>]*>[\s\S]*?<div class="match_name">([^<]+)</div>)regex");
            auto s_begin = std::sregex_iterator(suggestResp.body.begin(), suggestResp.body.end(), kSuggestRegex);
            auto s_end = std::sregex_iterator();
            for (auto it = s_begin; it != s_end; ++it) {
                std::smatch match = *it;
                try {
                    uint32_t appId = static_cast<uint32_t>(std::stoul(match[1].str()));
                    if (seenAppIds.contains(appId))
                        continue;
                    seenAppIds.insert(appId);

                    SearchResultItem item;
                    item.appId = appId;
                    item.name = match[2].str();
                    item.tinyImage = CapsuleImageUrl(appId);
                    results.push_back(item);
                } catch (...) {
                }
            }
        }
    }

    spdlog::info("SteamApi: Found {} matching games for '{}'", results.size(), query);
    return results;
}
AppDetails SteamApi::GetAppDetails(uint32_t appId, const std::string& language) {
    AppDetails details;
    details.appId = appId;
    details.storeAvailable = false;

    std::string url =
        std::string(OmniEndpoints::Steam::kAppDetailsApi) + "?appids=" + std::to_string(appId) + "&l=" + language;
    const std::string picsUrl = std::string(OmniEndpoints::Steam::kSteamCmdInfoApi) + std::to_string(appId);

    // Fetch store details and public PICS concurrently: previously serial
    // 6s + 8s timeouts stacked to ~14s on slow networks.
    spdlog::info("SteamApi: Fetching app details + PICS concurrently for {}", appId);
    auto storeFuture = std::async(std::launch::async, [url]() { return OmniPlatform::Http::Get(url, 6000); });
    auto picsFuture = std::async(std::launch::async, [picsUrl]() { return OmniPlatform::Http::Get(picsUrl, 8000); });
    auto resp = storeFuture.get();
    auto picsResp = picsFuture.get();
    if (resp.statusCode == 200 && !resp.body.empty() && resp.body.find("\"success\":true") != std::string::npos) {
        details.storeAvailable = true;
        details.isSuccess = true;
        const std::string dataBlock = StoreDataBlock(resp.body, appId);
        const std::string& src = dataBlock.empty() ? resp.body : dataBlock;
        details.name = Json::GetString(src, "name");
        details.type = Json::GetString(src, "type");
        details.headerImage = UnescapeJsonSlashes(Json::GetString(src, "header_image"));
        details.description = Json::GetString(src, "short_description");
        details.nameSource = "store";

        std::regex dlcArrayRegex("\"dlc\"\\s*:\\s*\\[([^\\]]+)\\]");
        std::smatch dlcMatch;
        if (std::regex_search(src, dlcMatch, dlcArrayRegex) && dlcMatch.size() > 1) {
            AppendDlcIds(dlcMatch[1].str(), "store", true, details);
        }
    } else {
        spdlog::warn("SteamApi: Store details unavailable for {} (HTTP {})", appId, resp.statusCode);
    }

    // Public PICS metadata retains pre-order and delisted DLC that store details
    // omit. Query it for every application, not only after a store failure.
    spdlog::info("SteamApi: Public PICS response for {} (HTTP {}, {} bytes, error='{}')", appId, picsResp.statusCode,
                 picsResp.body.size(), picsResp.error);
    if (picsResp.statusCode == 200 && !picsResp.body.empty()) {
        auto pics = ParsePicsAppDetails(picsResp.body, appId);
        if (pics.hasPics) {
            details = MergeAppDetails(details, pics);
        }
        // Reuse the SAME PICS response for depots instead of a second 8s HTTP GET.
        details.depots = ParsePicsDepots(picsResp.body, appId);
    }

    spdlog::info("SteamApi: Parsed details for {} ({}): {} DLCs found", details.name, appId, details.dlcAppIds.size());
    return details;
}

std::string SteamApi::GetPicsAppName(uint32_t appId) {
    if (appId == 0) {
        return "";
    }
    const auto resp =
        OmniPlatform::Http::Get(std::string(OmniEndpoints::Steam::kSteamCmdInfoApi) + std::to_string(appId), 6000);
    if (resp.statusCode != 200 || resp.body.empty()) {
        return "";
    }
    return ParsePicsAppDetails(resp.body, appId).name;
}

void SteamApi::FillMissingDlcNames(std::vector<DlcInfo>& dlcList) {
    static std::mutex cacheMutex;
    static std::map<uint32_t, std::string> nameCache;
    std::vector<uint32_t> missing;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        for (auto& dlc : dlcList) {
            if (dlc.name.rfind("DLC ", 0) != 0)
                continue;
            auto it = nameCache.find(dlc.dlcId);
            if (it != nameCache.end()) {
                if (!it->second.empty())
                    dlc.name = it->second;
            } else {
                missing.push_back(dlc.dlcId);
            }
        }
    }
    if (missing.empty())
        return;

    // Fetch uncached DLC names concurrently (bounded to 8 workers) instead of
    // serial 6s-timeout HTTP requests that used to stall appdetails for a minute.
    std::vector<std::string> fetched(missing.size());
    std::atomic<size_t> nextIndex{0};
    std::vector<std::future<void>> workers;
    const size_t workerCount = std::min<size_t>(8, missing.size());
    for (size_t w = 0; w < workerCount; ++w) {
        workers.push_back(std::async(std::launch::async, [&, fetchedPtr = &fetched]() mutable {
            while (true) {
                size_t idx = nextIndex.fetch_add(1);
                if (idx >= missing.size())
                    break;
                try {
                    (*fetchedPtr)[idx] = GetPicsAppName(missing[idx]);
                } catch (...) {
                }
            }
        }));
    }
    for (auto& f : workers)
        f.wait();

    std::lock_guard<std::mutex> lock(cacheMutex);
    for (size_t i = 0; i < missing.size(); ++i) {
        if (nameCache.size() > 10000)
            nameCache.clear();
        if (fetched[i].empty())
            continue; // transient failure: allow retry next open instead of caching "" forever
        nameCache[missing[i]] = fetched[i];
        if (!fetched[i].empty()) {
            for (auto& dlc : dlcList) {
                if (dlc.dlcId == missing[i])
                    dlc.name = fetched[i];
            }
        }
    }
}

AppDetails SteamApi::ParsePicsAppDetails(const std::string& json, uint32_t appId) {
    AppDetails pics;
    pics.appId = appId;
    pics.isSuccess = false;
    pics.storeAvailable = false;
    pics.nameSource = "pics";
    const std::string block = FindPicsAppBlock(json, appId);
    if (block.empty()) {
        return pics;
    }
    pics.hasPics = true;
    pics.isSuccess = true;
    const std::string common = Json::ObjectText(block, "common");
    const std::string extended = Json::ObjectText(block, "extended");
    pics.name = Json::GetString(common, "name");
    pics.type = Json::GetString(common, "type");
    pics.headerImage = ResolvePicsHeaderImage(common, appId);
    pics.retired = Json::GetString(common, "app_retired_publisher_request") == "1";
    const std::string dlcList = Json::GetString(extended, "listofdlc");
    if (!dlcList.empty()) {
        AppendDlcIds(dlcList, "pics", false, pics);
    }
    return pics;
}

AppDetails SteamApi::MergeAppDetails(const AppDetails& store, const AppDetails& pics) {
    AppDetails merged = store;
    merged.hasPics = pics.hasPics;
    merged.retired = pics.retired;
    if (merged.name.empty()) {
        merged.name = pics.name;
        merged.type = pics.type;
        merged.nameSource = pics.nameSource;
    }
    if (merged.headerImage.empty()) {
        merged.headerImage = pics.headerImage;
    }
    std::map<uint32_t, DlcInfo> unique;
    for (const auto& dlc : store.dlcList) {
        unique.emplace(dlc.dlcId, dlc);
    }
    for (const auto& dlc : pics.dlcList) {
        auto [it, inserted] = unique.emplace(dlc.dlcId, dlc);
        if (!inserted) {
            it->second.source = "store+pics";
            it->second.availableOnStore = true;
        }
    }
    merged.dlcAppIds.clear();
    merged.dlcList.clear();
    for (const auto& [dlcId, dlc] : unique) {
        merged.dlcAppIds.push_back(dlcId);
        merged.dlcList.push_back(dlc);
    }
    merged.isSuccess = store.isSuccess || pics.hasPics;
    if (merged.type.empty()) {
        merged.type = pics.type;
    }
    return merged;
}
std::vector<AppDepotInfo> SteamApi::GetAppDepots(uint32_t appId) {
    std::vector<AppDepotInfo> depots;
    if (appId == 0) {
        return depots;
    }

    const std::string url = std::string(OmniEndpoints::Steam::kSteamCmdInfoApi) + std::to_string(appId);
    spdlog::info("SteamApi: Fetching depots metadata from {}", url);
    const auto resp = OmniPlatform::Http::Get(url, 8000);
    if (resp.statusCode != 200 || resp.body.empty()) {
        spdlog::warn("SteamApi: Could not fetch depots metadata for {} (HTTP {})", appId, resp.statusCode);
        return depots;
    }
    depots = ParsePicsDepots(resp.body, appId);
    spdlog::info("SteamApi: Resolved {} official depots for AppID {}", depots.size(), appId);
    return depots;
}

std::vector<AppDepotInfo> SteamApi::ParsePicsDepots(const std::string& json, uint32_t appId) {
    std::vector<AppDepotInfo> depots;
    const std::string app = FindPicsAppBlock(json, appId);
    if (app.empty()) {
        return depots;
    }
    const std::string depotsBlock = Json::ObjectText(app, "depots");
    if (depotsBlock.empty()) {
        return depots;
    }
    // Depot entries are keyed by their numeric depot id; non-numeric siblings
    // ("branches", ...) are configuration, not depots.
    Json::ObjectMembers members(std::string_view(depotsBlock).substr(1));
    std::string_view key, content;
    while (members.Next(key, content)) {
        if (key.empty() || content.empty() || content.front() != '{') {
            continue;
        }
        uint32_t depotId = 0;
        if (!ParseUint32(key, depotId) || depotId == 0) {
            continue;
        }
        AppDepotInfo info;
        info.depotId = depotId;
        info.isShared = content.find("\"sharedinstall\"") != std::string_view::npos ||
                        content.find("\"depotfromapp\"") != std::string_view::npos;
        info.hasManifests = content.find("\"manifests\"") != std::string_view::npos;
        uint32_t dlcAppId = 0;
        if (ParseUint32(Json::GetString(content, "dlcappid"), dlcAppId)) {
            info.dlcAppId = dlcAppId;
        }
        depots.push_back(info);
    }
    return depots;
}

} // namespace Manager
