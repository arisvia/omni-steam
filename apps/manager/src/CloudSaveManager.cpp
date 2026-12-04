#include "CloudSaveManager.h"

#include "CloudSavePath.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <vector>

#include "OmniPlatform/OmniPaths.h"
#include "OmniPlatform/OmniPlatform.h"

#if defined(OMNI_PLATFORM_WINDOWS)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace Manager {

namespace {
std::string GetCurrentTimestamp() {
    auto now = std::chrono::system_clock::now();
    std::time_t in_time_t = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
#if defined(OMNI_PLATFORM_WINDOWS)
    if (localtime_s(&tmBuf, &in_time_t) != 0)
        return {};
#else
    if (!localtime_r(&in_time_t, &tmBuf))
        return {};
#endif
    std::stringstream ss;
    ss << std::put_time(&tmBuf, "%Y%m%d_%H%M%S");
    return ss.str();
}

// MKCOL fails unless every parent exists, so create each path level in turn.
void EnsureRemoteDirs(const WebDavConfig& webdav, const std::string& appRemoteDir, const std::string& relativePath,
                      std::set<std::string>& attempted) {
    std::string accumulated = appRemoteDir;
    std::istringstream stream(relativePath);
    std::string component;
    while (std::getline(stream, component, '/')) {
        if (component.empty())
            continue;
        accumulated += "/" + component;
        if (attempted.insert(accumulated).second) {
            WebDavClient::MkCol(webdav, accumulated);
        }
    }
}

// Extracts raw child entry paths from a Depth-1 PROPFIND multistatus document
// with only raw query/fragment delimiters stripped (callers decode once).
std::vector<std::string> ParsePropFindHrefs(const std::string& xml) {
    static const std::regex hrefRe(R"(<(?:[A-Za-z0-9]+:)?href>\s*([^<]+?)\s*</(?:[A-Za-z0-9]+:)?href>)");
    std::vector<std::string> hrefs;
    for (auto it = std::sregex_iterator(xml.begin(), xml.end(), hrefRe); it != std::sregex_iterator(); ++it) {
        std::string href = (*it)[1].str();
        const size_t queryOrFrag = href.find_first_of("?#");
        if (queryOrFrag != std::string::npos)
            href = href.substr(0, queryOrFrag);
        hrefs.push_back(href);
    }
    return hrefs;
}

std::string EncodeRemotePath(const std::string& relativePath) {
    std::string encoded;
    size_t start = 0;
    while (start <= relativePath.size()) {
        const size_t slash = relativePath.find('/', start);
        const std::string segment =
            (slash == std::string::npos) ? relativePath.substr(start) : relativePath.substr(start, slash - start);
        if (!encoded.empty())
            encoded += '/';
        encoded += OmniPlatform::Encoding::UrlEncode(segment);
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    return encoded;
}

class AppLockGuard {
public:
    explicit AppLockGuard(uint32_t appId) : m_appId(appId) {
        if (appId == 0)
            return;
        std::string lockDir = (fs::path(OmniPlatform::Paths::GetCacheDirectory()) / "locks").generic_string();
        try {
            fs::create_directories(lockDir);
        } catch (...) {
        }
        std::string lockPath = (fs::path(lockDir) / ("cloud_" + std::to_string(appId) + ".lock")).generic_string();
#if defined(OMNI_PLATFORM_WINDOWS)
        m_handle = CreateFileA(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_handle != INVALID_HANDLE_VALUE) {
            m_acquired = true;
        }
#else
        m_fd = open(lockPath.c_str(), O_CREAT | O_RDWR, 0666);
        if (m_fd >= 0) {
            if (flock(m_fd, LOCK_EX | LOCK_NB) == 0) {
                m_acquired = true;
            } else {
                close(m_fd);
                m_fd = -1;
            }
        }
#endif
        if (m_acquired) {
            spdlog::debug("CloudSaveManager: AppLockGuard acquired for AppID {}", m_appId);
        }
    }
    ~AppLockGuard() {
#if defined(OMNI_PLATFORM_WINDOWS)
        if (m_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
#else
        if (m_fd >= 0) {
            flock(m_fd, LOCK_UN);
            close(m_fd);
            m_fd = -1;
        }
#endif
    }

    AppLockGuard(const AppLockGuard&) = delete;
    AppLockGuard& operator=(const AppLockGuard&) = delete;
    AppLockGuard(AppLockGuard&&) = delete;
    AppLockGuard& operator=(AppLockGuard&&) = delete;

    bool IsAcquired() const { return m_acquired; }

private:
    uint32_t m_appId = 0;
    bool m_acquired = false;
#if defined(OMNI_PLATFORM_WINDOWS)
    HANDLE m_handle = INVALID_HANDLE_VALUE;
#else
    int m_fd = -1;
#endif
};

} // namespace
static std::mutex g_statusMutex;
static std::atomic<uint64_t> g_statusTempSeq{0};

// Test-only override for save-location discovery (see header). Empty function
// restores the production SavePathResolver::LocateSaveDirectories behaviour.
static std::function<std::vector<SaveLocation>(uint32_t)> g_locationProviderForTests;

void CloudSaveManager::SetLocationProviderForTests(std::function<std::vector<SaveLocation>(uint32_t)> provider) {
    g_locationProviderForTests = std::move(provider);
}

static std::vector<SaveLocation> ResolveSaveLocations(uint32_t appId) {
    if (g_locationProviderForTests)
        return g_locationProviderForTests(appId);
    return SavePathResolver::LocateSaveDirectories(appId);
}

std::vector<std::string> PruneTimestamps(const std::vector<std::string>& timestamps, size_t keep) {
    // Deduplicate, then order newest-first: the fixed-width YYYYMMDD_HHMMSS
    // format makes descending lexicographic order chronological order.
    const std::set<std::string> unique(timestamps.begin(), timestamps.end());
    const std::vector<std::string> newestFirst(unique.rbegin(), unique.rend());
    std::vector<std::string> doomed;
    for (size_t i = keep; i < newestFirst.size(); ++i)
        doomed.push_back(newestFirst[i]);
    return doomed;
}

static std::string GetStatusFilePath() {
    return (fs::path(OmniPlatform::Paths::GetConfigDirectory()) / "cloud_status.json").generic_string();
}

static std::string UnescapeJson(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '\\' && i + 1 < input.size()) {
            char next = input[++i];
            switch (next) {
                case '"':
                    out += '"';
                    break;
                case '\\':
                    out += '\\';
                    break;
                case '/':
                    out += '/';
                    break;
                case 'b':
                    out += '\b';
                    break;
                case 'f':
                    out += '\f';
                    break;
                case 'n':
                    out += '\n';
                    break;
                case 'r':
                    out += '\r';
                    break;
                case 't':
                    out += '\t';
                    break;
                default:
                    out += next;
                    break;
            }
        } else {
            out += input[i];
        }
    }
    return out;
}

