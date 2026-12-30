#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/inotify.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

namespace OmniPlatform {

namespace {
std::atomic<bool> g_watching{false};
std::thread g_watchThread;

// One watch generation: the detached thread cannot be joined; `cancel` lets it
// exit, `closed` lets StopWatch wait for real fd release - a caller removing
// the directory right after StopWatch would otherwise race a live poll().
struct WatchState {
    std::atomic<bool> cancel{false};
    std::atomic<bool> closed{false};
};
std::shared_ptr<WatchState> g_watchState;

// StopWatch wait budget, same derivation on all three backends: worst case is
// one wait-period (wake, re-check cancel, break) plus the descriptor close.
// Twice the period covers that; 500ms is slack for a scheduler stall or slow close.
constexpr auto kStopWaitBudget = std::chrono::milliseconds(2 * 500 + 500);
} // namespace

bool DirectoryWatch::StartWatch(const std::vector<std::string>& directories, const Callback& onChange) {
    // Same contract as Windows/macOS: reject empty roots and a null callback
    // up front - a null std::function only aborts (std::bad_function_call)
    // once an event arrives on the watch thread.
    if (directories.empty() || !onChange || g_watching.load())
        return false;
    // The fd belongs to the watch thread: StopWatch closing the global used to
    // race a live poll() and let StartWatch reuse the name for a new fd. The
    // thread closes its own descriptor once it observes its cancel flag.
    const int inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotifyFd < 0)
        return false;

    // LuaConfig parses subdirectories recursively; watch them too, and pick up
    // directories created later via IN_CREATE|IN_ISDIR in the event loop.
    std::map<int, std::string> watchDescriptors;
    const int kMask = IN_MODIFY | IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MOVED_TO;
    auto addWatch = [&](const std::string& dir) {
        int wd = inotify_add_watch(inotifyFd, dir.c_str(), kMask);
        if (wd >= 0)
            watchDescriptors[wd] = dir;
    };
    for (const auto& dir : directories) {
        addWatch(dir);
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
            if (entry.is_directory(ec))
                addWatch(entry.path().generic_string());
        }
    }

    if (watchDescriptors.empty()) {
        close(inotifyFd);
        return false;
    }

    auto state = std::make_shared<WatchState>();
    g_watchState = state;
    g_watching.store(true);
    // kMask is a const int initialised with a constant expression: usable in
    // the lambda uncaptured. Capturing it trips
    // clang-diagnostic-unnecessary-lambda-capture, promoted to an error by
    // WarningsAsErrors: 'clang-diagnostic-*'.
    g_watchThread = std::thread([onChange, watchDescriptors, inotifyFd, state]() mutable {
        char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
        struct pollfd pfd = {inotifyFd, POLLIN, 0};

        while (!state->cancel.load()) {
            int pollRet = poll(&pfd, 1, 500);
            // Re-check after the wait: an event queued before StopWatch would
            // otherwise dispatch to a callback whose captures the caller has
            // already torn down.
            if (state->cancel.load()) {
                break;
            }
            if (pollRet > 0 && (pfd.revents & POLLIN)) {
                ssize_t len = read(inotifyFd, buffer, sizeof(buffer));
                if (len < 0)
                    continue;

                const struct inotify_event* event;
                for (char* ptr = buffer; ptr < buffer + len; ptr += sizeof(struct inotify_event) + event->len) {
                    event = reinterpret_cast<const struct inotify_event*>(ptr);
                    if (event->len > 0) {
                        auto it = watchDescriptors.find(event->wd);
                        if (it != watchDescriptors.end()) {
                            std::string fullPath = it->second + "/" + std::string(event->name);
                            bool isDir = (event->mask & IN_ISDIR) != 0;
                            if (isDir && (event->mask & (IN_CREATE | IN_MOVED_TO))) {
                                // New subdirectory: watch it (and its contents) so
                                // nested scripts hot-reload from now on.
                                // inotify reports only the parent mkdir event, not
                                // files created inside a new subdir before its watch
                                // existed (e.g. extracting a folder of .lua files).
                                // Register watches first, then emit a synthetic pass
                                // over the files already on disk so they reload too.
                                std::vector<std::string> newWatchedDirs;
                                int wd = inotify_add_watch(inotifyFd, fullPath.c_str(), kMask);
                                if (wd >= 0) {
                                    watchDescriptors[wd] = fullPath;
                                    newWatchedDirs.push_back(fullPath);
                                }
                                std::error_code ec;
                                for (const auto& sub : std::filesystem::recursive_directory_iterator(fullPath, ec)) {
                                    if (sub.is_directory(ec)) {
                                        int swd =
                                            inotify_add_watch(inotifyFd, sub.path().generic_string().c_str(), kMask);
                                        if (swd >= 0) {
                                            watchDescriptors[swd] = sub.path().generic_string();
                                            newWatchedDirs.push_back(sub.path().generic_string());
                                        }
                                    }
                                }
                                for (const auto& watchedDir : newWatchedDirs) {
                                    std::error_code scanEc;
                                    for (const auto& fileEntry :
                                         std::filesystem::directory_iterator(watchedDir, scanEc)) {
                                        if (fileEntry.is_regular_file(scanEc)) {
                                            onChange(fileEntry.path().generic_string(), false);
                                        }
                                    }
                                }
                            }
                            onChange(fullPath, isDir);
                        }
                    }
                }
            }
        }
        // The thread owns the descriptor and closes it after leaving poll():
        // a re-arm cannot race a close against a live poll() or reuse the fd
        // number for a new fd.
        close(inotifyFd);
        // Publish only after the descriptor is released.
        state->closed.store(true);
    });
    g_watchThread.detach();

    return true;
}

void DirectoryWatch::StopWatch() {
    if (!g_watching.load())
        return;
    g_watching.store(false);
    // Signal this generation only: the detached thread may sit in poll() up to
    // 500ms and must check its own flag, not shared g_watching - a StartWatch
    // in between would set it true again and leave two watchers running.
    std::shared_ptr<WatchState> state = g_watchState;
    if (!state) {
        return;
    }
    state->cancel.store(true);
    // Deadline, not a spin count: sleep_for(1ms) is rounded up to the system
    // timer resolution, so a fixed iteration count is not a fixed duration.
    const auto deadline = std::chrono::steady_clock::now() + kStopWaitBudget;
    while (!state->closed.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (g_watchState == state) {
        g_watchState.reset();
    }
}

} // namespace OmniPlatform
