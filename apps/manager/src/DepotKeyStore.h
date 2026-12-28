#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
namespace Manager {

class DepotKeyStore {
public:
    static void Initialize(const std::string& binFilePath = "depotkeys.bin");
    // Waits for the background refresh started by Initialize to finish. Call
    // before the process exits: the refresh rewrites the global record vector,
    // and letting it run into static destruction segfaults once the database is
    // large. Must not be called while holding the store lock internally.
    static void Shutdown();

    // Joins the refresh when it goes out of scope, so a command with several
    // return paths only has to declare one guard instead of calling Shutdown()
    // before each of them.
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
};
} // namespace Manager
