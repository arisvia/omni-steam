#pragma once
#include <cstdint>
#include <string>

namespace Manager {

class WebServer {
public:
    static bool Start(const std::string& host = "127.0.0.1", uint16_t port = 8080);
    static void Stop();
    static bool IsRunning();
    // Port the running server bound to (0 when stopped). Lets handlers build
    // self-referential URLs / registrations without plumbing the port around.
    static uint16_t GetPort();
};

} // namespace Manager
