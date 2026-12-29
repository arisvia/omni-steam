#include <algorithm>
#include <atomic>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <string>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>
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
// the kqueue and directory fds are really released instead of returning while
// the thread still holds them. That wait matters: a caller that removes the
// watched directory right after StopWatch otherwise races a live kevent().
struct WatchState {
    std::atomic<bool> cancel{false};
    std::atomic<bool> closed{false};
};
std::shared_ptr<WatchState> g_watchState;

// How long StopWatch waits for a cancelled watcher to publish `closed`.
// Derivation, identical on all three backends: the watcher wakes after at most
// one wait-period, re-checks cancel, breaks, then closes its descriptors - so
// the worst case is one period plus the close. Twice the period covers that
// with margin, and 500ms is slack for a scheduler stall or a slow close.
constexpr auto kStopWaitBudget = std::chrono::milliseconds(2 * 1000 + 500);
} // namespace

bool DirectoryWatch::StartWatch(const std::vector<std::string>& directories, const Callback& onChange) {
    if (directories.empty() || !onChange || g_watching.load())
        return false;

    // Register on the CALLER's thread, like the Linux backend: a directory that
    // does not exist must make StartWatch return false synchronously. Doing the
    // registration inside the watch thread reported success first and only then
    // discovered the empty fd set, which left g_watching set and blocked every
    // later StartWatch - DirectoryWatchTests asserts the synchronous contract.
    int kq = kqueue();
    if (kq < 0)
        return false;

    // kqueue EVFILT_VNODE is per-directory; LuaConfig parses subdirectories
    // recursively, so register every existing descendant and re-scan the
    // whole tree on any event (a new subdirectory's own fd is picked up by
    // the periodic refresh below).
    std::vector<int> fds;
    std::vector<std::string> watchedDirs;
    std::vector<struct kevent> changeEvents;
    auto watchDir = [&](const std::string& dir) {
        int fd = open(dir.c_str(), O_RDONLY);
        if (fd >= 0) {
            fds.push_back(fd);
            watchedDirs.push_back(dir);
            struct kevent ev;
            EV_SET(&ev, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
                   NOTE_WRITE | NOTE_DELETE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_RENAME, 0, nullptr);
            changeEvents.push_back(ev);
        }
    };
    for (const auto& dir : directories) {
        watchDir(dir);
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
            if (entry.is_directory(ec))
                watchDir(entry.path().generic_string());
        }
    }

    if (fds.empty()) {
        close(kq);
        return false;
    }

    kevent(kq, changeEvents.data(), static_cast<int>(changeEvents.size()), nullptr, 0, nullptr);

    auto state = std::make_shared<WatchState>();
    g_watchState = state;
    g_watching.store(true);
    g_watchThread = std::thread(
        [directories, onChange, kq, fds = std::move(fds), watchedDirs = std::move(watchedDirs), state]() mutable {
            int refreshCounter = 0;
            while (!state->cancel.load()) {
                struct timespec timeout{1, 0};
                struct kevent eventList[16];
                int nev = kevent(kq, nullptr, 0, eventList, 16, &timeout);
                // Re-check after the wait: an event already queued when
                // StopWatch ran wakes kevent() and would otherwise be dispatched
                // to a callback whose captures the caller has already torn down.
                if (state->cancel.load()) {
                    break;
                }
                if (nev > 0) {
                    for (int i = 0; i < nev; ++i) {
                        int activeFd = static_cast<int>(eventList[i].ident);
                        for (size_t d = 0; d < fds.size(); ++d) {
                            if (fds[d] == activeFd) {
                                try {
                                    for (const auto& entry :
                                         std::filesystem::recursive_directory_iterator(watchedDirs[d])) {
                                        if (entry.is_regular_file()) {
                                            onChange(entry.path().generic_string(), false);
                                        }
                                    }
                                } catch (...) {
                                }
                                break;
                            }
                        }
                    }
                }
                // Every ~5s: register subdirectories created since the last pass so
                // their future edits raise events too (kqueue has no subtree flag).
                if (++refreshCounter >= 5) {
                    refreshCounter = 0;
                    for (const auto& root : directories) {
                        std::error_code ec;
                        for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
                            if (!entry.is_directory(ec))
                                continue;
                            std::string path = entry.path().generic_string();
                            if (std::find(watchedDirs.begin(), watchedDirs.end(), path) != watchedDirs.end())
                                continue;
                            int fd = open(path.c_str(), O_RDONLY);
                            if (fd < 0)
                                continue;
                            fds.push_back(fd);
                            watchedDirs.push_back(path);
                            struct kevent ev;
                            EV_SET(&ev, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
                                   NOTE_WRITE | NOTE_DELETE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_RENAME, 0, nullptr);
                            kevent(kq, &ev, 1, nullptr, 0, nullptr);
                        }
                    }
                }
            }

            for (int fd : fds) {
                close(fd);
            }
            close(kq);
            // Publish only after every descriptor is released.
            state->closed.store(true);
        });
    g_watchThread.detach();
    return true;
}

void DirectoryWatch::StopWatch() {
    if (!g_watching.load()) {
        return;
    }
    g_watching.store(false);
    // Signal this generation only. The thread is detached and may still be
    // inside kevent() for up to 1s, so it checks its own flag rather than the
    // shared g_watching: a StartWatch between the clear and its next read would
    // otherwise set it true again and leave two watchers running.
    // TestStopSilencesAndRestartWorks re-arms after only 600ms, inside that
    // window. The join() that used to sit here was dead code - a detached
    // thread is never joinable.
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