static std::vector<CloudSyncStatus> GetAllSyncStatusesUnlocked() {
    std::vector<CloudSyncStatus> list;
    std::string path = GetStatusFilePath();
    if (!fs::exists(path)) {
        return list;
    }
    std::ifstream in(path);
    if (!in) {
        return list;
    }
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    static const std::regex objRe(
        R"raw(\{\s*"appId"\s*:\s*(\d+)\s*,\s*"action"\s*:\s*"((?:\\.|[^"\\])*)"\s*,\s*"status"\s*:\s*"((?:\\.|[^"\\])*)"\s*,\s*"timestamp"\s*:\s*"((?:\\.|[^"\\])*)"\s*,\s*"fileCount"\s*:\s*(\d+)\s*,\s*"totalBytes"\s*:\s*(\d+)\s*,\s*"message"\s*:\s*"((?:\\.|[^"\\])*)"\s*\})raw");
    for (auto it = std::sregex_iterator(content.begin(), content.end(), objRe); it != std::sregex_iterator(); ++it) {
        CloudSyncStatus s;
        s.appId = static_cast<uint32_t>(std::stoul((*it)[1].str()));
        s.action = UnescapeJson((*it)[2].str());
        s.status = UnescapeJson((*it)[3].str());
        s.timestamp = UnescapeJson((*it)[4].str());
        s.fileCount = static_cast<size_t>(std::stoull((*it)[5].str()));
        s.totalBytes = static_cast<size_t>(std::stoull((*it)[6].str()));
        s.message = UnescapeJson((*it)[7].str());
        list.push_back(s);
    }
    return list;
}

