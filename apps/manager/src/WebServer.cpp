#include "WebServer.h"

#include "ApiRouter.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <spdlog/spdlog.h>
#include <string>
#include <thread>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

#if defined(OMNI_PLATFORM_WINDOWS)
#include <winsock2.h>

#include <ws2tcpip.h>
typedef int socklen_t;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#define closesocket close
#define SD_BOTH SHUT_RDWR
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#endif

namespace Manager {

namespace {

constexpr size_t kMaxRequestSize = size_t{1024} * 1024;
constexpr int kRecvTimeoutSeconds = 15;
constexpr int kMaxConcurrentClients = 32;    // fast local requests always have room
constexpr int kMaxConcurrentSlowClients = 6; // isolate slow external HTTP routes

std::atomic<bool> g_serverRunning{false};
std::atomic<int> g_activeClients{0};
std::atomic<int> g_activeSlowClients{0};
std::atomic<uint16_t> g_serverPort{0};
std::thread g_acceptThread;
SOCKET g_listenSocket = INVALID_SOCKET;

// Joinable worker threads + completion CV so Stop() deterministically joins
// every handler that finishes within the grace period before WSACleanup/static
// destruction. Leaked struct avoids static-destruction order issues at exit.
std::mutex g_workersMutex;
std::condition_variable g_workersCv;
struct WorkerList {
    std::vector<std::thread> threads;
};
WorkerList& GetWorkers() {
    static WorkerList* list = new WorkerList();
    return *list;
}

// External-facing routes that can block on upstream HTTP for tens of seconds.
// Capped separately so 6 hung upstream calls can NEVER freeze /api/status, the
// dashboard HTML, script toggles, or key lookups.
bool IsSlowExternalRoute(const std::string& requestLine) {
    static const char* kSlowPrefixes[] = {
        "GET /api/search",        "GET /api/appdetails",         "GET /api/doctor",
        "POST /api/unlock",       "POST /api/lua-source/search", "POST /api/lua-source/share-link",
        "POST /api/cloud/backup", "POST /api/cloud/restore",     "POST /api/cloud/test",
        "POST /api/core/install", "POST /api/core/uninstall",    "POST /api/denuvo/upload",
    };
    for (const char* p : kSlowPrefixes) {
        const std::string prefix(p);
        if (requestLine.size() >= prefix.size() && requestLine.compare(0, prefix.size(), prefix) == 0)
            return true;
    }
    return false;
}

size_t FindHeaderValue(const std::string& headers, const char* name) {
    // Match header name only at the start of a line (prevents matching
    // "x-content-length:" when searching for "content-length:").
    const std::string needle = OmniPlatform::Encoding::ToLower(name) + ":";
    size_t lineStart = 0;
    while (lineStart < headers.size()) {
        size_t lineEnd = headers.find("\n", lineStart);
        if (lineEnd == std::string::npos)
            lineEnd = headers.size();
        size_t begin = lineStart;
        while (begin < lineEnd && (headers[begin] == '\r' || headers[begin] == ' ' || headers[begin] == '\t'))
            ++begin;
        if (lineEnd - begin >= needle.size()) {
            std::string prefix = OmniPlatform::Encoding::ToLower(headers.substr(begin, needle.size()));
            if (prefix == needle)
                return begin + needle.size();
        }
        lineStart = lineEnd + 1;
    }
    return std::string::npos;
}

enum class RequestReadStatus { Ok, TooLarge, Error };

bool IsRequestComplete(const std::string& request, bool& outTooLarge) {
    outTooLarge = false;
    if (request.size() > kMaxRequestSize) {
        outTooLarge = true;
        return false;
    }

    size_t headerEnd = request.find("\r\n\r\n");
    if (headerEnd == std::string::npos)
        return false;

    size_t valuePos = FindHeaderValue(request.substr(0, headerEnd), "Content-Length");
    if (valuePos == std::string::npos)
        return true;

    while (valuePos < headerEnd && (request[valuePos] == ' ' || request[valuePos] == '\t'))
        ++valuePos;
    size_t digits = 0;
    unsigned long long contentLength = 0;
    while (valuePos + digits < headerEnd && request[valuePos + digits] >= '0' && request[valuePos + digits] <= '9') {
        contentLength = contentLength * 10 + static_cast<unsigned long long>(request[valuePos + digits] - '0');
        ++digits;
        if (contentLength > kMaxRequestSize) {
            outTooLarge = true;
            return false;
        }
    }
    size_t bodyStart = headerEnd + 4;
    if (contentLength > kMaxRequestSize - bodyStart) {
        outTooLarge = true;
        return false;
    }
    return request.size() >= bodyStart + contentLength;
}

RequestReadStatus ReadFullRequest(SOCKET clientSocket, std::string& request) {
    char buffer[16384];
    while (request.size() <= kMaxRequestSize) {
        int bytesRead = recv(clientSocket, buffer, sizeof(buffer), 0);
        if (bytesRead <= 0)
            break;
        request.append(buffer, static_cast<size_t>(bytesRead));
        bool tooLarge = false;
        if (IsRequestComplete(request, tooLarge))
            return RequestReadStatus::Ok;
        if (tooLarge)
            return RequestReadStatus::TooLarge;
    }
    if (request.size() > kMaxRequestSize)
        return RequestReadStatus::TooLarge;
    // EOF/timeout before completion: drop truncated requests, never route them
    // (a half-uploaded ticket body once reached the handler as if whole).
    bool tooLarge = false;
    if (!request.empty() && IsRequestComplete(request, tooLarge))
        return RequestReadStatus::Ok;
    return RequestReadStatus::Error;
}

bool SendAll(SOCKET clientSocket, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int chunk = static_cast<int>((data.size() - sent > 0x7FFFFFFF) ? 0x7FFFFFFF : (data.size() - sent));
        // MSG_NOSIGNAL on Linux/BSD: send() to a gone peer (disconnect, receive
        // timeout) raises SIGPIPE, whose default disposition kills the manager.
        // macOS lacks MSG_NOSIGNAL - covered by SO_NOSIGPIPE in
        // ApplySocketOptions below.
#if defined(MSG_NOSIGNAL)
        int n = send(clientSocket, data.data() + sent, chunk, MSG_NOSIGNAL);
#else
        int n = send(clientSocket, data.data() + sent, chunk, 0);
#endif
        if (n <= 0)
            return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

void ApplySocketOptions(SOCKET socket) {
#if defined(OMNI_PLATFORM_WINDOWS)
    DWORD timeoutMs = kRecvTimeoutSeconds * 1000;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
#else
    timeval tv{};
    tv.tv_sec = kRecvTimeoutSeconds;
    tv.tv_usec = 0;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#endif
#if defined(SO_NOSIGPIPE)
    // macOS has no MSG_NOSIGNAL: suppress SIGPIPE per socket. Must be set on
    // the ACCEPTED socket - SO_NOSIGPIPE is not inherited from the listener.
    const int one = 1;
    setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
}

void HandleClient(SOCKET clientSocket) {
    ApplySocketOptions(clientSocket);

    std::string request;
    RequestReadStatus readStatus = ReadFullRequest(clientSocket, request);
    if (readStatus == RequestReadStatus::TooLarge) {
        SendAll(clientSocket, ApiRouter::MakeHttpResponse(413, "application/json",
                                                          "{\"success\":false,\"message\":\"Payload Too Large\"}"));
        // The peer may still be uploading: closing with unread data in the
        // receive queue sends RST, wiping the queued 413 before the client can
        // read it (observed on Windows). Half-close, then a short bounded drain.
#if defined(_WIN32)
        shutdown(clientSocket, SD_SEND);
#else
        shutdown(clientSocket, SHUT_WR);
#endif
        char drain[8192];
        for (int i = 0; i < 64; ++i) { // <= ~512 KiB, bounded by the 15s recv timeout
            int n = recv(clientSocket, drain, sizeof(drain), 0);
            if (n <= 0)
                break;
        }
    } else if (readStatus == RequestReadStatus::Ok) {
        struct SlowSlotGuard {
            bool active = false;
            ~SlowSlotGuard() {
                if (active)
                    g_activeSlowClients.fetch_sub(1);
            }
        } slowGuard;
        if (IsSlowExternalRoute(request)) {
            if (g_activeSlowClients.fetch_add(1) >= kMaxConcurrentSlowClients) {
                g_activeSlowClients.fetch_sub(1);
                --g_activeClients;
                SendAll(clientSocket, ApiRouter::MakeHttpResponse(503, "application/json",
                                                                  "{\"success\":false,\"message\":\"Too many slow "
                                                                  "external requests in progress, retry shortly\"}"));
                closesocket(clientSocket);
                g_workersCv.notify_all(); // notify without holding g_workersMutex
                return;
            }
            slowGuard.active = true; // decremented on EVERY return path via RAII
        }
        std::string response;
        try {
            response = ApiRouter::HandleRequest(request);
        } catch (const std::exception& e) {
            spdlog::error("WebServer: Request handler exception: {}", e.what());
            response = ApiRouter::MakeHttpResponse(500, "application/json", "{\"success\":false}");
        } catch (...) {
            spdlog::error("WebServer: Unknown request handler exception");
            response = ApiRouter::MakeHttpResponse(500, "application/json", "{\"success\":false}");
        }
        SendAll(clientSocket, response);
    }
    closesocket(clientSocket);
    --g_activeClients;
    g_workersCv.notify_all(); // notify without holding g_workersMutex
}

} // namespace

bool WebServer::Start(const std::string& host, uint16_t port) {
    if (g_serverRunning.load())
        return true;

#if defined(OMNI_PLATFORM_WINDOWS)
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        spdlog::error("WebServer: WSAStartup failed");
        return false;
    }
#endif

