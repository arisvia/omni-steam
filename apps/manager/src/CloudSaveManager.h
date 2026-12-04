#pragma once
#include "SavePathResolver.h"
#include "WebDavClient.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>
namespace Manager {

struct BackupMetadata {
    uint32_t appId = 0;
    std::string timestamp;
    std::string backupFileName;
    size_t fileCount = 0;
    size_t totalBytes = 0;
};
struct CloudSyncStatus {
    uint32_t appId = 0;
    std::string action; // "backup" or "restore"
    std::string status; // "success", "failed", "in_progress"
    std::string timestamp;
    size_t fileCount = 0;
    size_t totalBytes = 0;
    std::string message;
};

// Pure retention helper: given backup timestamp directory names (any order,
// possibly duplicated), returns the ones outside the newest `keep` entries,
// i.e. the list that should be deleted. Newest-first lexicographic order on
// the fixed-width YYYYMMDD_HHMMSS format matches chronological order.
std::vector<std::string> PruneTimestamps(const std::vector<std::string>& timestamps, size_t keep);

class CloudSaveManager {
public:
    // Core backup & restore routines (supporting both WebDAV cloud sync and local snapshot fallback)
    static bool BackupAppSaves(uint32_t appId, const WebDavConfig& webdav);
    static bool BackupAppSavesLocal(uint32_t appId);
    static bool RestoreAppSaves(uint32_t appId, const WebDavConfig& webdav, const std::string& targetLocalDir = "");
    static std::vector<BackupMetadata> ListRemoteBackups(uint32_t appId, const WebDavConfig& webdav);
    static std::string GetLocalBackupDirectory(uint32_t appId);

    // Test-only seam: overrides save-location discovery used by
    // BackupAppSaves/BackupAppSavesLocal/RestoreAppSaves. Pass an empty
    // function to restore the default SavePathResolver::LocateSaveDirectories.
    static void SetLocationProviderForTests(std::function<std::vector<SaveLocation>(uint32_t)> provider);

    static void RecordSyncStatus(const CloudSyncStatus& status);
    static std::optional<CloudSyncStatus> GetSyncStatus(uint32_t appId);
    static std::vector<CloudSyncStatus> GetAllSyncStatuses();
};
} // namespace Manager