std::vector<CloudSyncStatus> CloudSaveManager::GetAllSyncStatuses() {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    return GetAllSyncStatusesUnlocked();
}
std::optional<CloudSyncStatus> CloudSaveManager::GetSyncStatus(uint32_t appId) {
    auto all = GetAllSyncStatuses();
    for (const auto& s : all) {
        if (s.appId == appId) {
            return s;
        }
    }
    return std::nullopt;
}

void CloudSaveManager::RecordSyncStatus(const CloudSyncStatus& status) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    auto all = GetAllSyncStatusesUnlocked();
    bool found = false;
    for (auto& s : all) {
        if (s.appId == status.appId) {
            s = status;
            found = true;
            break;
        }
    }
    if (!found) {
        all.push_back(status);
    }

    std::ostringstream json;
    json << "[\n";
    for (size_t i = 0; i < all.size(); ++i) {
        const auto& s = all[i];
        json << "  {\n"
             << "    \"appId\": " << s.appId << ",\n"
             << "    \"action\": \"" << OmniPlatform::Encoding::EscapeJson(s.action) << "\",\n"
             << "    \"status\": \"" << OmniPlatform::Encoding::EscapeJson(s.status) << "\",\n"
             << "    \"timestamp\": \"" << OmniPlatform::Encoding::EscapeJson(s.timestamp) << "\",\n"
             << "    \"fileCount\": " << s.fileCount << ",\n"
             << "    \"totalBytes\": " << s.totalBytes << ",\n"
             << "    \"message\": \"" << OmniPlatform::Encoding::EscapeJson(s.message) << "\"\n"
             << "  }" << (i + 1 < all.size() ? "," : "") << "\n";
    }
    json << "]\n";

    try {
        std::string path = GetStatusFilePath();
        std::string dir = fs::path(path).parent_path().string();
        if (!dir.empty()) {
            fs::create_directories(dir);
        }
        const uint64_t seq = g_statusTempSeq.fetch_add(1, std::memory_order_relaxed);
        std::string tempPath =
            path + ".tmp." + std::to_string(OmniPlatform::Process::GetCurrentProcessId()) + "." + std::to_string(seq);
        {
            std::ofstream out(tempPath, std::ios::trunc);
            if (!out)
                return;
            out << json.str();
        }
        std::error_code ec;
        fs::rename(tempPath, path, ec);
        if (ec) {
            fs::copy_file(tempPath, path, fs::copy_options::overwrite_existing, ec);
            fs::remove(tempPath, ec);
        }
    } catch (...) {
    }
}

std::string CloudSaveManager::GetLocalBackupDirectory(uint32_t appId) {
    return (fs::path(OmniPlatform::Paths::GetConfigDirectory()) / "backups" / std::to_string(appId)).generic_string();
}

// Backup namespace component for a save location. Falls back to a sanitized
// description for injected/legacy locations that carry no key.
std::string BackupLocationKey(const SaveLocation& loc) {
    if (!loc.key.empty())
        return loc.key;
    std::string out;
    for (char c : loc.description) {
        const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                          c == '_' || c == '.';
        out.push_back(safe ? c : '_');
    }
    while (!out.empty() && out.front() == '.')
        out.front() = '_';
    return out.empty() ? "location" : out;
}

