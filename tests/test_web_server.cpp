// WebServer transport contract tests (ctest: WebServerTests).
//
// Real loopback sockets against WebServer::Start/Stop with a stubbed
// ApiRouter (both static members stubbed below, matching ApiRouter.h), so
// this executable links only WebServer.cpp + OmniPlatform.
//
// Covered: request framing via IsRequestComplete (indirectly, through socket
// behaviour), 413 size gates, the kMaxConcurrentClients=16 cap, concurrent
// full requests, Start idempotency and Stop/port-release semantics.
//
// Port: 18100 + pid % 1000 (never 8080 / 18080 / 18099).

#include "ApiRouter.h"
#include "WebServer.h"
#include "omni_check.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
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

// ---------------------------------------------------------------------------
// ApiRouter stubs (static members; definitions must match ApiRouter.h).
// ---------------------------------------------------------------------------
namespace {
std::mutex g_lastRequestMutex;
std::string g_lastRequest; // what the router actually received (for framing assertions)
} // namespace

namespace Manager {

std::string ApiRouter::MakeHttpResponse(int statusCode, const std::string& contentType, const std::string& body) {
    // Same framing as the real serializer (status text subset used by WebServer).
    const char* statusText = statusCode == 200   ? "200 OK"
                             : statusCode == 413 ? "413 Payload Too Large"
                             : statusCode == 500 ? "500 Internal Server Error"
                                                 : "400 Bad Request";
    std::string resp = std::string("HTTP/1.1 ") + statusText + "\r\n";
    resp += "Content-Type: " + contentType + "; charset=utf-8\r\n";
    resp += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    resp += "Cache-Control: no-store\r\n";
    resp += "Connection: close\r\n\r\n";
    resp += body;
    return resp;
}

std::string ApiRouter::HandleRequest(const std::string& request) {
    {
        std::lock_guard<std::mutex> lock(g_lastRequestMutex);
        g_lastRequest = request;
    }
    return MakeHttpResponse(200, "application/json", "{\"ok\":true}");
}

} // namespace Manager

namespace {

uint16_t TestPort() {
    static const uint16_t port = static_cast<uint16_t>(18100 + (omni_test_detail::CurrentProcessId() % 1000));
    return port;
}

SOCKET ConnectToServer() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    OMNI_CHECK(s != INVALID_SOCKET);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(TestPort());
    OMNI_CHECK(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
    OMNI_CHECK(connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != SOCKET_ERROR);
    // Short client-side receive timeout so "no response" cases fail fast.
#if defined(_WIN32)
    DWORD timeoutMs = 2000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
#else
    timeval tv{};
    tv.tv_sec = 2;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#endif
#if defined(SO_NOSIGPIPE)
    // macOS has no MSG_NOSIGNAL, so the signal is suppressed per socket. The
    // server closes after a 413 while these tests may still be writing, which
    // would otherwise terminate the test process.
    const int one = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
    return s;
}

bool SendAll(SOCKET s, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        // These tests deliberately write to a peer that may already be gone
        // (TestOversizedWireBody keeps pushing until the 413 arrives; the
        // server stops reading and then closes). Without MSG_NOSIGNAL that
        // raises SIGPIPE and kills the test process on macOS and Linux, whose
        // default disposition terminates. The server suppresses the same
        // signal for its own writes; the client side has to do it here.
#if defined(MSG_NOSIGNAL)
        int n = send(s, data.data() + sent, static_cast<int>(data.size() - sent), MSG_NOSIGNAL);
#else
        int n = send(s, data.data() + sent, static_cast<int>(data.size() - sent), 0);
#endif
        if (n <= 0)
            return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

// Reads until peer close / error / timeout. Returns whatever arrived.
// A WSAECONNRESET after data was received is treated as end-of-response:
// the server closes immediately after sending 413 while the client may
// still be writing, and the resulting TCP RST can surface on recv even
// though the full response was already delivered.
std::string ReadUntilClose(SOCKET s) {
    std::string data;
    char buf[8192];
    for (;;) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n == 0)
            break; // orderly close
        if (n < 0) {
#if defined(_WIN32)
            if (WSAGetLastError() == WSAECONNRESET && !data.empty())
                break;
#else
            if (errno == ECONNRESET && !data.empty())
                break;
#endif
            break;
        }
        data.append(buf, static_cast<size_t>(n));
    }
    return data;
}

int StatusCode(const std::string& response) {
    OMNI_CHECK(response.rfind("HTTP/1.1 ", 0) == 0);
    OMNI_CHECK(response.size() > 12);
    return std::stoi(response.substr(9, 3));
}

std::string ResponseBody(const std::string& response) {
    const size_t sep = response.find("\r\n\r\n");
    OMNI_CHECK(sep != std::string::npos);
    return response.substr(sep + 4);
}

