#include "DepotKeyStore.h"

#include "DownloadVerifier.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"
#include "OmniPlatform/SteamTypes.h"

namespace fs = std::filesystem;

namespace Manager {

namespace {
std::atomic<bool> g_stopRefresh{false};     // cooperative cancel for mirror loop between requests
constexpr uint32_t kOmkyMagic = 0x594B4D4F; // "OMKY" in little-endian ('O' | 'M'<<8 | 'K'<<16 | 'Y'<<24)
constexpr uint32_t kCurrentVersion = 1;
#pragma pack(push, 1)
struct DepotKeyHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
};

struct DepotKeyRecord {
    uint32_t depot_id;
    uint8_t key[32];
};
#pragma pack(pop)

std::mutex g_storeMutex;
bool g_initialized = false;
std::vector<DepotKeyRecord> g_records;
// Count from the last base binary loaded (before overlay/config.vdf additions),
// so a local overlay never causes a slightly smaller remote DB to be ignored.
size_t g_baseRecordCount = 0;

// Keys from depotkeys_local.bin plus keys merged via the WebUI/API. Kept
// separate from g_records so persisting the overlay never bakes the whole
// 175k base DB (or config.vdf imports) into depotkeys_local.bin.
std::map<uint32_t, DepotKeyRecord> g_overlayMap;
std::string g_overlayPath;

constexpr uint32_t kMaxRecordCount = 5000000;

bool IsValidDepotKeyHex(const std::string& hex) {
    if (hex.size() != 64)
        return false;
    bool anyNonZero = false;
    for (char c : hex) {
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            return false;
        if (c != '0')
            anyNonZero = true;
    }
    return anyNonZero;
}

bool WriteOverlayFileLocked(const std::string& path, std::string* errorOut) {
    try {
        fs::create_directories(fs::path(path).parent_path());
        const std::string tmpPath = path + ".tmp";
        {
            std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
            if (!out) {
                if (errorOut)
                    *errorOut = "Cannot open overlay file for writing: " + tmpPath;
                return false;
            }
            auto writeU32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
            writeU32(kOmkyMagic);
            writeU32(kCurrentVersion);
            writeU32(static_cast<uint32_t>(g_overlayMap.size()));
            for (const auto& [id, rec] : g_overlayMap) {
                (void)id;
                out.write(reinterpret_cast<const char*>(&rec.depot_id), 4);
                out.write(reinterpret_cast<const char*>(rec.key), 32);
            }
            if (!out) {
                if (errorOut)
                    *errorOut = "Failed writing overlay data";
                return false;
            }
        }
        std::error_code ec;
        fs::rename(tmpPath, path, ec);
        if (ec) {
            fs::remove(path, ec);
            ec.clear();
            fs::rename(tmpPath, path, ec);
        }
        if (ec) {
            if (errorOut)
                *errorOut = "Failed to replace overlay file: " + ec.message();
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        if (errorOut)
            *errorOut = e.what();
        return false;
    }
}

void MergeBatchRecords(std::vector<DepotKeyRecord> incoming, bool overwrite, size_t* addedOut) {
    if (incoming.empty())
        return;
    std::sort(incoming.begin(), incoming.end(),
              [](const DepotKeyRecord& a, const DepotKeyRecord& b) { return a.depot_id < b.depot_id; });

    std::vector<DepotKeyRecord> merged;
    merged.reserve(g_records.size() + incoming.size());
    auto addIt = incoming.begin();
    const auto addEnd = incoming.end();
    for (const auto& existing : g_records) {
        // Group duplicate depot_ids in incoming before existing:
        while (addIt != addEnd && addIt->depot_id < existing.depot_id) {
            const auto depotId = addIt->depot_id;
            merged.push_back(*addIt++);
            while (addIt != addEnd && addIt->depot_id == depotId) {
                if (overwrite)
                    merged.back() = *addIt;
                ++addIt;
            }
        }
        const DepotKeyRecord* chosen = &existing;
        while (addIt != addEnd && addIt->depot_id == existing.depot_id) {
            if (overwrite) {
                chosen = &(*addIt);
            }
            ++addIt;
        }
        merged.push_back(*chosen);
    }
    while (addIt != addEnd) {
        const auto depotId = addIt->depot_id;
        merged.push_back(*addIt++);
        while (addIt != addEnd && addIt->depot_id == depotId) {
            if (overwrite)
                merged.back() = *addIt;
            ++addIt;
        }
    }
    if (addedOut) {
        const size_t oldCount = g_records.size();
        *addedOut = merged.size() > oldCount ? (merged.size() - oldCount) : 0;
    }
    g_records.swap(merged);
}

// Local overlay survives remote depotkeys.bin refreshes. Written by
// tools/depot_key_sync.py --local-overlay (or the user directly) into the
// cache directory next to depotkeys.bin (or Steam root).
bool ImportKeysFromLocalOverlay(const std::string& cacheDir, const std::string& baseBinPath = "") {
    std::vector<std::string> candidates = {
        (fs::path(cacheDir) / "depotkeys_local.bin").generic_string(),
        (fs::path(OmniPlatform::Paths::GetSteamInstallPath()) / "depotkeys_local.bin").generic_string(),
    };
    if (!baseBinPath.empty()) {
        const std::string sibling = (fs::path(baseBinPath).parent_path() / "depotkeys_local.bin").generic_string();
        candidates.insert(candidates.begin(), sibling);
    }
    bool applied = false;
    for (const auto& path : candidates) {
        std::error_code ec;
        if (path.empty() || !fs::is_regular_file(path, ec) || ec)
            continue;
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in)
            continue;
        const auto fileSize = in.tellg();
        if (fileSize < static_cast<std::streamsize>(sizeof(DepotKeyHeader)) ||
            fileSize >
                static_cast<std::streamsize>((sizeof(DepotKeyHeader)) + kMaxRecordCount * sizeof(DepotKeyRecord))) {
            continue;
        }
        in.seekg(0, std::ios::beg);
        std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
        if (!in.read(reinterpret_cast<char*>(buffer.data()), fileSize))
            continue;

        const auto* header = reinterpret_cast<const DepotKeyHeader*>(buffer.data());
        const uint64_t expectedSize =
            sizeof(DepotKeyHeader) + static_cast<uint64_t>(header->count) * sizeof(DepotKeyRecord);
        if (header->magic != kOmkyMagic || header->version != kCurrentVersion || header->count > kMaxRecordCount ||
            expectedSize != buffer.size()) {
            spdlog::warn("DepotKeyStore: Ignoring malformed local overlay {}", path);
            continue;
        }
        const auto* recs = reinterpret_cast<const DepotKeyRecord*>(buffer.data() + sizeof(DepotKeyHeader));
        std::vector<DepotKeyRecord> batch(recs, recs + header->count);
        for (const auto& rec : batch) {
            g_overlayMap[rec.depot_id] = rec;
        }
        if (g_overlayPath.empty())
            g_overlayPath = path;
        MergeBatchRecords(std::move(batch), /*overwrite=*/true, nullptr);
        spdlog::info("DepotKeyStore: Applied {} keys from local overlay ({})", header->count, path);
        applied = true;
        break; // first valid overlay wins
    }
    // Re-apply in-memory WebUI additions on top of a reloaded overlay file so
    // a background remote refresh never drops manual keys.
    if (!g_overlayMap.empty()) {
        std::vector<DepotKeyRecord> pending;
        pending.reserve(g_overlayMap.size());
        for (const auto& [id, rec] : g_overlayMap) {
            (void)id;
            pending.push_back(rec);
        }
        MergeBatchRecords(std::move(pending), /*overwrite=*/true, nullptr);
    }
    return applied;
}

bool ParseBinaryContent(const uint8_t* data, size_t size) {
    if (size < sizeof(DepotKeyHeader)) {
        spdlog::warn("DepotKeyStore: Buffer size {} smaller than header", size);
        return false;
    }

    const auto* header = reinterpret_cast<const DepotKeyHeader*>(data);
    if (header->magic != kOmkyMagic) {
        spdlog::warn("DepotKeyStore: Invalid magic 0x{:08X}", header->magic);
        return false;
    }

    if (header->version != kCurrentVersion) {
        spdlog::warn("DepotKeyStore: Unsupported version {}", header->version);
        return false;
    }

    if (header->count > kMaxRecordCount) {
        spdlog::warn("DepotKeyStore: Implausible record count {}, rejecting payload", header->count);
        return false;
    }

    const uint64_t expectedSize =
        static_cast<uint64_t>(sizeof(DepotKeyHeader)) + static_cast<uint64_t>(header->count) * sizeof(DepotKeyRecord);
    if (static_cast<uint64_t>(size) < expectedSize) {
        spdlog::warn("DepotKeyStore: Buffer size {} smaller than expected payload {}", size, expectedSize);
        return false;
    }

    g_records.resize(header->count);
    const auto* recordsData = reinterpret_cast<const DepotKeyRecord*>(data + sizeof(DepotKeyHeader));
    std::memcpy(g_records.data(), recordsData, static_cast<size_t>(header->count) * sizeof(DepotKeyRecord));

    std::sort(g_records.begin(), g_records.end(),
              [](const DepotKeyRecord& a, const DepotKeyRecord& b) { return a.depot_id < b.depot_id; });

    return true;
}

void ImportKeysFromConfigVdf() {
    std::string steamPath = OmniPlatform::Paths::GetSteamInstallPath();
    std::string vdfPath = (fs::path(steamPath) / "config" / "config.vdf").generic_string();
    if (!fs::exists(vdfPath))
        return;

    std::ifstream in(vdfPath);
    if (!in)
        return;

    std::string line;
    std::regex depotRegex("\"(\\d{3,10})\"");
    std::regex keyRegex("\"DecryptionKey\"\\s*\"([0-9a-fA-F]{64})\"");
    uint32_t currentDepotId = 0;
    size_t imported = 0;

    std::vector<DepotKeyRecord> pending;
    while (std::getline(in, line)) {
        std::smatch m;
        if (std::regex_search(line, m, keyRegex)) {
            if (currentDepotId != 0 && m.size() > 1) {
                std::string keyHex = m[1].str();
                auto keyBytes = OmniPlatform::Encoding::HexToBytes(keyHex);
                if (keyBytes.size() == 32) {
                    DepotKeyRecord rec;
                    rec.depot_id = currentDepotId;
                    std::memcpy(rec.key, keyBytes.data(), 32);
                    pending.push_back(rec);
                }
            }
        } else if (std::regex_search(line, m, depotRegex)) {
            try {
                currentDepotId = static_cast<uint32_t>(std::stoul(m[1].str()));
            } catch (...) {
                currentDepotId = 0;
            }
        }
    }
    MergeBatchRecords(std::move(pending), /*overwrite=*/false, &imported);
    if (imported > 0) {
        spdlog::info("DepotKeyStore: Imported {} additional keys from local Steam config.vdf", imported);
    }
}

// Fetch depotkeys.bin from the first responsive mirror, validate checksum +
// header, apply and persist the cache. minCount gates hot-reload (only
// strictly larger databases win; cold start passes 0). Returns true when a
// valid remote database was seen (even if the count gate rejected it), false
// when every mirror failed. storeLockHeld: cold start already holds
// g_storeMutex; the background thread must take it around the record swap.
bool FetchAndApplyRemoteKeys(size_t minCount, const std::string& targetCacheFile, bool storeLockHeld) {
    // fastly/gcore measured far more responsive in mainland CN where
    // cdn.jsdelivr.net often times out and takes its 6s budget with it.
    const std::vector<std::string> remoteUrls = {
        OmniEndpoints::GitHub::kDepotKeysFastly, OmniEndpoints::GitHub::kDepotKeysGcore,
        OmniEndpoints::GitHub::kDepotKeysJsDelivr, OmniEndpoints::GitHub::kDepotKeysBin};

    for (const auto& url : remoteUrls) {
        if (g_stopRefresh.load(std::memory_order_relaxed))
            return false;
        auto resp = OmniPlatform::Http::Get(url, 10000);
        if (resp.statusCode != 200 || resp.body.empty())
            continue;
        std::string rejection;
        if (!VerifyDownloadChecksumIfPublished(url, resp.body, &rejection)) {
            spdlog::warn("DepotKeyStore: Rejecting remote depot keys from {} ({})", url, rejection);
            continue;
        }
        const uint8_t* rawData = reinterpret_cast<const uint8_t*>(resp.body.data());
        if (!rawData || resp.body.size() < sizeof(DepotKeyHeader))
            continue;
        const auto* header = reinterpret_cast<const DepotKeyHeader*>(rawData);
        if (header->magic != kOmkyMagic || header->version != kCurrentVersion)
            continue;
        if (header->count <= minCount) {
            spdlog::debug("DepotKeyStore: Local cache ({} keys) is up-to-date with remote ({} keys)", minCount,
                          header->count);
            return true;
        }
        if (g_stopRefresh.load(std::memory_order_relaxed))
            return false;
        {
            std::unique_lock<std::mutex> lock(g_storeMutex, std::defer_lock);
            if (!storeLockHeld)
                lock.lock();
            if (!ParseBinaryContent(rawData, resp.body.size()))
                return true;
            g_baseRecordCount = g_records.size();
            ImportKeysFromConfigVdf(); // ParseBinaryContent resets g_records - re-apply local keys
            ImportKeysFromLocalOverlay(fs::path(targetCacheFile).parent_path().generic_string());
            spdlog::info("DepotKeyStore: Loaded {} depot keys from {}", g_records.size(), url);
        }
        try {
            fs::create_directories(fs::path(targetCacheFile).parent_path());
            std::ofstream cacheOut(targetCacheFile, std::ios::binary | std::ios::trunc);
            if (cacheOut) {
                cacheOut.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
                spdlog::info("DepotKeyStore: Saved updated keys to cache ({})", targetCacheFile);
            }
        } catch (const std::exception& e) {
            spdlog::warn("DepotKeyStore: Failed to write cache file: {}", e.what());
        }
        return true;
    }
    return false;
}

// Tracked worker lifetime: an untracked detached thread once rewrote g_records
// (resize + memcpy + sort over ~176k entries) during static destruction -
// SEGFAULT on exit. Waiting here is safe: DepotKeyStore links only into the
// manager CLI, never the injected core, so no DLL-unload abort (cf. 5160120).
//
// `done` is published by the worker so Shutdown() can wait with a deadline.
// A plain join() cannot: unreachable mirrors at 10s each would stall every
// CLI exit path for 40s+ on an unreachable mirror set.
struct BackgroundRefresh {
    std::thread worker;
    std::shared_ptr<std::atomic<bool>> done;
};
std::mutex g_backgroundMutex;
std::unique_ptr<BackgroundRefresh> g_background;

// Shutdown() wait budget covers two worst-case mirror attempts (10s each) plus
// the 5s checksum sidecar request and record swap. Never detach a worker that
// still mutates g_records during static destruction (crashed 176k DB teardown).
constexpr auto kShutdownWaitBudget = std::chrono::seconds(12);

// Called by Initialize with g_storeMutex held: must not join or wait - the
// previous refresh takes that lock around its record swap (deadlock). Only the
// handle is released here; Shutdown() waits, with no store lock held.
void TriggerAsyncBackgroundUpdate(size_t localCount, const std::string& targetCacheFile) {
    std::lock_guard<std::mutex> guard(g_backgroundMutex);
    // One refresh at a time: a second Initialize (CLI re-inits per command,
    // tests repeat it) must not spawn a second worker - the race loser could
    // publish an older database over a newer one.
    if (g_background && g_background->worker.joinable() && !g_background->done->load()) {
        spdlog::debug("DepotKeyStore: background refresh already in flight; not starting another");
        return;
    }
    // `done` is published after the last g_records access: a set flag means
    // reaping cannot block, and the worker is no longer waiting on
    // g_storeMutex, which this caller holds.
    if (g_background && g_background->worker.joinable()) {
        g_background->worker.detach();
    }
    auto refresh = std::make_unique<BackgroundRefresh>();
    refresh->done = std::make_shared<std::atomic<bool>>(false);
    g_stopRefresh.store(false, std::memory_order_relaxed);
    auto done = refresh->done;
    refresh->worker = std::thread([localCount, targetCacheFile, done]() {
        FetchAndApplyRemoteKeys(localCount, targetCacheFile, /*storeLockHeld=*/false);
        done->store(true);
    });
    g_background = std::move(refresh);
}
} // namespace