namespace {
bool BackupAppSavesLocalUnlocked(uint32_t appId) {
    auto locations = ResolveSaveLocations(appId);
    if (locations.empty()) {
        spdlog::warn("CloudSaveManager: No save directories found for app {}", appId);
        CloudSaveManager::RecordSyncStatus(
            {appId, "backup", "failed", GetCurrentTimestamp(), 0, 0, "No save directories found"});
        return false;
    }

    std::string timestamp = GetCurrentTimestamp();
    CloudSaveManager::RecordSyncStatus(
        {appId, "backup", "in_progress", timestamp, 0, 0, "Backing up to local snapshot repository..."});

    std::string baseBackupDir = CloudSaveManager::GetLocalBackupDirectory(appId);
    std::string snapshotDir = (fs::path(baseBackupDir) / timestamp).generic_string();

    size_t savedFiles = 0;
    size_t totalBytes = 0;

    try {
        for (const auto& loc : locations) {
            if (!loc.exists)
                continue;
            auto files = SavePathResolver::ScanSaveFiles(loc.path);
            for (const auto& f : files) {
                std::string relativePath = fs::relative(f, loc.path).generic_string();
                // <appid>/<timestamp>/<locationKey>/<relativePath> keeps saves
                // from different locations with identical relative paths apart.
                fs::path targetPath = fs::path(snapshotDir) / BackupLocationKey(loc) / relativePath;
                fs::create_directories(targetPath.parent_path());

                std::error_code ec;
                fs::copy_file(f, targetPath, fs::copy_options::overwrite_existing, ec);
                if (!ec) {
                    savedFiles++;
                    totalBytes += fs::file_size(targetPath, ec);
                }
            }
        }

        // Retain only the most recent 5 snapshots to avoid unlimited local disk growth
        std::vector<fs::path> allSnapshots;
        if (fs::exists(baseBackupDir)) {
            for (const auto& entry : fs::directory_iterator(baseBackupDir)) {
                if (entry.is_directory()) {
                    allSnapshots.push_back(entry.path());
                }
            }
        }
        if (allSnapshots.size() > 5) {
            std::sort(allSnapshots.begin(), allSnapshots.end());
            for (size_t i = 0; i < allSnapshots.size() - 5; ++i) {
                std::error_code ec;
                fs::remove_all(allSnapshots[i], ec);
            }
        }
    } catch (const std::exception& e) {
        spdlog::warn("CloudSaveManager: Local snapshot backup failed for app {}: {}", appId, e.what());
    }

    bool ok = savedFiles > 0;
    CloudSaveManager::RecordSyncStatus({appId, "backup", ok ? "success" : "failed", timestamp, savedFiles, totalBytes,
                                        ok ? "Local snapshot saved successfully" : "No files copied"});
    spdlog::info("CloudSaveManager: Local snapshot backup for app {} finished: {} files ({} bytes)", appId, savedFiles,
                 totalBytes);
    return ok;
}
} // namespace

bool CloudSaveManager::BackupAppSavesLocal(uint32_t appId) {
    AppLockGuard lock(appId);
    if (!lock.IsAcquired()) {
        spdlog::warn("CloudSaveManager: Backup already in progress for AppID {}, skipping concurrent attempt", appId);
        return false;
    }

    return BackupAppSavesLocalUnlocked(appId);
}