    g_listenSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listenSocket == INVALID_SOCKET) {
#if defined(OMNI_PLATFORM_WINDOWS)
        WSACleanup();
#endif
        return false;
    }

    int opt = 1;
    setsockopt(g_listenSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in serverAddr{};
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &serverAddr.sin_addr) != 1) {
        spdlog::error("WebServer: Invalid IPv4 bind address: {}", host);
        closesocket(g_listenSocket);
        g_listenSocket = INVALID_SOCKET;
#if defined(OMNI_PLATFORM_WINDOWS)
        WSACleanup();
#endif
        return false;
    }

    if (bind(g_listenSocket, reinterpret_cast<sockaddr*>(&serverAddr), sizeof(serverAddr)) == SOCKET_ERROR) {
        closesocket(g_listenSocket);
        g_listenSocket = INVALID_SOCKET;
#if defined(OMNI_PLATFORM_WINDOWS)
        WSACleanup();
#endif
        return false;
    }

    if (listen(g_listenSocket, 16) == SOCKET_ERROR) {
        closesocket(g_listenSocket);
        g_listenSocket = INVALID_SOCKET;
#if defined(OMNI_PLATFORM_WINDOWS)
        WSACleanup();
#endif
        return false;
    }

    g_serverRunning.store(true);
    g_serverPort.store(port);
    spdlog::info("WebServer: Listening on http://{}:{}", host, port);

    g_acceptThread = std::thread([]() {
        while (g_serverRunning.load()) {
            sockaddr_in clientAddr{};
            socklen_t clientLen = sizeof(clientAddr);
            SOCKET clientSocket = accept(g_listenSocket, reinterpret_cast<sockaddr*>(&clientAddr), &clientLen);
            if (clientSocket == INVALID_SOCKET) {
                if (!g_serverRunning.load())
                    break;
                continue;
            }

            if (g_activeClients.load() >= kMaxConcurrentClients) {
                closesocket(clientSocket);
                continue;
            }

            ++g_activeClients;
            std::thread worker(HandleClient, clientSocket);
            {
                std::lock_guard<std::mutex> lock(g_workersMutex);
                GetWorkers().threads.push_back(std::move(worker));
            }
        }
    });

    return true;
}