void DepotKeyStore::Shutdown() {
    // Never called with g_storeMutex held: the worker takes it around the
    // record swap (deadlock).
    g_stopRefresh.store(true, std::memory_order_relaxed);
    std::lock_guard<std::mutex> guard(g_backgroundMutex);
    if (!g_background || !g_background->worker.joinable()) {
        return;
    }
    // Finished worker: join() reaps immediately; only a running one costs the wait.
    if (!g_background->done->load()) {
        const auto deadline = std::chrono::steady_clock::now() + kShutdownWaitBudget;
        while (!g_background->done->load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    if (g_background->done->load()) {
        g_background->worker.join();
    } else {
        // Abandon rather than block exit: the worker may still touch g_records
        // (detach hazard), but stalling every command on unreachable mirrors
        // is worse than that race on exit.
        spdlog::warn("DepotKeyStore: background refresh still running after {}s budget; abandoning it",
                     kShutdownWaitBudget.count());
        g_background->worker.detach();
    }
    g_background.reset();
}

DepotKeyStore::ScopedShutdown::ScopedShutdown() = default;

DepotKeyStore::ScopedShutdown::~ScopedShutdown() {
    DepotKeyStore::Shutdown();
}

void DepotKeyStore::Initialize(const std::string& binFilePath) {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    g_records.clear();
    g_overlayMap.clear();
    g_overlayPath.clear();
    g_initialized = true;

    std::string cacheDir = OmniPlatform::Paths::GetCacheDirectory();
    std::string targetCacheFile = (fs::path(cacheDir) / "depotkeys.bin").generic_string();
    std::string exeSibling =
        (fs::path(OmniPlatform::Process::GetExecutablePath()).parent_path() / "depotkeys.bin").generic_string();

    std::vector<std::string> searchPaths = {binFilePath, targetCacheFile, exeSibling, "depotkeys.bin"};

    // 1. Load from cache or sibling directory if present
    bool loadedFromCache = false;
    size_t localCount = 0;
    std::string loadedBasePath;
    for (const auto& p : searchPaths) {
        std::error_code ec;
        if (!p.empty() && fs::is_regular_file(p, ec) && !ec) {
            std::ifstream inFile(p, std::ios::binary | std::ios::ate);
            if (inFile) {
                std::streamsize fileSize = inFile.tellg();
                if (fileSize <= 0) {
                    continue;
                }
                inFile.seekg(0, std::ios::beg);
                std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
                if (inFile.read(reinterpret_cast<char*>(buffer.data()), fileSize)) {
                    if (ParseBinaryContent(buffer.data(), buffer.size())) {
                        g_baseRecordCount = g_records.size();
                        localCount = g_baseRecordCount;
                        loadedFromCache = true;
                        spdlog::info("DepotKeyStore: Loaded {} depot keys from binary ({})", localCount, p);
                        loadedBasePath = p;
                        break;
                    }
                }
            }
        }
    }

    // 2. If local cache was loaded, trigger non-blocking async background update and return immediately
    if (loadedFromCache && localCount > 0) {
        ImportKeysFromConfigVdf();
        ImportKeysFromLocalOverlay(cacheDir, loadedBasePath);
        spdlog::info("DepotKeyStore: Initialization completed with {} active depot keys from local cache.",
                     g_records.size());
        // Explicit non-default bin path (tests/tools) still merges overlay in
        // memory without kicking off a CDN refresh into the user's cache dir.
        std::error_code canonEc1, canonEc2;
        const auto normLoaded = fs::weakly_canonical(loadedBasePath, canonEc1).lexically_normal().generic_string();
        const auto normTarget = fs::weakly_canonical(targetCacheFile, canonEc2).lexically_normal().generic_string();
        const bool isCustomBaseFile = !loadedBasePath.empty() && !canonEc1 && !canonEc2 && normLoaded != normTarget;
        if (!isCustomBaseFile) {
            TriggerAsyncBackgroundUpdate(localCount, targetCacheFile);
        }
        return;
    }

    // 3. Cold Start Fallback: Fetch from CDN mirrors (accept any valid count).
    const bool remoteUpdated = FetchAndApplyRemoteKeys(0, targetCacheFile, /*storeLockHeld=*/true);
    if (!remoteUpdated) {
        spdlog::warn("DepotKeyStore: No local cache found at {} and all remote CDN mirrors unreachable",
                     targetCacheFile);
        g_baseRecordCount = g_records.size();
    }

    ImportKeysFromConfigVdf();
    ImportKeysFromLocalOverlay(cacheDir);
    spdlog::info("DepotKeyStore: Initialization completed with {} active depot keys.", g_records.size());
}

std::vector<DepotKeyStore::ParsedKeyEntry> DepotKeyStore::ParseKeyEntries(const std::string& text) {
    std::vector<ParsedKeyEntry> out;
    if (text.empty())
        return out;

    // Split into non-empty trimmed lines (forum pastes are almost always line-oriented).
    std::vector<std::string> lines;
    std::istringstream iss(text);
    std::string rawLine;
    while (std::getline(iss, rawLine)) {
        while (!rawLine.empty() &&
               (rawLine.back() == '\r' || rawLine.back() == '\n' || rawLine.back() == ' ' || rawLine.back() == '\t'))
            rawLine.pop_back();
        size_t first = rawLine.find_first_not_of(" \t");
        if (first == std::string::npos)
            continue;
        lines.push_back(rawLine.substr(first));
    }

    auto addParsed = [&](uint32_t depotId, const std::string& hexRaw, const std::string& label) {
        // Dedup within one paste: a repeated depotId replaces its earlier line
        // (unless an invalid later line would clobber a valid earlier one).
        for (auto it = out.begin(); it != out.end();) {
            if (it->valid && it->depotId == depotId && depotId != 0) {
                it = out.erase(it);
            } else {
                ++it;
            }
        }
        ParsedKeyEntry entry;
        entry.depotId = depotId;
        entry.label = label.size() > 80 ? label.substr(0, 77) + "..." : label;
        entry.keyHex = OmniPlatform::Encoding::ToLower(hexRaw);
        entry.valid = depotId >= 1 && IsValidDepotKeyHex(entry.keyHex);
        if (!entry.valid)
            entry.keyHex = hexRaw;
        out.push_back(std::move(entry));
    };

    const std::regex addappidRegex(R"(addappid\s*\(\s*(\d{1,10})\s*,\s*(?:\d+\s*,\s*)?["']?([0-9a-fA-F]{64}))",
                                   std::regex::icase);
    const std::regex pairRegex(R"((\d{1,10})\s*(?:"?\s*[:：=,\t]\s*"?|\s+)\s*([0-9a-fA-F]{64}))", std::regex::icase);
    const std::regex bareIdRegex(R"(^[^\d]*(\d{1,10})[^\d]*$)");
    const std::regex bareKeyRegex(R"(^[^0-9a-fA-F]*([0-9a-fA-F]{64})[^0-9a-fA-F]*$)", std::regex::icase);

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        bool matchedAny = false;

        for (auto it = std::sregex_iterator(line.begin(), line.end(), addappidRegex); it != std::sregex_iterator();
             ++it) {
            uint32_t id = 0;
            try {
                unsigned long long v = std::stoull((*it)[1].str());
                id = v <= 0xFFFFFFFFull ? static_cast<uint32_t>(v) : 0;
            } catch (...) {
            }
            addParsed(id, (*it)[2].str(), line);
            matchedAny = true;
        }
        if (matchedAny)
            continue;

        for (auto it = std::sregex_iterator(line.begin(), line.end(), pairRegex); it != std::sregex_iterator(); ++it) {
            uint32_t id = 0;
            try {
                unsigned long long v = std::stoull((*it)[1].str());
                id = v <= 0xFFFFFFFFull ? static_cast<uint32_t>(v) : 0;
            } catch (...) {
            }
            addParsed(id, (*it)[2].str(), line);
            matchedAny = true;
        }
        if (matchedAny)
            continue;

        // Two-line formats: "123456:\nabcdef..." or VDF "123456"\n"DecryptionKey" "hex"
        std::smatch keyOnlyMatch;
        if (i + 1 < lines.size()) {
            std::smatch idOnlyMatch;
            std::smatch nextKeyMatch;
            if (std::regex_match(line, idOnlyMatch, bareIdRegex) &&
                std::regex_match(lines[i + 1], nextKeyMatch, bareKeyRegex)) {
                try {
                    const unsigned long long v = std::stoull(idOnlyMatch[1].str());
                    if (v > 0 && v <= 0xFFFFFFFFULL) {
                        addParsed(static_cast<uint32_t>(v), nextKeyMatch[1].str(),
                                  line + " -> " + lines[i + 1].substr(0, 30));
                    }
                } catch (...) {
                }
                ++i;
            }
        }
    }
    return out;
}

std::vector<DepotKeyStore::KeyPreviewItem>
DepotKeyStore::PreviewKeyEntries(const std::vector<ParsedKeyEntry>& entries) {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    std::vector<KeyPreviewItem> result;
    result.reserve(entries.size());
    for (const auto& entry : entries) {
        KeyPreviewItem item;
        item.depotId = entry.depotId;
        item.keyHex = entry.keyHex;
        if (!entry.valid) {
            item.status = "invalid";
            result.push_back(std::move(item));
            continue;
        }
        auto it = std::lower_bound(g_records.begin(), g_records.end(), entry.depotId,
                                   [](const DepotKeyRecord& r, uint32_t id) { return r.depot_id < id; });
        if (it == g_records.end() || it->depot_id != entry.depotId) {
            item.status = "new";
        } else {
            item.existingKeyHex = OmniPlatform::Encoding::BytesToHex(it->key, 32);
            item.status = (item.existingKeyHex == entry.keyHex) ? "same" : "conflict";
        }
        result.push_back(std::move(item));
    }
    return result;
}

bool DepotKeyStore::MergeLocalKeys(const std::vector<ParsedKeyEntry>& entries, bool overwrite, size_t* addedOut,
                                   size_t* updatedOut, std::string* errorOut) {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    if (!g_initialized) {
        if (errorOut)
            *errorOut = "DepotKeyStore is not initialized";
        return false;
    }
    size_t added = 0, updated = 0;
    std::vector<DepotKeyRecord> toAdd, toUpdate;
    for (const auto& entry : entries) {
        if (!entry.valid || !IsValidDepotKeyHex(entry.keyHex))
            continue;
        auto keyBytes = OmniPlatform::Encoding::HexToBytes(entry.keyHex);
        if (keyBytes.size() != 32)
            continue;
        DepotKeyRecord rec;
        rec.depot_id = entry.depotId;
        std::memcpy(rec.key, keyBytes.data(), 32);

        auto it = std::lower_bound(g_records.begin(), g_records.end(), entry.depotId,
                                   [](const DepotKeyRecord& r, uint32_t id) { return r.depot_id < id; });
        const bool exists = (it != g_records.end() && it->depot_id == entry.depotId);
        if (!exists) {
            toAdd.push_back(rec);
            g_overlayMap[entry.depotId] = rec;
            ++added;
        } else if (std::memcmp(it->key, rec.key, 32) != 0) {
            if (overwrite) {
                toUpdate.push_back(rec);
                g_overlayMap[entry.depotId] = rec;
                ++updated;
            }
        }
    }
    MergeBatchRecords(std::move(toAdd), /*overwrite=*/false, nullptr);
    MergeBatchRecords(std::move(toUpdate), /*overwrite=*/true, nullptr);

    std::string overlayPath = g_overlayPath;
    if (overlayPath.empty()) {
        overlayPath = (fs::path(OmniPlatform::Paths::GetCacheDirectory()) / "depotkeys_local.bin").generic_string();
        g_overlayPath = overlayPath;
    }
    if (!WriteOverlayFileLocked(overlayPath, errorOut)) {
        return false;
    }
    if (addedOut)
        *addedOut = added;
    if (updatedOut)
        *updatedOut = updated;
    spdlog::info("DepotKeyStore: Merged local keys via API (added={}, updated={}, total={})", added, updated,
                 g_records.size());
    return true;
}
std::string DepotKeyStore::GetKeyForDepot(uint32_t depotId) {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    if (!g_initialized) {
        return "";
    }

    auto it = std::lower_bound(g_records.begin(), g_records.end(), depotId,
                               [](const DepotKeyRecord& rec, uint32_t id) { return rec.depot_id < id; });

    if (it != g_records.end() && it->depot_id == depotId) {
        return OmniPlatform::Encoding::BytesToHex(it->key, 32);
    }
    return "";
}

bool DepotKeyStore::HasKey(uint32_t depotId) {
    return !GetKeyForDepot(depotId).empty();
}

size_t DepotKeyStore::Count() {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    return g_records.size();
}

std::unordered_map<uint32_t, std::string> DepotKeyStore::FindDepotKeysForApp(uint32_t appId,
                                                                             const std::vector<uint32_t>& dlcAppIds) {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    std::unordered_map<uint32_t, std::string> result;
    if (g_records.empty())
        return result;

    auto isCommonRedistOrInvalid = [](uint32_t id) {
        if (id < 10)
            return true;
        // Steamworks Common Redistributables & VC/DirectX runtimes
        if (id >= 228980 && id <= 228999)
            return true;
        return false;
    };

    auto scanRange = [&](uint32_t baseId, uint32_t range) {
        auto it = std::lower_bound(g_records.begin(), g_records.end(), baseId,
                                   [](const DepotKeyRecord& r, uint32_t id) { return r.depot_id < id; });
        uint32_t prev = baseId;
        while (it != g_records.end() && it->depot_id <= baseId + range) {
            if (it->depot_id - prev > kMaxDepotIdGap)
                break;
            if (!isCommonRedistOrInvalid(it->depot_id)) {
                result[it->depot_id] = OmniPlatform::Encoding::BytesToHex(it->key, 32);
            }
            prev = it->depot_id;
            ++it;
        }
    };

    if (appId > 0) {
        scanRange(appId, kDefaultAppDepotScanRange);
    }

    for (uint32_t dlcId : dlcAppIds) {
        if (dlcId > 0) {
            scanRange(dlcId, kDefaultDlcDepotScanRange);
        }
    }

    return result;
}

std::unordered_map<uint32_t, std::string> DepotKeyStore::FindKeysForDepotIds(const std::vector<uint32_t>& depotIds) {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    std::unordered_map<uint32_t, std::string> result;
    if (g_records.empty() || depotIds.empty())
        return result;

    for (uint32_t depotId : depotIds) {
        auto it = std::lower_bound(g_records.begin(), g_records.end(), depotId,
                                   [](const DepotKeyRecord& rec, uint32_t id) { return rec.depot_id < id; });
        if (it != g_records.end() && it->depot_id == depotId) {
            result[depotId] = OmniPlatform::Encoding::BytesToHex(it->key, 32);
        }
    }
    return result;
}

std::unordered_map<uint32_t, std::string>
DepotKeyStore::FindKeysForUnlock(uint32_t appId, const std::vector<uint32_t>& dlcAppIds,
                                 const std::vector<uint32_t>& officialDepotIds) {
    // Exact metadata is the safe source: a DLC AppID is not necessarily a
    // DepotID, and numeric neighborhoods can hold unrelated apps' keys. Legacy
    // fallback only for callers without an official depot list.
    if (!officialDepotIds.empty()) {
        return FindKeysForDepotIds(officialDepotIds);
    }
    return FindDepotKeysForApp(appId, dlcAppIds);
}

} // namespace Manager
