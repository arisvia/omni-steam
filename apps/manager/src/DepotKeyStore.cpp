#include "DepotKeyStore.h"

#include "DownloadVerifier.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>
#include <spdlog/spdlog.h>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"
#include "OmniPlatform/SteamTypes.h"

namespace fs = std::filesystem;

namespace Manager {

namespace {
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

constexpr uint32_t kMaxRecordCount = 5000000;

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

    while (std::getline(in, line)) {
        std::smatch m;
        if (std::regex_search(line, m, keyRegex)) {
            if (currentDepotId != 0 && m.size() > 1) {
                std::string keyHex = m[1].str();
                auto keyBytes = OmniPlatform::Encoding::HexToBytes(keyHex);
                if (keyBytes.size() == 32) {
                    auto it = std::lower_bound(g_records.begin(), g_records.end(), currentDepotId,
                                               [](const DepotKeyRecord& r, uint32_t id) { return r.depot_id < id; });
                    if (it == g_records.end() || it->depot_id != currentDepotId) {
                        DepotKeyRecord rec;
                        rec.depot_id = currentDepotId;
                        std::memcpy(rec.key, keyBytes.data(), 32);
                        g_records.insert(it, rec);
                        imported++;
                    }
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
    if (imported > 0) {
        spdlog::info("DepotKeyStore: Imported {} additional keys from local Steam config.vdf", imported);
    }
}

void TriggerAsyncBackgroundUpdate(size_t localCount, const std::string& targetCacheFile) {
    std::thread([localCount, targetCacheFile]() {
        std::vector<std::string> remoteUrls = {
            OmniEndpoints::GitHub::kDepotKeysJsDelivr, OmniEndpoints::GitHub::kDepotKeysFastly,
            OmniEndpoints::GitHub::kDepotKeysGcore, OmniEndpoints::GitHub::kDepotKeysBin};

        for (const auto& url : remoteUrls) {
            auto resp = OmniPlatform::Http::Get(url, 6000);
            if (resp.statusCode == 200 && !resp.body.empty()) {
                std::string rejection;
                if (!VerifyDownloadChecksumIfPublished(url, resp.body, &rejection)) {
                    spdlog::warn("DepotKeyStore: Rejecting remote update from {} ({})", url, rejection);
                    continue;
                }
                const uint8_t* rawData = reinterpret_cast<const uint8_t*>(resp.body.data());
                if (rawData && resp.body.size() >= sizeof(DepotKeyHeader)) {
                    const auto* header = reinterpret_cast<const DepotKeyHeader*>(rawData);
                    if (header->magic == kOmkyMagic && header->version == kCurrentVersion) {
                        if (header->count > localCount) {
                            std::lock_guard<std::mutex> lock(g_storeMutex);
                            if (ParseBinaryContent(rawData, resp.body.size())) {
                                ImportKeysFromConfigVdf(); // ParseBinaryContent resets g_records - re-apply local keys
                                spdlog::info(
                                    "DepotKeyStore: Background update hot-reloaded {} depot keys (was {}) from {}",
                                    g_records.size(), localCount, url);
                                try {
                                    fs::create_directories(fs::path(targetCacheFile).parent_path());
                                    std::ofstream cacheOut(targetCacheFile, std::ios::binary | std::ios::trunc);
                                    if (cacheOut) {
                                        cacheOut.write(resp.body.data(), resp.body.size());
                                        spdlog::info("DepotKeyStore: Saved background updated keys to cache ({})",
                                                     targetCacheFile);
                                    }
                                } catch (...) {
                                }
                            }
                        } else {
                            spdlog::debug("DepotKeyStore: Local cache ({} keys) is up-to-date with remote ({} keys)",
                                          localCount, header->count);
                        }
                        break;
                    }
                }
            }
        }
    }).detach();
}
} // namespace

void DepotKeyStore::Initialize(const std::string& binFilePath) {
    std::lock_guard<std::mutex> lock(g_storeMutex);
    g_records.clear();
    g_initialized = true;

    std::string cacheDir = OmniPlatform::Paths::GetCacheDirectory();
    std::string targetCacheFile = (fs::path(cacheDir) / "depotkeys.bin").generic_string();
    std::string exeSibling =
        (fs::path(OmniPlatform::Process::GetExecutablePath()).parent_path() / "depotkeys.bin").generic_string();

    std::vector<std::string> searchPaths = {binFilePath, targetCacheFile, exeSibling, "depotkeys.bin"};

    // 1. Load from cache or sibling directory if present
    bool loadedFromCache = false;
    size_t localCount = 0;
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
                        localCount = g_records.size();
                        loadedFromCache = true;
                        spdlog::info("DepotKeyStore: Loaded {} depot keys from binary ({})", localCount, p);
                        break;
                    }
                }
            }
        }
    }

    // 2. If local cache was loaded, trigger non-blocking async background update and return immediately
    if (loadedFromCache && localCount > 0) {
        ImportKeysFromConfigVdf();
        spdlog::info("DepotKeyStore: Initialization completed with {} active depot keys from local cache.",
                     g_records.size());
        TriggerAsyncBackgroundUpdate(localCount, targetCacheFile);
        return;
    }

    // 3. Cold Start Fallback: Fetch from CDN mirrors
    std::vector<std::string> remoteUrls = {
        OmniEndpoints::GitHub::kDepotKeysJsDelivr, OmniEndpoints::GitHub::kDepotKeysFastly,
        OmniEndpoints::GitHub::kDepotKeysGcore, OmniEndpoints::GitHub::kDepotKeysBin};

    bool remoteUpdated = false;
    for (const auto& url : remoteUrls) {
        spdlog::info("DepotKeyStore: Checking remote depot keys from {}", url);
        auto resp = OmniPlatform::Http::Get(url, 6000);
        if (resp.statusCode == 200 && !resp.body.empty()) {
            std::string rejection;
            if (!VerifyDownloadChecksumIfPublished(url, resp.body, &rejection)) {
                spdlog::warn("DepotKeyStore: Rejecting remote depot keys from {} ({})", url, rejection);
                continue;
            }
            const uint8_t* rawData = reinterpret_cast<const uint8_t*>(resp.body.data());
            if (rawData && resp.body.size() >= sizeof(DepotKeyHeader)) {
                const auto* header = reinterpret_cast<const DepotKeyHeader*>(rawData);
                if (header->magic == kOmkyMagic && header->version == kCurrentVersion) {
                    if (ParseBinaryContent(rawData, resp.body.size())) {
                        spdlog::info("DepotKeyStore: Downloaded depot keys ({} entries) from {}", g_records.size(),
                                     url);
                        try {
                            fs::create_directories(fs::path(targetCacheFile).parent_path());
                            std::ofstream cacheOut(targetCacheFile, std::ios::binary | std::ios::trunc);
                            if (cacheOut) {
                                cacheOut.write(resp.body.data(), resp.body.size());
                                spdlog::info("DepotKeyStore: Saved updated keys to cache ({})", targetCacheFile);
                            }
                        } catch (const std::exception& e) {
                            spdlog::warn("DepotKeyStore: Failed to write cache file: {}", e.what());
                        }
                    }
                    remoteUpdated = true;
                    break;
                }
            }
        }
    }

    if (!remoteUpdated) {
        spdlog::warn("DepotKeyStore: No local cache found at {} and all remote CDN mirrors unreachable",
                     targetCacheFile);
    }

    ImportKeysFromConfigVdf();
    spdlog::info("DepotKeyStore: Initialization completed with {} active depot keys.", g_records.size());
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
    // Base depots come from exact SteamCMD metadata when available; DLC depots
    // live in their own app records, so always merge the DLC key blocks too.
    auto result = officialDepotIds.empty() ? FindDepotKeysForApp(appId) : FindKeysForDepotIds(officialDepotIds);
    auto dlcKeys = FindDepotKeysForApp(0, dlcAppIds);
    result.insert(dlcKeys.begin(), dlcKeys.end());
    return result;
}

} // namespace Manager
