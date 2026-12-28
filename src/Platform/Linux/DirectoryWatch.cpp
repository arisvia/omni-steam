#include <atomic>
#include <filesystem>
#include <map>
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
int g_inotifyFd = -1;
} // namespace

bool DirectoryWatch::StartWatch(const std::vector<std::string>& directories, const Callback& onChange) {
    // Same contract as the Windows and macOS backends: reject an empty root
    // list and a null callback up front. A null std::function is only fatal
    // once an event arrives, and the event loop below invokes onChange
    // unconditionally, so accepting it here turned a caller mistake into a
    // std::bad_function_call abort on the watch thread.
    if (directories.empty() || !onChange || g_watching.load())
        return false;
    g_inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_inotifyFd < 0)
        return false;

    // LuaConfig parses subdirectories recursively; watch them too, and pick up
    // directories created later via IN_CREATE|IN_ISDIR in the event loop.
    std::map<int, std::string> watchDescriptors;
    const int kMask = IN_MODIFY | IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MOVED_TO;
    auto addWatch = [&](const std::string& dir) {
        int wd = inotify_add_watch(g_inotifyFd, dir.c_str(), kMask);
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
        close(g_inotifyFd);
        g_inotifyFd = -1;
        return false;
    }

    g_watching.store(true);
    // kMask is a const int initialised with a constant expression, so it is
    // usable inside the lambda without capturing it; capturing it anyway trips
    // clang-diagnostic-unnecessary-lambda-capture, which
    // WarningsAsErrors: 'clang-diagnostic-*' promotes to an error.
    g_watchThread = std::thread([onChange, watchDescriptors]() mutable {
        char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
        struct pollfd pfd = {g_inotifyFd, POLLIN, 0};

        while (g_watching.load()) {
            int pollRet = poll(&pfd, 1, 500);
            if (pollRet > 0 && (pfd.revents & POLLIN)) {
                ssize_t len = read(g_inotifyFd, buffer, sizeof(buffer));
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
                                int wd = inotify_add_watch(g_inotifyFd, fullPath.c_str(), kMask);
                                if (wd >= 0)
                                    watchDescriptors[wd] = fullPath;
                                std::error_code ec;
                                for (const auto& sub : std::filesystem::recursive_directory_iterator(fullPath, ec)) {
                                    if (sub.is_directory(ec)) {
                                        int swd =
                                            inotify_add_watch(g_inotifyFd, sub.path().generic_string().c_str(), kMask);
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
    });
    g_watchThread.detach();

    return true;
}

void DirectoryWatch::StopWatch() {
    if (!g_watching.load())
        return;
    g_watching.store(false);
    if (g_watchThread.joinable())
        g_watchThread.join();
    if (g_inotifyFd >= 0) {
        close(g_inotifyFd);
        g_inotifyFd = -1;
    }
}

} // namespace OmniPlatform
