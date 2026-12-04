#pragma once
#include <string>

namespace Manager {

class ApiRouter {
public:
    static std::string HandleRequest(const std::string& request);

    // Serializes a complete HTTP/1.1 response (no-store, Connection: close).
    // Shared with WebServer's transport-level error replies so every response
    // carries identical framing headers.
    static std::string MakeHttpResponse(int statusCode, const std::string& contentType, const std::string& body);
};

} // namespace Manager
