// DirectoryWatch contract across all three backends (change notifications
// on Windows, inotify on Linux, kqueue on macOS):
// argument validation, recursive coverage of nested scripts, directories
// created after the watch started, stop/restart lifecycle. No Steam needed.
#include "omni_check.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

namespace fs = std::filesystem;

namespace {

struct EventLog {
    std::mutex mutex;
    std::vector<std::pair<std::string, bool>> events;

    void Add(const std::string& path, bool isDir) {
        std::lock_guard<std::mutex> lock(mutex);
        events.emplace_back(path, isDir);
    }
    bool ContainsSuffix(const std::string& suffix) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& [path, isDir] : events) {
            if (path.size() >= suffix.size() && path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0) {
                return true;
            }
        }
        return false;
    }
    void Clear() {
        std::lock_guard<std::mutex> lock(mutex);
        events.clear();
    }
};

// Poll until the predicate holds or the budget expires; filesystem events
// are asynchronous on every backend, so a fixed sleep would be flaky.
template <typename Pred> bool WaitUntil(Pred pred, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return pred();
}

void TouchFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << content;
}

void TestArgumentValidation() {
    EventLog log;
    auto sink = [&log](const std::string& p, bool d) { log.Add(p, d); };
    OMNI_CHECK(!OmniPlatform::DirectoryWatch::StartWatch({}, sink));
    OMNI_CHECK(!OmniPlatform::DirectoryWatch::StartWatch({"."}, nullptr));
    // A directory that does not exist registers no watch and must not leave
    // the running flag set (which would block every later StartWatch).
    ScopedTempDir tmp("omni_watch_invalid");
    OMNI_CHECK(!OmniPlatform::DirectoryWatch::StartWatch({(tmp.path() / "missing").generic_string()}, sink));
    // Proof the flag is clean: a valid watch right after still starts.
    OMNI_CHECK(OmniPlatform::DirectoryWatch::StartWatch({tmp.path().generic_string()}, sink));
    OmniPlatform::DirectoryWatch::StopWatch();
}

void TestNestedEditTriggersCallback() {
    ScopedTempDir tmp("omni_watch_nested");
    fs::create_directories(tmp.path() / "sub" / "deep");
    EventLog log;
    OMNI_CHECK(OmniPlatform::DirectoryWatch::StartWatch({tmp.path().generic_string()},
                                                        [&log](const std::string& p, bool d) { log.Add(p, d); }));

    // Edit a script nested two levels down: LuaConfig parses recursively, so
    // the watch must surface it (G9 regression: non-recursive watches missed
    // these edits entirely).
    TouchFile(tmp.path() / "sub" / "deep" / "game.lua", "addappid(1)\n");
    OMNI_CHECK(WaitUntil([&] { return log.ContainsSuffix("game.lua"); }, 8000));

    // Top-level edit works too.
    log.Clear();
    TouchFile(tmp.path() / "top.lua", "addappid(2)\n");
    OMNI_CHECK(WaitUntil([&] { return log.ContainsSuffix("top.lua"); }, 8000));
    OmniPlatform::DirectoryWatch::StopWatch();
}

void TestLateCreatedSubdirectory() {
    ScopedTempDir tmp("omni_watch_late");
    EventLog log;
    OMNI_CHECK(OmniPlatform::DirectoryWatch::StartWatch({tmp.path().generic_string()},
                                                        [&log](const std::string& p, bool d) { log.Add(p, d); }));

    // A subdirectory created AFTER the watch started must become watched:
    // Linux registers it on IN_CREATE|IN_ISDIR; Windows and macOS re-scan the
    // whole tree on the parent event (macOS also refreshes fds every ~5s).
    TouchFile(tmp.path() / "late" / "nested.lua", "addappid(3)\n");
    OMNI_CHECK(WaitUntil([&] { return log.ContainsSuffix("nested.lua"); }, 15000));
    OmniPlatform::DirectoryWatch::StopWatch();
}

void TestStopSilencesAndRestartWorks() {
    ScopedTempDir tmp("omni_watch_restart");
    EventLog log;
    OMNI_CHECK(OmniPlatform::DirectoryWatch::StartWatch({tmp.path().generic_string()},
                                                        [&log](const std::string& p, bool d) { log.Add(p, d); }));
    TouchFile(tmp.path() / "first.lua", "addappid(4)\n");
    OMNI_CHECK(WaitUntil([&] { return log.ContainsSuffix("first.lua"); }, 8000));

    OmniPlatform::DirectoryWatch::StopWatch();
    OmniPlatform::DirectoryWatch::StopWatch(); // idempotent
    log.Clear();
    TouchFile(tmp.path() / "silent.lua", "addappid(5)\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    OMNI_CHECK(!log.ContainsSuffix("silent.lua")); // stopped watch stays quiet

    // Re-arm on the same directory: the running flag must have been released.
    OMNI_CHECK(OmniPlatform::DirectoryWatch::StartWatch({tmp.path().generic_string()},
                                                        [&log](const std::string& p, bool d) { log.Add(p, d); }));
    TouchFile(tmp.path() / "second.lua", "addappid(6)\n");
    OMNI_CHECK(WaitUntil([&] { return log.ContainsSuffix("second.lua"); }, 8000));
    OmniPlatform::DirectoryWatch::StopWatch();
}

void TestMultipleRoots() {
    ScopedTempDir rootA("omni_watch_multi_a");
    ScopedTempDir rootB("omni_watch_multi_b");
    EventLog log;
    OMNI_CHECK(OmniPlatform::DirectoryWatch::StartWatch({rootA.path().generic_string(), rootB.path().generic_string()},
                                                        [&log](const std::string& p, bool d) { log.Add(p, d); }));

    TouchFile(rootA.path() / "a.lua", "addappid(7)\n");
    OMNI_CHECK(WaitUntil([&] { return log.ContainsSuffix("a.lua"); }, 8000));
    TouchFile(rootB.path() / "b.lua", "addappid(8)\n");
    OMNI_CHECK(WaitUntil([&] { return log.ContainsSuffix("b.lua"); }, 8000));
    OmniPlatform::DirectoryWatch::StopWatch();
}

} // namespace

int main() {
    try {
        TestArgumentValidation();
        TestNestedEditTriggersCallback();
        TestLateCreatedSubdirectory();
        TestStopSilencesAndRestartWorks();
        TestMultipleRoots();
    } catch (const std::exception& e) {
        // A throwing helper is a test failure, never a silent terminate.
        std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", e.what());
        return 1;
    }
    return 0;
}