void CheckFullOkResponse(const std::string& response) {
    OMNI_CHECK(StatusCode(response) == 200);
    const std::string body = ResponseBody(response);
    OMNI_CHECK(body == "{\"ok\":true}");
    OMNI_CHECK(response.find("Content-Length: " + std::to_string(body.size()) + "\r\n") != std::string::npos);
    OMNI_CHECK(response.find("Connection: close\r\n") != std::string::npos);
}

std::string GetRequest() {
    return "GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(TestPort()) + "\r\n\r\n";
}

std::string LastRouterRequest() {
    std::lock_guard<std::mutex> lock(g_lastRequestMutex);
    return g_lastRequest;
}

// One complete request/response round trip on a fresh connection.
void RoundTripOk() {
    SOCKET s = ConnectToServer();
    OMNI_CHECK(SendAll(s, GetRequest()));
    CheckFullOkResponse(ReadUntilClose(s));
    closesocket(s);
}

void TestStartStopLifecycle() {
    OMNI_CHECK(!Manager::WebServer::IsRunning());
    OMNI_CHECK(Manager::WebServer::GetPort() == 0); // stopped: no bound port
    OMNI_CHECK(Manager::WebServer::Start("127.0.0.1", TestPort()));
    OMNI_CHECK(Manager::WebServer::IsRunning());
    OMNI_CHECK(Manager::WebServer::GetPort() == TestPort());
    // Start while running is an idempotent no-op returning true.
    OMNI_CHECK(Manager::WebServer::Start("127.0.0.1", TestPort()));
    OMNI_CHECK(Manager::WebServer::IsRunning());

    RoundTripOk();

    Manager::WebServer::Stop();
    OMNI_CHECK(!Manager::WebServer::IsRunning());
    // Stop is safe to repeat.
    Manager::WebServer::Stop();

    // The port must be free again: we can bind it ourselves.
    SOCKET probe = socket(AF_INET, SOCK_STREAM, 0);
    OMNI_CHECK(probe != INVALID_SOCKET);
    int opt = 1;
    setsockopt(probe, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(TestPort());
    OMNI_CHECK(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
    OMNI_CHECK(bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != SOCKET_ERROR);
    closesocket(probe);

    // And the server itself can start again on the same port.
    OMNI_CHECK(Manager::WebServer::Start("127.0.0.1", TestPort()));
    RoundTripOk();
    Manager::WebServer::Stop();
    OMNI_CHECK(!Manager::WebServer::IsRunning());
    std::cout << "[PASS] TestStartStopLifecycle\n";
}

void TestIncompleteRequestNoFin() {
    // Content-Length: 5 but only 2 body bytes, no FIN: the server must keep
    // waiting (its own recv timeout is 15s) - the client sees no response
    // within its 2s SO_RCVTIMEO window.
    SOCKET s = ConnectToServer();
    const std::string head = "POST /api/unlock HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 5\r\n\r\nab";
    OMNI_CHECK(SendAll(s, head));
    char buf[256];
    int n = recv(s, buf, sizeof(buf), 0);
    OMNI_CHECK(n == SOCKET_ERROR); // receive timeout, no bytes
    closesocket(s);                // release the server worker before Stop
    std::cout << "[PASS] TestIncompleteRequestNoFin\n";
}

void TestIncompleteRequestWithFin() {
    // Same truncated body, then shutdown(SHUT_WR): the transport must DROP
    // the incomplete request (no response, orderly close) instead of routing
    // half a body to the handler. Fixed alongside this suite - the old
    // ReadFullRequest returned Ok for any non-empty buffer at EOF.
    SOCKET s = ConnectToServer();
    const std::string head = "POST /api/unlock HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 5\r\n\r\nab";
    OMNI_CHECK(SendAll(s, head));
#if defined(_WIN32)
    OMNI_CHECK(shutdown(s, SD_SEND) == 0);
#else
    OMNI_CHECK(shutdown(s, SHUT_WR) == 0);
#endif
    const std::string resp = ReadUntilClose(s);
    OMNI_CHECK(resp.empty()); // dropped, never routed
    OMNI_CHECK(LastRouterRequest() != head);
    closesocket(s);
    std::cout << "[PASS] TestIncompleteRequestWithFin\n";
}

void TestContentLengthTooLarge() {
    // Absurd declared length: rejected at header-parse time with 413.
    SOCKET s = ConnectToServer();
    const std::string head = "POST /api/unlock HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 99999999\r\n\r\n";
    OMNI_CHECK(SendAll(s, head));
    const std::string resp = ReadUntilClose(s);
    OMNI_CHECK(StatusCode(resp) == 413);
    OMNI_CHECK(ResponseBody(resp).find("Payload Too Large") != std::string::npos);
    closesocket(s);

    // Declared body just over the 1 MiB cap (1048577 > 1024*1024): the
    // header-parse gate must reject it from the headers alone. Send NO body
    // bytes - closing a socket while the server still has unread inbound
    // data triggers a TCP RST that can wipe the queued 413 (Windows).
    s = ConnectToServer();
    const std::string head2 = "POST /api/unlock HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 1048577\r\n\r\n";
    OMNI_CHECK(SendAll(s, head2));
    const std::string resp2 = ReadUntilClose(s);
    OMNI_CHECK(StatusCode(resp2) == 413);
    closesocket(s);
    std::cout << "[PASS] TestContentLengthTooLarge\n";
}

void TestOversizedWireBody() {
    // Actually push more than 1 MiB over the wire (headers never terminate,
    // so the completeness check cannot short-circuit): the read loop must
    // trip the accumulated-size gate and answer 413.
    //
    // TCP care: the server stops reading once it decides 413, so its receive
    // window fills and further sends block. We therefore interleave send and
    // recv: the moment the 413 becomes readable we STOP sending and drain it.
    // Continuing to push into a closed peer would raise RST and wipe the
    // queued response before we could read it (observed on Windows).
    SOCKET s = ConnectToServer();
    const std::string chunk = "X-Pad: " + std::string(16000, 'a') + "\r\n";
    OMNI_CHECK(SendAll(s, "POST /api/unlock HTTP/1.1\r\nHost: 127.0.0.1\r\n"));
    std::string resp;
    char buf[8192];
    for (int i = 0; i < 128 && resp.empty(); ++i) { // up to ~2 MiB
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(s, &readSet);
        timeval zero{0, 0};
        if (select(0, &readSet, nullptr, nullptr, &zero) > 0) {
            int n = recv(s, buf, sizeof(buf), 0);
            if (n <= 0)
                break; // closed without response: assertion below will fail
            resp.append(buf, static_cast<size_t>(n));
            break; // 413 seen: stop writing immediately
        }
        if (!SendAll(s, chunk))
            break; // server already closed after sending 413
    }
    // Drain whatever else the server queued, then it closes (Connection: close).
    resp += ReadUntilClose(s);
    OMNI_CHECK(!resp.empty());
    OMNI_CHECK(StatusCode(resp) == 413);
    closesocket(s);
    std::cout << "[PASS] TestOversizedWireBody\n";
}

void TestConcurrentFullRequests() {
    // 8 threads, each a complete GET on its own connection: every response
    // must be a full, well-framed 200.
    std::atomic<int> okCount{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&okCount]() {
            SOCKET s = ConnectToServer();
            if (!SendAll(s, GetRequest())) {
                closesocket(s);
                return;
            }
            const std::string resp = ReadUntilClose(s);
            closesocket(s);
            if (resp.rfind("HTTP/1.1 200 OK", 0) == 0 && ResponseBody(resp) == "{\"ok\":true}" &&
                resp.find("Content-Length: 11\r\n") != std::string::npos) {
                ++okCount;
            }
        });
    }
    for (auto& t : threads)
        t.join();
    OMNI_CHECK(okCount.load() == 8);
    std::cout << "[PASS] TestConcurrentFullRequests\n";
}

