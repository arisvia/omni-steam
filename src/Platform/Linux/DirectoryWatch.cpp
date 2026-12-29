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

// One watch generation. The thread is detached, so it cannot be joined; the
// cancel flag lets it exit on its own and `closed` lets StopWatch wait until
// the inotify descriptor is really released instead of returning while the
// thread still holds it. That wait matters: a caller that removes the watched
// directory right after StopWatch otherwise races a live poll() on it.
struct WatchState {
    std::atomic<bool> cancel{false};
    std::atomic<bool> closed{false};
};
std::shared_ptr<WatchState> g_watchState;

// How long StopWatch waits for a cancelled watcher to publish `closed`.
// Derivation, identical on all three backends: the watcher wakes after at most
// one wait-period, re-checks cancel, breaks, then closes its descriptor - so
// the worst case is one period plus the close. Twice the period covers that
// with margin, and 500ms is slack for a scheduler stall or a slow close.
constexpr auto kStopWaitBudget = std::chrono::milliseconds(2 * 500 + 500);
} // namespace

bool DirectoryWatch::StartWatch(const std::vector<std::string>& directories, const Callback& onChange) {
    // Same contract as the Windows and macOS backends: reject an empty root
    // list and a null callback up front. A null std::function is only fatal
    // once an event arrives, and the event loop below invokes onChange
    // unconditionally, so accepting it here turned a caller mistake into a
    // std::bad_function_call abort on the watch thread.
    if (directories.empty() || !onChange || g_watching.load())
        return false;
    // The fd belongs to the watch thread, not to this call: StopWatch used to
    // close the global while the detached thread could still be inside poll()
    // on it, and a following StartWatch reused the same global name for a new
    // fd. The thread closes its own descriptor once it observes its cancel flag.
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
    // kMask is a const int initialised with a constant expression, so it is
    // usable inside the lambda without capturing it; capturing it anyway trips
    // clang-diagnostic-unnecessary-lambda-capture, which
    // WarningsAsErrors: 'clang-diagnostic-*' promotes to an error.
    g_watchThread = std::thread([onChange, watchDescriptors, inotifyFd, state]() mutable {
        char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
        struct pollfd pfd = {inotifyFd, POLLIN, 0};

        while (!state->cancel.load()) {
            int pollRet = poll(&pfd, 1, 500);
            // Re-check after the wait: an event already queued when StopWatch
            // ran wakes poll() and would otherwise be dispatched to a callback
            // whose captures the caller has already torn down. StopWatch waits
            // for `closed`, but that only guarantees the thread is gone - not
            // that it stays silent up to the moment it notices.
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
                                // A new subdirectory: watch it (and anything already
                                // inside) so nested scripts hot-reload from now on.
                                int wd = inotify_add_watch(inotifyFd, fullPath.c_str(), kMask);
                                if (wd >= 0)
                                    watchDescriptors[wd] = fullPath;
                                std::error_code ec;
                                for (const auto& sub : std::filesystem::recursive_directory_iterator(fullPath, ec)) {
                                    if (sub.is_directory(ec)) {
                                        int swd =
                                            inotify_add_watch(inotifyFd, sub.path().generic_string().c_str(), kMask);
                                        if (swd >= 0)
                                            watchDescriptors[swd] = sub.path().generic_string();
                                    }
                                }
                            }
                            onChange(fullPath, isDir);
                        }
                    }
                }
            }
        }
        // The thread owns the descriptor and closes it here, after it has left
        // poll(). StopWatch no longer touches it, so a re-arm cannot race a
        // close against a live poll() or reuse the number for a new fd.
        close(inotifyFd);
        // Publish only after the descriptor is released, so a waiter that
        // proceeds on this flag knows nothing is still polling it.
        state->closed.store(true);
    });
    g_watchThread.detach();

    return true;
}

void DirectoryWatch::StopWatch() {
    if (!g_watching.load())
        return;
    g_watching.store(false);
    // Signal this generation only. The thread is detached and may still be
    // inside poll() for up to 500ms, so it checks its own flag rather than the
    // shared g_watching: a StartWatch between the clear and its next read would
    // otherwise set it true again and leave two watchers running.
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
