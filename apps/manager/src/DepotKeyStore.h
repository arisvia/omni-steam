#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
namespace Manager {

class DepotKeyStore {
public:
    static void Initialize(const std::string& binFilePath = "depotkeys.bin");
    // Wait for Initialize's background refresh before process exit: it rewrites
    // the global record vector, and running into static destruction segfaults
    // on large databases. Must not be called while holding the store lock.
    static void Shutdown();

    // Joins the refresh at scope exit: one guard covers every return path
    // instead of a Shutdown() call before each.
    class ScopedShutdown {
    public:
        ScopedShutdown();
        ~ScopedShutdown();
        ScopedShutdown(const ScopedShutdown&) = delete;
        ScopedShutdown& operator=(const ScopedShutdown&) = delete;
    };
    static std::string GetKeyForDepot(uint32_t depotId);
    static bool HasKey(uint32_t depotId);
    static size_t Count();
    static size_t GetTotalKeyCount() { return Count(); }
    static std::unordered_map<uint32_t, std::string> FindDepotKeysForApp(uint32_t appId,
                                                                         const std::vector<uint32_t>& dlcAppIds = {});
    static std::unordered_map<uint32_t, std::string> FindKeysForDepotIds(const std::vector<uint32_t>& depotIds);
    static std::unordered_map<uint32_t, std::string>
    FindKeysForUnlock(uint32_t appId, const std::vector<uint32_t>& dlcAppIds = {},
                      const std::vector<uint32_t>& officialDepotIds = {});

    struct ParsedKeyEntry {
        uint32_t depotId = 0;
        std::string keyHex; // normalized lowercase 64-hex when valid
        bool valid = false;
        std::string label; // raw snippet for UI display
    };
    struct KeyPreviewItem {
        uint32_t depotId = 0;
        std::string keyHex;
        std::string existingKeyHex;
        std::string status; // "new" | "same" | "conflict" | "invalid"
    };
    // Parses pasted text: "depotId: hex", "depotId hex", "addappid(...)" Lua lines, or VDF blocks.
    static std::vector<ParsedKeyEntry> ParseKeyEntries(const std::string& text);
    static std::vector<KeyPreviewItem> PreviewKeyEntries(const std::vector<ParsedKeyEntry>& entries);
    // Persists accepted entries into the local overlay (depotkeys_local.bin) and
    // updates the in-memory store immediately. Existing different keys are only
    // replaced when overwrite == true.
    static bool MergeLocalKeys(const std::vector<ParsedKeyEntry>& entries, bool overwrite, size_t* addedOut,
                               size_t* updatedOut, std::string* errorOut = nullptr);
};
} // namespace Manager
