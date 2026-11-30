#include "omni_check.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "OmniPlatform/OmniPaths.h"
#include "OmniPlatform/OmniPlatform.h"

#include "Utils/Metadata/StatsClient.h"

#ifdef OMNISTEAM_STATS_CACHE_ISOLATED_TEST
namespace LuaConfig {
std::string GetStatSteamId(uint32_t) {
    return {};
}
} // namespace LuaConfig
namespace Config {
bool IsStatsApiEnabled() {
    return false;
}
} // namespace Config

namespace OmniPlatform {
void Thread::StartDetached(std::function<void()> fn) {
    std::thread(std::move(fn)).detach();
}
Http::Response Http::Get(const std::string&, int, const char*) {
    return {};
}
} // namespace OmniPlatform
#endif

int main() {
    const std::filesystem::path cacheDir = std::filesystem::temp_directory_path() / "test_omnisteam_stats_cache";
    std::filesystem::remove_all(cacheDir);
    std::filesystem::create_directories(cacheDir);
#ifdef _WIN32
    _putenv_s("OMNISTEAM_CACHE_DIR", cacheDir.string().c_str());
#else
    setenv("OMNISTEAM_CACHE_DIR", cacheDir.string().c_str(), 1);
#endif

    constexpr uint32_t kWriters = 8;
    constexpr uint32_t kEntriesPerWriter = 16;
    std::atomic<bool> start{false};
    std::vector<std::thread> writers;
    for (uint32_t thread = 0; thread < kWriters; ++thread) {
        writers.emplace_back([thread, &start] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            for (uint32_t entry = 0; entry < kEntriesPerWriter; ++entry) {
                const uint32_t appId = thread * kEntriesPerWriter + entry + 1;
                StatsClient::StoreSteamId(appId, 76561198000000000ull + appId);
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (auto& writer : writers)
        writer.join();

    for (uint32_t appId = 1; appId <= kWriters * kEntriesPerWriter; ++appId)
        OMNI_CHECK(StatsClient::GetCachedSteamId(appId) == 76561198000000000ull + appId);

    std::ifstream input(OmniPlatform::Paths::GetCacheDirectory() + "/stats_steamids.bin", std::ios::binary);
    OMNI_CHECK(input.good());
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const size_t expectedSize = 12 + kWriters * kEntriesPerWriter * 12;
    OMNI_CHECK(bytes.size() == expectedSize);
    input.close();

    std::filesystem::remove_all(cacheDir);
    return 0;
}