bool CloudSaveManager::BackupAppSaves(uint32_t appId, const WebDavConfig& webdav) {
    // If webdav is not configured, gracefully downgrade to local snapshot repository
    if (webdav.serverUrl.empty()) {
        spdlog::info("CloudSaveManager: WebDAV not configured, falling back to local snapshot backup for AppID {}",
                     appId);
        return BackupAppSavesLocal(appId);
    }

    AppLockGuard lock(appId);
    if (!lock.IsAcquired()) {
        spdlog::warn("CloudSaveManager: Backup already in progress for AppID {}, skipping concurrent attempt", appId);
        return false;
    }

    // Also save a local snapshot first as offline safeguard (caller already holds AppLockGuard)
    BackupAppSavesLocalUnlocked(appId);

    auto locations = ResolveSaveLocations(appId);
    if (locations.empty()) {
        spdlog::warn("CloudSaveManager: No save directories found for app {}", appId);
        RecordSyncStatus({appId, "backup", "failed", GetCurrentTimestamp(), 0, 0, "No save directories found"});
        return false;
    }

    RecordSyncStatus({appId, "backup", "in_progress", GetCurrentTimestamp(), 0, 0, "Backing up..."});

    // Ensure root remote directory exists
    WebDavClient::MkCol(webdav, webdav.remoteRootPath);
    std::string appRemoteDir = webdav.remoteRootPath + "/" + std::to_string(appId);
    WebDavClient::MkCol(webdav, appRemoteDir);

    std::string timestamp = GetCurrentTimestamp();
    size_t uploadedFiles = 0;
    size_t totalBytes = 0;
    std::set<std::string> attemptedDirs;

    for (const auto& loc : locations) {
        if (!loc.exists)
            continue;

        auto files = SavePathResolver::ScanSaveFiles(loc.path);
        for (const auto& f : files) {
            std::ifstream file(f, std::ios::binary);
            if (!file)
                continue;

            std::vector<uint8_t> buffer((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            std::string relativePath = fs::relative(f, loc.path).generic_string();
            const std::string locationKey = BackupLocationKey(loc);
            std::string remoteTarget = appRemoteDir + "/" + timestamp + "/" + locationKey + "/" + relativePath;

            EnsureRemoteDirs(webdav, appRemoteDir, timestamp + "/" + locationKey + "/" + relativePath, attemptedDirs);

            auto res = WebDavClient::UploadFile(webdav, remoteTarget, buffer);
            if (res.isSuccess()) {
                uploadedFiles++;
                totalBytes += buffer.size();
                spdlog::debug("CloudSaveManager: Uploaded {}", remoteTarget);
            } else {
                spdlog::warn("CloudSaveManager: Upload failed {} ({})", remoteTarget,
                             res.error.empty() ? std::to_string(res.statusCode) : res.error);
            }
        }
    }

    spdlog::info("CloudSaveManager: Backup finished for app {} ({} files uploaded, {} bytes)", appId, uploadedFiles,
                 totalBytes);
    bool ok = uploadedFiles > 0;
    RecordSyncStatus({appId, "backup", ok ? "success" : "failed", timestamp, uploadedFiles, totalBytes,
                      ok ? "Backup completed" : "Upload failed"});
    if (ok) {
        // Remote retention: after a successful upload, recursively delete every
        // timestamp collection outside the newest 5 (DELETE on a WebDAV
        // collection is recursive on both platform implementations). Failures
        // only warn - pruning must never invalidate a successful backup.
        auto backups = ListRemoteBackups(appId, webdav);
        std::vector<std::string> timestamps;
        timestamps.reserve(backups.size());
        for (const auto& b : backups)
            timestamps.push_back(b.timestamp);
        for (const auto& oldTs : PruneTimestamps(timestamps, 5)) {
            auto del = WebDavClient::Delete(webdav, appRemoteDir + "/" + oldTs);
            if (!del.isSuccess()) {
                spdlog::warn("CloudSaveManager: Remote prune of {} failed ({}), keeping it", oldTs,
                             del.error.empty() ? std::to_string(del.statusCode) : del.error);
            }
        }
    }
    return ok;
}

void RestoreDirectoryTree(const std::string& remoteAppDir, const std::string& localDir,
                          const std::function<WebDavResponse(const std::string&)>& propFindFn,
                          const std::function<WebDavResponse(const std::string&)>& downloadFn, size_t& restoredFiles,
                          size_t& totalBytes) {
    // Recursive walk: backups preserve subdirectories (EnsureRemoteDirs on
    // upload), so restore must descend into collections instead of skipping
    // them - Depth:1 PROPFIND alone silently dropped nested saves.
    std::function<void(const std::string&, const std::string&, int)> restoreDir =
        [&](const std::string& remoteDir, const std::string& localParent, int depth) {
            if (depth > 8) {
                spdlog::warn("CloudSaveManager: WebDAV nesting deeper than 8 levels at {}, skipping", remoteDir);
                return;
            }
            auto listing = propFindFn(remoteDir);
            if (!listing.isSuccess()) {
                spdlog::warn("CloudSaveManager: PROPFIND failed for {} (HTTP {})", remoteDir, listing.statusCode);
                return;
            }
            for (const auto& href : ParsePropFindHrefs(listing.body)) {
                const auto destinationPath = CloudSavePath::ResolveRestorePath(localParent, href, remoteDir);
                if (!destinationPath) {
                    spdlog::warn("CloudSaveManager: Skipping unsafe WebDAV restore path {}", href);
                    continue;
                }
                const std::string relative = fs::relative(*destinationPath, fs::path(localParent)).generic_string();
                const std::string encodedRelative = EncodeRemotePath(relative);
                const bool isCollection = !href.empty() && href.back() == '/';
                if (isCollection) {
                    fs::create_directories(*destinationPath);
                    restoreDir(remoteDir + "/" + encodedRelative, destinationPath->generic_string(), depth + 1);
                    continue;
                }
                auto payload = downloadFn(remoteDir + "/" + encodedRelative);
                if (!payload.isSuccess()) {
                    spdlog::warn("CloudSaveManager: Download failed for {}/{}", remoteDir, relative);
                    continue;
                }
                const std::string destination = destinationPath->generic_string();
                std::string parentDir = fs::path(destination).parent_path().string();
                if (!parentDir.empty())
                    fs::create_directories(parentDir);
                std::ofstream out(destination, std::ios::binary | std::ios::trunc);
                if (!out) {
                    spdlog::warn("CloudSaveManager: Cannot write {}", destination);
                    continue;
                }
                out.write(payload.body.data(), static_cast<std::streamsize>(payload.body.size()));
                totalBytes += payload.body.size();
                ++restoredFiles;
            }
        };
    restoreDir(remoteAppDir, localDir, 0);
}

bool CloudSaveManager::RestoreAppSaves(uint32_t appId, const WebDavConfig& webdav, const std::string& targetLocalDir) {
    AppLockGuard lock(appId);
    if (!lock.IsAcquired()) {
        spdlog::warn("CloudSaveManager: Restore already in progress for AppID {}, skipping concurrent attempt", appId);
        return false;
    }

    // Empty WebDAV URL restores from the local snapshot repository instead.
    const bool useLocal = webdav.serverUrl.empty();

    // Routing destinations. With an explicit targetLocalDir every file goes
    // there (legacy semantics); otherwise each backup locationKey is matched
    // against the discovered save locations, and legacy flat backups fall back
    // to a single directory, preferring one that actually exists.
    std::vector<SaveLocation> locations;
    std::string fallbackDir = targetLocalDir;
    if (targetLocalDir.empty()) {
        locations = ResolveSaveLocations(appId);
        for (const auto& loc : locations) {
            if (loc.exists) {
                fallbackDir = loc.path;
                break;
            }
        }
        if (fallbackDir.empty() && !locations.empty())
            fallbackDir = locations.front().path;
    }

    if (fallbackDir.empty()) {
        spdlog::warn("CloudSaveManager: Could not resolve local save destination for app {}", appId);
        RecordSyncStatus({appId, "restore", "failed", GetCurrentTimestamp(), 0, 0, "Could not resolve save path"});
        return false;
    }

    RecordSyncStatus({appId, "restore", "in_progress", GetCurrentTimestamp(), 0, 0, "Restoring..."});
    spdlog::info("CloudSaveManager: Restoring saves for app {} from {} into {}", appId,
                 useLocal ? "local snapshots" : "WebDAV", fallbackDir);
    try {
        fs::create_directories(fallbackDir);

        // Locate the latest backup and list its top-level entries.
        std::string latestTimestamp;
        std::string remoteAppDir;
        fs::path localLatestDir;
        std::vector<std::pair<std::string, bool>> entries; // (child name, isCollection)
        if (useLocal) {
            const fs::path baseBackupDir = fs::path(GetLocalBackupDirectory(appId));
            static const std::regex localTsRegex(R"(\d{8}_\d{6})");
            std::vector<std::string> timestamps;
            if (fs::exists(baseBackupDir)) {
                for (const auto& entry : fs::directory_iterator(baseBackupDir)) {
                    const std::string name = entry.path().filename().generic_string();
                    if (entry.is_directory() && std::regex_match(name, localTsRegex))
                        timestamps.push_back(name);
                }
            }
            if (timestamps.empty()) {
                spdlog::warn("CloudSaveManager: No local snapshots found for app {}", appId);
                RecordSyncStatus({appId, "restore", "failed", GetCurrentTimestamp(), 0, 0, "No local backups found"});
                return false;
            }
            std::sort(timestamps.begin(), timestamps.end(), std::greater<std::string>());
            latestTimestamp = timestamps.front();
            localLatestDir = baseBackupDir / latestTimestamp;
            for (const auto& entry : fs::directory_iterator(localLatestDir))
                entries.emplace_back(entry.path().filename().generic_string(), entry.is_directory());
        } else {
            auto backups = ListRemoteBackups(appId, webdav);
            if (backups.empty()) {
                spdlog::warn("CloudSaveManager: No remote backups found on WebDAV for app {}", appId);
                RecordSyncStatus({appId, "restore", "failed", GetCurrentTimestamp(), 0, 0, "No remote backups found"});
                return false;
            }
            latestTimestamp = backups.front().timestamp;
            remoteAppDir = webdav.remoteRootPath + "/" + std::to_string(appId) + "/" + latestTimestamp;
            auto listing = WebDavClient::PropFind(webdav, remoteAppDir);
            if (listing.isSuccess()) {
                for (const auto& href : ParsePropFindHrefs(listing.body)) {
                    // Reuse the hardened resolver purely to extract a safe,
                    // decoded child name from the untrusted href.
                    const auto child = CloudSavePath::ResolveRestorePath(fallbackDir, href, remoteAppDir);
                    if (!child)
                        continue; // self-href or unsafe path
                    const std::string name = fs::relative(*child, fs::path(fallbackDir)).generic_string();
                    if (name.empty() || name.find('/') != std::string::npos)
                        continue;
                    entries.emplace_back(name, !href.empty() && href.back() == '/');
                }
            } else {
                spdlog::warn("CloudSaveManager: PROPFIND failed for {} (HTTP {})", remoteAppDir, listing.statusCode);
            }
        }

        size_t restoredFiles = 0;
        size_t totalBytes = 0;
        auto propFindFn = [&webdav](const std::string& remoteDir) { return WebDavClient::PropFind(webdav, remoteDir); };
        auto downloadFn = [&webdav](const std::string& remotePath) {
            return WebDavClient::DownloadFile(webdav, remotePath);
        };
        // Restores one whole subtree (or the entire snapshot when childName is
        // empty) into destDir, from either repository.
        auto restoreTree = [&](const std::string& childName, const std::string& destDir) {
            fs::create_directories(destDir);
            if (useLocal) {
                const fs::path src = childName.empty() ? localLatestDir : localLatestDir / childName;
                for (const auto& entry : fs::recursive_directory_iterator(src)) {
                    if (!entry.is_regular_file())
                        continue;
                    const fs::path target = fs::path(destDir) / fs::relative(entry.path(), src);
                    fs::create_directories(target.parent_path());
                    std::error_code ec;
                    fs::copy_file(entry.path(), target, fs::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        ++restoredFiles;
                        totalBytes += fs::file_size(target, ec);
                    } else {
                        spdlog::warn("CloudSaveManager: Local restore copy failed for {}", target.generic_string());
                    }
                }
            } else {
                const std::string remoteDir =
                    childName.empty() ? remoteAppDir : remoteAppDir + "/" + EncodeRemotePath(childName);
                RestoreDirectoryTree(remoteDir, destDir, propFindFn, downloadFn, restoredFiles, totalBytes);
            }
        };

        if (!targetLocalDir.empty()) {
            // Explicit destination keeps legacy semantics: everything, key
            // subdirectories included, lands under the chosen directory.
            restoreTree("", targetLocalDir);
        } else {
            size_t matchedKeys = 0;
            bool hasDirectFiles = false;
            auto findLocationByKey = [&locations](const std::string& name) -> const SaveLocation* {
                for (const auto& loc : locations) {
                    if (BackupLocationKey(loc) == name)
                        return &loc;
                }
                return nullptr;
            };
            for (const auto& [name, isCollection] : entries) {
                if (!isCollection)
                    hasDirectFiles = true;
                else if (findLocationByKey(name))
                    ++matchedKeys;
            }
            if (matchedKeys > 0) {
                // Namespaced backup: route each known key back to its own
                // location; unknown keys are skipped, never guessed.
                for (const auto& [name, isCollection] : entries) {
                    if (!isCollection) {
                        spdlog::warn("CloudSaveManager: Unexpected top-level file {} in namespaced backup, skipping",
                                     name);
                        continue;
                    }
                    const SaveLocation* loc = findLocationByKey(name);
                    if (!loc) {
                        spdlog::warn("CloudSaveManager: No save location matches backup key '{}', skipping", name);
                        continue;
                    }
                    restoreTree(name, loc->path);
                }
            } else if (hasDirectFiles) {
                // Legacy flat backup (files directly under the timestamp dir):
                // restore everything into the fallback directory.
                restoreTree("", fallbackDir);
            } else {
                for (const auto& [name, isCollection] : entries) {
                    if (isCollection)
                        spdlog::warn("CloudSaveManager: No save location matches backup key '{}', skipping", name);
                }
            }
        }

        spdlog::info("CloudSaveManager: Restored {} file(s) from backup {} into {}", restoredFiles, latestTimestamp,
                     fallbackDir);
        bool ok = restoredFiles > 0;
        RecordSyncStatus({appId, "restore", ok ? "success" : "failed", latestTimestamp, restoredFiles, totalBytes,
                          ok ? "Restore completed" : "Restore failed"});
        return ok;
    } catch (const std::exception& e) {
        spdlog::error("CloudSaveManager: Restore exception: {}", e.what());
        RecordSyncStatus({appId, "restore", "failed", GetCurrentTimestamp(), 0, 0, e.what()});
        return false;
    }
}

std::vector<BackupMetadata> CloudSaveManager::ListRemoteBackups(uint32_t appId, const WebDavConfig& webdav) {
    std::vector<BackupMetadata> backups;
    if (webdav.serverUrl.empty())
        return backups;

    std::string remoteAppDir = webdav.remoteRootPath + "/" + std::to_string(appId);
    auto resp = WebDavClient::PropFind(webdav, remoteAppDir);
    if (!resp.isSuccess() || resp.body.empty())
        return backups;

    static const std::regex tsRegex(R"((\d{8}_\d{6}))");
    std::set<std::string> seenTimestamps;
    for (const auto& rawHref : ParsePropFindHrefs(resp.body)) {
        const std::string href = OmniPlatform::Encoding::UrlDecode(rawHref);
        for (auto it = std::sregex_iterator(href.begin(), href.end(), tsRegex); it != std::sregex_iterator(); ++it) {
            std::string ts = (*it)[1].str();
            if (seenTimestamps.insert(ts).second) {
                BackupMetadata meta;
                meta.appId = appId;
                meta.timestamp = ts;
                meta.backupFileName = ts;
                backups.push_back(meta);
            }
        }
    }

    std::sort(backups.begin(), backups.end(),
              [](const BackupMetadata& a, const BackupMetadata& b) { return a.timestamp > b.timestamp; });
    return backups;
}
} // namespace Manager
