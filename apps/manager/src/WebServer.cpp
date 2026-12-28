#include "WebServer.h"

#include "ApiRouter.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <spdlog/spdlog.h>
#include <string>
#include <thread>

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

constexpr size_t kMaxRequestSize = 1024 * 1024;
constexpr int kRecvTimeoutSeconds = 15;
constexpr int kMaxConcurrentClients = 16;

std::atomic<bool> g_serverRunning{false};
std::atomic<int> g_activeClients{0};
std::atomic<uint16_t> g_serverPort{0};
std::thread g_acceptThread;
SOCKET g_listenSocket = INVALID_SOCKET;

size_t FindHeaderValue(const std::string& headers, const char* name) {
    const std::string lowered = OmniPlatform::Encoding::ToLower(headers);
    const std::string needle = OmniPlatform::Encoding::ToLower(name) + ":";
    size_t pos = lowered.find(needle);
    return pos == std::string::npos ? std::string::npos : pos + needle.length();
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
    // EOF/timeout before the request was complete: a truncated request must
    // be dropped, never routed (a half-uploaded ticket body used to reach the
    // handler as if it were whole).
    bool tooLarge = false;
    if (!request.empty() && IsRequestComplete(request, tooLarge))
        return RequestReadStatus::Ok;
    return RequestReadStatus::Error;
}

bool SendAll(SOCKET clientSocket, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int chunk = static_cast<int>((data.size() - sent > 0x7FFFFFFF) ? 0x7FFFFFFF : (data.size() - sent));
        // MSG_NOSIGNAL on Linux/BSD: a peer that already went away (client
        // disconnect, receive timeout) makes send() raise SIGPIPE, whose
        // default disposition terminates the whole manager process. macOS has
        // no MSG_NOSIGNAL and is covered by SO_NOSIGPIPE in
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
    // macOS: MSG_NOSIGNAL does not exist, so suppress SIGPIPE per socket. This
    // must be set on the ACCEPTED socket - SO_NOSIGPIPE is not inherited from
    // the listener.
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
        // The peer may still be uploading. Closing with unread data in the
        // receive queue sends RST, which wipes the 413 we just queued before
        // the client can read it (observed on Windows). Graceful half-close
        // then a short bounded drain lets the response arrive reliably.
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
            std::thread(HandleClient, clientSocket).detach();
        }
    });

    return true;
}

void WebServer::Stop() {
    if (!g_serverRunning.load())
        return;

    g_serverRunning.store(false);
    if (g_listenSocket != INVALID_SOCKET) {
        // shutdown() is required on every platform: close() alone does not wake
        // a thread blocked in accept() reliably (POSIX leaves it implementation
        // defined), which would hang the join() below forever.
        shutdown(g_listenSocket, SD_BOTH);
        closesocket(g_listenSocket);
        g_listenSocket = INVALID_SOCKET;
    }

    if (g_acceptThread.joinable()) {
        g_acceptThread.join();
    }

    for (int i = 0; i < 200 && g_activeClients.load() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

#if defined(OMNI_PLATFORM_WINDOWS)
    WSACleanup();
#endif
    spdlog::info("WebServer: Stopped");
}

bool WebServer::IsRunning() {
    return g_serverRunning.load();
}

uint16_t WebServer::GetPort() {
    return g_serverPort.load();
}

} // namespace Manager