void TestConcurrencyCap() {
    // Occupy all kMaxConcurrentClients=32 slots with connections that send an
    // incomplete header block (no terminating CRLFCRLF) and then stay silent:
    // each server worker blocks in recv (15s server timeout), holding a slot.
    constexpr int kCap = 32; // matches WebServer.cpp kMaxConcurrentClients
    std::vector<SOCKET> slow;
    for (int i = 0; i < kCap; ++i) {
        SOCKET s = ConnectToServer();
        OMNI_CHECK(SendAll(s, "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Hold: yes\r\n"));
        slow.push_back(s);
    }
    // Give the accept loop time to spawn all workers.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // The (cap+1)th connection is accepted then immediately closed: no response bytes.
    SOCKET extra = ConnectToServer();
    char buf[64];
    int n = recv(extra, buf, sizeof(buf), 0);
    // Either orderly FIN (n == 0) or RST from unread queued bytes (n < 0); never HTTP data.
    OMNI_CHECK(n <= 0);
    closesocket(extra);

    // Release the slow clients so their workers exit before Stop().
    for (SOCKET s : slow)
        closesocket(s);
    std::cout << "[PASS] TestConcurrencyCap\n";
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(_WIN32)
    WSADATA wsaData;
    OMNI_CHECK(WSAStartup(MAKEWORD(2, 2), &wsaData) == 0);
#endif

    TestStartStopLifecycle();

    OMNI_CHECK(Manager::WebServer::Start("127.0.0.1", TestPort()));
    TestIncompleteRequestNoFin();
    TestIncompleteRequestWithFin();
    TestContentLengthTooLarge();
    TestOversizedWireBody();
    TestConcurrentFullRequests();
    Manager::WebServer::Stop(); // all clients closed by the tests above

    OMNI_CHECK(Manager::WebServer::Start("127.0.0.1", TestPort()));
    TestConcurrencyCap();
    Manager::WebServer::Stop();
    OMNI_CHECK(!Manager::WebServer::IsRunning());

#if defined(_WIN32)
    WSACleanup();
#endif
    std::cout << "All WebServer tests passed.\n";
    return 0;
}