void WebServer::Stop() {
    if (!g_serverRunning.load())
        return;

    g_serverRunning.store(false);
    if (g_listenSocket != INVALID_SOCKET) {
        shutdown(g_listenSocket, SD_BOTH);
        closesocket(g_listenSocket);
        g_listenSocket = INVALID_SOCKET;
    }

    if (g_acceptThread.joinable()) {
        g_acceptThread.join();
    }

    // Wait (up to 8s) for active handlers to finish external I/O.
    {
        std::unique_lock<std::mutex> lock(g_workersMutex);
        g_workersCv.wait_for(lock, std::chrono::seconds(8), []() { return g_activeClients.load() == 0; });
    }
    // Move threads out under lock, release the lock, then join so a worker
    // finishing concurrently can never deadlock against us.
    std::vector<std::thread> toJoin;
    {
        std::lock_guard<std::mutex> lock(g_workersMutex);
        toJoin.swap(GetWorkers().threads);
    }
    for (auto& t : toJoin) {
        if (t.joinable())
            t.join();
    }

#if defined(OMNI_PLATFORM_WINDOWS)
    WSACleanup();
#endif
    spdlog::info("WebServer: Stopped (all worker threads joined)");
}

bool WebServer::IsRunning() {
    return g_serverRunning.load();
}

uint16_t WebServer::GetPort() {
    return g_serverPort.load();
}

} // namespace Manager
