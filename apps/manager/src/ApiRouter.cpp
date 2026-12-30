#include "ApiRouter.h"

#include "Autostart.h"
#include "CloudSaveManager.h"
#include "ConfigManager.h"
#include "CoreInstaller.h"
#include "DenuvoImporter.h"
#include "DepotKeyStore.h"
#include "Doctor.h"
#include "ScriptManager.h"
#include "StaticAssets.h"
#include "SteamApi.h"
#include "SteamLauncher.h"
#include "WebDavClient.h"
#include "WebServer.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <iomanip>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <toml++/toml.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

#include "OmniPlatform/JsonField.h"
#include "OmniPlatform/OmniPlatform.h"

namespace Manager {

namespace {

bool CheckSteamProcess(uint32_t* outPid = nullptr) {
    return SteamLauncher::IsSteamRunning(outPid);
}

} // namespace

std::string ApiRouter::MakeHttpResponse(int statusCode, const std::string& contentType, const std::string& body) {
    std::ostringstream oss;
    std::string statusText;
    switch (statusCode) {
        case 200:
            statusText = "200 OK";
            break;
        case 400:
            statusText = "400 Bad Request";
            break;
        case 401:
            statusText = "401 Unauthorized";
            break;
        case 403:
            statusText = "403 Forbidden";
            break;
        case 404:
            statusText = "404 Not Found";
            break;
        case 413:
            statusText = "413 Payload Too Large";
            break;
        default:
            statusText = "500 Internal Server Error";
            break;
    }
    oss << "HTTP/1.1 " << statusText << "\r\n"
        << "Content-Type: " << contentType << "; charset=utf-8\r\n"
        << "Content-Length: " << body.length() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    return oss.str();
}

namespace {

// Local shorthand for the member serializer above.
std::string MakeHttpResponse(int statusCode, const std::string& contentType, const std::string& body) {
    return ApiRouter::MakeHttpResponse(statusCode, contentType, body);
}

bool ParseUint32Safe(const std::string& text, uint32_t& out) {
    // Strict all-digits parse: std::stoul accepted signs/whitespace and its
    // overflow behaviour differed by platform ("-1" passed on Windows, failed
    // on Linux). IDs are never negative.
    if (text.empty() || text.size() > 10)
        return false;
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + static_cast<uint64_t>(c - '0');
        if (value > 0xFFFFFFFFull)
            return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

// Raw "?key=value" value (first occurrence, URL-encoded as received; callers
// decode). "" when absent. Scoped to the request line: a whole-request search
// let a Referer/Cookie header ("...?q=evil") shadow the real query string.
std::string GetQueryParam(const std::string& request, const std::string& key) {
    const size_t lineEnd = request.find_first_of("\r\n");
    const std::string requestLine = request.substr(0, lineEnd == std::string::npos ? request.size() : lineEnd);
    const size_t queryStart = requestLine.find('?');
    if (queryStart == std::string::npos)
        return "";
    const std::string query = requestLine.substr(queryStart + 1);
    const std::string needle = key + "=";
    size_t pos = 0;
    while (pos < query.size()) {
        // Match whole parameter names only: "appid=" must not match "xappid=".
        if (query.compare(pos, needle.size(), needle) == 0 && (pos == 0 || query[pos - 1] == '&')) {
            const size_t start = pos + needle.size();
            const size_t end = query.find_first_of("& ", start);
            return query.substr(start, (end == std::string::npos ? query.size() : end) - start);
        }
        const size_t next = query.find('&', pos);
        if (next == std::string::npos)
            break;
        pos = next + 1;
    }
    return "";
}

uint32_t GetQueryParamUint32(const std::string& request, const std::string& key) {
    uint32_t value = 0;
    ParseUint32Safe(GetQueryParam(request, key), value);
    return value;
}

// Request body (past the header/body CRLF separator); "" when absent, matching
// every historical handler's guard.
std::string GetRequestBody(const std::string& request) {
    const size_t bodyPos = request.find("\r\n\r\n");
    return bodyPos == std::string::npos ? "" : request.substr(bodyPos + 4);
}

// Prefix match with a path boundary: "/api/status" must not match
// "/api/statusfoo" - the next char must be space, '?' or end of request line.
bool RouteIs(const std::string& request, const char* methodAndPath) {
    const size_t len = std::strlen(methodAndPath);
    if (request.compare(0, len, methodAndPath) != 0)
        return false;
    if (request.size() == len)
        return true;
    const char next = request[len];
    return next == ' ' || next == '?' || next == '\r' || next == '\n';
}

std::string MakeSuccessResponse(bool ok) {
    return MakeHttpResponse(200, "application/json", ok ? "{\"success\":true}" : "{\"success\":false}");
}

// JSON-escapes a body string field ("text"). Returns false when absent.
bool GetBodyStringField(const std::string& body, const std::string& field, std::string& out) {
    const size_t keyPos = body.find("\"" + field + "\"");
    if (keyPos == std::string::npos)
        return false;
    size_t colon = body.find(':', keyPos + field.size() + 2);
    if (colon == std::string::npos)
        return false;
    size_t q1 = body.find('"', colon + 1);
    if (q1 == std::string::npos)
        return false;
    // Find closing unescaped quote
    size_t pos = q1 + 1;
    std::string raw;
    while (pos < body.size()) {
        if (body[pos] == '\\' && pos + 1 < body.size()) {
            char esc = body[pos + 1];
            if (esc == 'u' && pos + 5 < body.size()) {
                uint32_t cp = 0;
                bool okHex = true;
                for (int k = 1; k <= 4; ++k) {
                    char hc = body[pos + 1 + k];
                    cp <<= 4;
                    if (hc >= '0' && hc <= '9')
                        cp |= static_cast<uint32_t>(hc - '0');
                    else if (hc >= 'a' && hc <= 'f')
                        cp |= static_cast<uint32_t>(hc - 'a' + 10);
                    else if (hc >= 'A' && hc <= 'F')
                        cp |= static_cast<uint32_t>(hc - 'A' + 10);
                    else {
                        okHex = false;
                        break;
                    }
                }
                if (okHex && cp > 0) {
                    if (cp < 0x80) {
                        raw.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        raw.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        raw.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        raw.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        raw.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        raw.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    pos += 6;
                    continue;
                }
            }
            switch (esc) {
                case 'n':
                    raw.push_back('\n');
                    break;
                case 'r':
                    raw.push_back('\r');
                    break;
                case 't':
                    raw.push_back('\t');
                    break;
                case 'b':
                    raw.push_back('\b');
                    break;
                case 'f':
                    raw.push_back('\f');
                    break;
                default:
                    raw.push_back(esc);
                    break;
            }
            pos += 2;
            continue;
        }
        if (body[pos] == '"') {
            out = raw;
            return true;
        }
        raw.push_back(body[pos]);
        ++pos;
    }
    return false;
}

std::string SerializeKeyPreviewItems(const std::vector<DepotKeyStore::KeyPreviewItem>& items) {
    std::ostringstream json;
    json << "{\"success\":true,\"count\":" << items.size() << ",\"items\":[";
    size_t newCount = 0, sameCount = 0, conflictCount = 0, invalidCount = 0;
    for (const auto& it : items) {
        if (it.status == "new")
            ++newCount;
        else if (it.status == "same")
            ++sameCount;
        else if (it.status == "conflict")
            ++conflictCount;
        else
            ++invalidCount;
    }
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& it = items[i];
        if (i)
            json << ",";
        json << "{\"depotId\":" << it.depotId << ",\"keyHex\":\"" << OmniPlatform::Encoding::EscapeJson(it.keyHex)
             << "\""
             << ",\"existingKeyHex\":\"" << OmniPlatform::Encoding::EscapeJson(it.existingKeyHex) << "\""
             << ",\"status\":\"" << it.status << "\"}";
    }
    json << "],\"summary\":{\"new\":" << newCount << ",\"same\":" << sameCount << ",\"conflict\":" << conflictCount
         << ",\"invalid\":" << invalidCount << "}}";
    return json.str();
}

// appId from a JSON request body ({"appId": N}); 0 when absent/malformed.
uint32_t GetBodyAppId(const std::string& body) {
    static const std::regex idRegex("\"appId\"\\s*:\\s*(\\d+)");
    std::smatch m;
    uint32_t appId = 0;
    if (std::regex_search(body, m, idRegex))
        ParseUint32Safe(m[1].str(), appId);
    return appId;
}

// WebDAV settings from the persisted config, with the default remote root
// fallback shared by every cloud handler.
WebDavConfig WebDavConfigFromStore() {
    return WebDavConfigFromDto(ConfigManager::ReadConfig());
}

// Shared backup/restore handler shape: appId body -> stored WebDAV config ->
// operation -> success/message JSON.
template <typename Op>
std::string HandleCloudOperation(const std::string& request, Op op, const char* okMsg, const char* failMsg) {
    const uint32_t appId = GetBodyAppId(GetRequestBody(request));
    const auto cfg = ConfigManager::ReadConfig();
    WebDavConfig webdav = WebDavConfigFromDto(cfg);
    if (!cfg.cloudEnabled)
        webdav.serverUrl.clear(); // disabled cloud: local snapshot path, matching CLI/daemon semantics
    const bool success = op(appId, webdav);
    std::ostringstream json;
    json << "{\"success\":" << (success ? "true" : "false") << ",\"message\":\"" << (success ? okMsg : failMsg)
         << "\"}";
    return MakeHttpResponse(200, "application/json", json.str());
}

constexpr const char* kKeepPasswordMarker = "__OMNI_KEEP__";

std::string ToLowerCopy(const std::string& value) {
    return OmniPlatform::Encoding::ToLower(value);
}

// Extracts a request header value (first occurrence, case-insensitive name).
std::string GetRequestHeader(const std::string& request, const char* name) {
    size_t headerEnd = request.find("\r\n\r\n");
    std::string headers = request.substr(0, headerEnd == std::string::npos ? request.size() : headerEnd);
    const std::string needle = ToLowerCopy(name) + ":";

    size_t lineStart = 0;
    while (lineStart < headers.size()) {
        size_t lineEnd = headers.find('\n', lineStart);
        std::string line =
            headers.substr(lineStart, (lineEnd == std::string::npos ? headers.size() : lineEnd) - lineStart);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        if (ToLowerCopy(line).rfind(needle, 0) == 0) {
            std::string value = line.substr(needle.size());
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
                value.erase(value.begin());
            while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
                value.pop_back();
            return value;
        }
        if (lineEnd == std::string::npos)
            break;
        lineStart = lineEnd + 1;
    }
    return "";
}

bool IsValidPortString(const std::string& portStr) {
    if (portStr.empty() || portStr.size() > 5)
        return false;
    for (unsigned char c : portStr) {
        if (!std::isdigit(c))
            return false;
    }
    try {
        return std::stoul(portStr) <= 65535ul;
    } catch (...) {
        return false;
    }
}

bool IsValidWebDavUrl(const std::string& url) {
    if (url.empty())
        return false;
    std::string lower = ToLowerCopy(url);
    size_t schemeLen = 0;
    if (lower.rfind("https://", 0) == 0) {
        schemeLen = 8;
    } else if (lower.rfind("http://", 0) == 0) {
        schemeLen = 7;
    } else {
        return false;
    }
    if (url.size() <= schemeLen)
        return false;
    for (unsigned char c : url) {
        if (c < 0x20 || c == 0x7f || std::isspace(c))
            return false;
    }
    return true;
}

// Accepts "127.0.0.1[:port]", "localhost[:port]", "[::1][:port]".
bool IsLocalAuthority(std::string authority) {
    authority = ToLowerCopy(authority);
    const std::string schemeSep = "://";
    size_t authStart = authority.find(schemeSep);
    if (authStart != std::string::npos)
        authority = authority.substr(authStart + schemeSep.length());
    size_t pathSlash = authority.find_first_of("/?#");
    if (pathSlash != std::string::npos)
        authority = authority.substr(0, pathSlash);
    if (authority.empty())
        return false;

    if (authority.front() == '[') {
        size_t closeBracket = authority.find(']');
        if (closeBracket == std::string::npos)
            return false;
        std::string rest = authority.substr(closeBracket + 1);
        if (!rest.empty()) {
            if (rest.front() != ':' || !IsValidPortString(rest.substr(1)))
                return false;
        }
        authority = authority.substr(0, closeBracket + 1);
    } else {
        if (authority.find('[') != std::string::npos || authority.find(']') != std::string::npos)
            return false;
        size_t firstColon = authority.find(':');
        size_t lastColon = authority.rfind(':');
        if (firstColon != std::string::npos && firstColon == lastColon) {
            if (!IsValidPortString(authority.substr(lastColon + 1)))
                return false;
            authority = authority.substr(0, lastColon);
        }
        if (!authority.empty() && authority.back() == '.')
            authority.pop_back();
    }

    return authority == "127.0.0.1" || authority == "localhost" || authority == "::1" || authority == "[::1]" ||
           authority == "[0000:0000:0000:0000:0000:0000:0000:0001]";
}

// Blocks DNS-rebinding (Host must be loopback) and browser CSRF (an Origin
// header on state-changing requests must also be loopback). Non-browser
// clients that omit Origin are allowed.
bool ValidateRequestOrigin(const std::string& request) {
    std::string host = GetRequestHeader(request, "Host");
    if (!host.empty() && !IsLocalAuthority(host))
        return false;

    if (request.rfind("POST", 0) == 0 || request.rfind("PUT", 0) == 0 || request.rfind("DELETE", 0) == 0) {
        std::string origin = GetRequestHeader(request, "Origin");
        if (!origin.empty() && !IsLocalAuthority(origin))
            return false;
    }
    return true;
}

// Optional shared-secret gate: when [webui] token is set in omnisteam.toml,
// every request must carry "X-Omni-Token: <token>".
bool ValidateAccessToken(const std::string& request) {
    static const std::string requiredToken = [] {
        try {
            auto tbl = toml::parse_file(ConfigManager::GetConfigFilePath());
            return tbl["webui"]["token"].value_or(std::string{});
        } catch (...) {
            return std::string{};
        }
    }();
    if (requiredToken.empty())
        return true;

    std::string provided = GetRequestHeader(request, "X-Omni-Token");
    return !provided.empty() && provided == requiredToken;
}

} // namespace

std::string ApiRouter::HandleRequest(const std::string& request) {
    // 0. Loopback origin enforcement (DNS rebinding / CSRF shield)
    if (!ValidateRequestOrigin(request)) {
        spdlog::warn("ApiRouter: Rejected request with non-local Host/Origin header");
        return MakeHttpResponse(403, "text/plain", "403 Forbidden");
    }

    // 0b. Optional shared-secret gate ([webui] token in omnisteam.toml)
    if (!ValidateAccessToken(request)) {
        return MakeHttpResponse(401, "text/plain", "401 Unauthorized");
    }

    // 1. Static HTML Root
    if (request.rfind("GET / ", 0) == 0 || RouteIs(request, "GET /index.html")) {
        return MakeHttpResponse(200, "text/html", StaticAssets::GetIndexHtml());
    }

    // 2. /api/status - Live System & Hook States
    if (RouteIs(request, "GET /api/status")) {
        uint32_t pid = 0;
        bool isRunning = CheckSteamProcess(&pid);
        auto scripts = ScriptManager::ListScripts();
        auto coreStatus = CoreInstaller::GetStatus();
        if (!isRunning) {
            coreStatus.active = false;
            coreStatus.checkAppOwnershipHook = false;
            coreStatus.configStoreHook = false;
            coreStatus.ipcHook = false;
            coreStatus.hooks.clear();
            coreStatus.anchors.clear();
            coreStatus.layout.clear();
        }

        std::ostringstream hooksJson;
        for (size_t i = 0; i < coreStatus.hooks.size(); ++i) {
            if (i != 0)
                hooksJson << ",";
            hooksJson << "\"" << OmniPlatform::Encoding::EscapeJson(coreStatus.hooks[i].first)
                      << "\":" << (coreStatus.hooks[i].second ? "true" : "false");
        }
        std::ostringstream anchorsJson;
        for (size_t i = 0; i < coreStatus.anchors.size(); ++i) {
            if (i != 0)
                anchorsJson << ",";
            anchorsJson << "\"" << OmniPlatform::Encoding::EscapeJson(coreStatus.anchors[i].first) << "\":\""
                        << OmniPlatform::Encoding::EscapeJson(coreStatus.anchors[i].second) << "\"";
        }
        // Layout probes pass through as numbers: tools/smoke_status.py gates
        // them identically via /api/status and the raw file - a missing key
        // means "never observed", not "0/0 ok".
        std::ostringstream layoutJson;
        for (size_t i = 0; i < coreStatus.layout.size(); ++i) {
            if (i != 0)
                layoutJson << ",";
            layoutJson << "\"" << OmniPlatform::Encoding::EscapeJson(coreStatus.layout[i].first)
                       << "\":" << coreStatus.layout[i].second;
        }
        std::ostringstream json;
        json << "{"
             << "\"steamRunning\":" << (isRunning ? "true" : "false") << ","
             << "\"steamPid\":" << pid << ","
             << "\"depotKeysCount\":" << DepotKeyStore::Count() << ","
             << "\"installedScriptsCount\":" << scripts.size() << ","
             << "\"defaultLuaDir\":\"" << OmniPlatform::Encoding::EscapeJson(ScriptManager::GetDefaultLuaDirectory())
             << "\","
             << "\"core\":{"
             << "\"installed\":" << (coreStatus.installed ? "true" : "false") << ","
             << "\"active\":" << (coreStatus.active ? "true" : "false") << ","
             << "\"installedVersion\":\"" << OmniPlatform::Encoding::EscapeJson(coreStatus.installedVersion) << "\","
             << "\"targetModule\":\"" << OmniPlatform::Encoding::EscapeJson(coreStatus.targetModule) << "\","
             << "\"checkAppOwnershipHook\":" << (coreStatus.checkAppOwnershipHook ? "true" : "false") << ","
             << "\"configStoreHook\":" << (coreStatus.configStoreHook ? "true" : "false") << ","
             << "\"ipcHook\":" << (coreStatus.ipcHook ? "true" : "false") << ","
             << "\"hooks\":{" << hooksJson.str() << "},"
             << "\"anchors\":{" << anchorsJson.str() << "},"
             << "\"layout\":{" << layoutJson.str() << "}}"
             << "}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 3. /api/appdetails - App & DLC Details
    if (RouteIs(request, "GET /api/appdetails")) {
        const uint32_t appId = GetQueryParamUint32(request, "appId");

        auto details = SteamApi::GetAppDetails(appId);
        SteamApi::FillMissingDlcNames(details.dlcList);
        std::vector<uint32_t> officialDepotIds;
        for (const auto& d : details.depots) {
            if (!d.isShared)
                officialDepotIds.push_back(d.depotId);
        }
        auto ownedKeys = DepotKeyStore::FindKeysForDepotIds(officialDepotIds);
        size_t matchedOfficial = 0;
        for (uint32_t id : officialDepotIds) {
            if (ownedKeys.count(id))
                ++matchedOfficial;
        }

        std::ostringstream json;
        json << "{"
             << "\"appId\":" << appId << ","
             << "\"name\":\"" << OmniPlatform::Encoding::EscapeJson(details.name) << "\","
             << "\"type\":\"" << OmniPlatform::Encoding::EscapeJson(details.type) << "\","
             << "\"headerImage\":\"" << OmniPlatform::Encoding::EscapeJson(details.headerImage) << "\","
             << "\"description\":\"" << OmniPlatform::Encoding::EscapeJson(details.description) << "\","
             << "\"storeAvailable\":" << (details.storeAvailable ? "true" : "false") << ","
             << "\"retired\":" << (details.retired ? "true" : "false") << ","
             << "\"hasPics\":" << (details.hasPics ? "true" : "false") << ","
             << "\"depotKeySummary\":{"
             << "\"officialDepots\":" << officialDepotIds.size() << ","
             << "\"matchedKeys\":" << matchedOfficial << "},"
             << "\"dlcList\":[";
        for (size_t i = 0; i < details.dlcList.size(); ++i) {
            json << "{\"dlcId\":" << details.dlcList[i].dlcId << ",\"name\":\""
                 << OmniPlatform::Encoding::EscapeJson(details.dlcList[i].name) << "\",\"source\":\""
                 << OmniPlatform::Encoding::EscapeJson(details.dlcList[i].source)
                 << "\",\"availableOnStore\":" << (details.dlcList[i].availableOnStore ? "true" : "false") << "}";
            if (i + 1 < details.dlcList.size())
                json << ",";
        }
        json << "]}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 4. /api/core/install & /api/core/uninstall
    if (RouteIs(request, "POST /api/core/install")) {
        std::string body = GetRequestBody(request);
        std::string channel = "release";
        if (!body.empty()) {
            if (body.find("\"nightly\"") != std::string::npos) {
                channel = "nightly";
            }
        }
        auto res = CoreInstaller::InstallCore(channel);
        std::ostringstream json;
        json << "{\"success\":" << (res.success ? "true" : "false") << ",\"message\":\""
             << OmniPlatform::Encoding::EscapeJson(res.message) << "\"}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    if (RouteIs(request, "POST /api/core/uninstall")) {
        bool ok = CoreInstaller::UninstallCore();
        return MakeSuccessResponse(ok);
    }

    // 4b. /api/steam/launch - start Steam with platform injection active
    if (RouteIs(request, "POST /api/steam/launch")) {
        auto res = SteamLauncher::Launch();
        std::ostringstream json;
        json << "{\"success\":" << (res.success ? "true" : "false") << ",\"message\":\""
             << OmniPlatform::Encoding::EscapeJson(res.message) << "\"}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 5. /api/denuvo/upload - Denuvo Tickets
    if (RouteIs(request, "POST /api/denuvo/upload")) {
        std::string payload = GetRequestBody(request);

        // Header-scoped extraction (case-insensitive): a raw find over the
        // whole request let the ticket payload itself spoof "X-Filename:".
        std::string filename = OmniPlatform::Encoding::UrlDecode(GetRequestHeader(request, "X-Filename"));

        auto res = DenuvoImporter::ImportFromPayload(payload, filename);
        std::ostringstream json;
        json << "{"
             << "\"success\":" << (res.success ? "true" : "false") << ","
             << "\"appId\":" << res.appId << ","
             << "\"gameName\":\"" << OmniPlatform::Encoding::EscapeJson(res.gameName) << "\","
             << "\"dlcCount\":" << res.dlcCount << ","
             << "\"resolvedDepotKeysCount\":" << res.resolvedDepotKeysCount << ","
             << "\"missingDepots\":[";
        for (size_t i = 0; i < res.missingDepots.size(); ++i) {
            json << res.missingDepots[i];
            if (i + 1 < res.missingDepots.size())
                json << ",";
        }
        json << "],\"message\":\"" << OmniPlatform::Encoding::EscapeJson(res.message) << "\"}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 6. /api/search - Store Search
    if (RouteIs(request, "GET /api/search")) {
        const std::string q = GetQueryParam(request, "q");
        std::string cc = GetQueryParam(request, "cc");
        if (cc.empty())
            cc = "US";

        std::string decodedQ = OmniPlatform::Encoding::UrlDecode(q);
        auto results = SteamApi::SearchStore(decodedQ, "schinese", cc);
        std::ostringstream json;
        json << "[";
        for (size_t i = 0; i < results.size(); ++i) {
            // Fast heuristic scan of nearby depot ids (pure memory, no network).
            const auto nearby = DepotKeyStore::FindDepotKeysForApp(results[i].appId);
            json << "{\"appId\":" << results[i].appId << ",\"name\":\""
                 << OmniPlatform::Encoding::EscapeJson(results[i].name) << "\",\"tinyImage\":\""
                 << OmniPlatform::Encoding::EscapeJson(results[i].tinyImage) << "\",\"keyCount\":" << nearby.size()
                 << "}";
            if (i + 1 < results.size())
                json << ",";
        }
        json << "]";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 7. /api/scripts - Script Listing
    if (RouteIs(request, "GET /api/scripts")) {
        auto scripts = ScriptManager::ListScripts();
        // Resolve real cover URLs via PICS common.header_image (handles Steam's
        // new hashed asset paths). Positive entries cache 1h, misses/failures
        // cache 2min so offline script toggles never stall 5s repeatedly.
        struct CoverCacheEntry {
            std::string url;
            std::chrono::steady_clock::time_point fetchedAt;
        };
        static std::mutex coverMutex;
        static std::map<uint32_t, CoverCacheEntry> coverCache;
        const auto resolveOneCover = [](uint32_t appId) -> std::string {
            if (appId == 0)
                return "";
            const std::string url = std::string("https://api.steamcmd.net/v1/info/") + std::to_string(appId);
            auto resp = OmniPlatform::Http::Get(url, 3500);
            if (resp.statusCode == 200 && !resp.body.empty()) {
                return SteamApi::ParsePicsAppDetails(resp.body, appId).headerImage;
            }
            return "";
        };

        const auto nowTs = std::chrono::steady_clock::now();
        std::vector<uint32_t> toResolve;
        std::map<uint32_t, std::string> covers;
        {
            std::lock_guard<std::mutex> lock(coverMutex);
            for (const auto& s : scripts) {
                if (s.primaryAppId == 0)
                    continue;
                auto it = coverCache.find(s.primaryAppId);
                if (it != coverCache.end()) {
                    const auto age = nowTs - it->second.fetchedAt;
                    const auto ttl = it->second.url.empty() ? std::chrono::minutes(2) : std::chrono::hours(1);
                    if (age < ttl) {
                        covers[s.primaryAppId] = it->second.url;
                        continue;
                    }
                }
                if (std::find(toResolve.begin(), toResolve.end(), s.primaryAppId) == toResolve.end()) {
                    toResolve.push_back(s.primaryAppId);
                }
            }
        }
        std::vector<std::string> resolvedCovers(toResolve.size());
        std::atomic<size_t> coverNext{0};
        std::vector<std::future<void>> coverWorkers;
        const size_t coverWorkerCount = std::min<size_t>(6, toResolve.size());
        for (size_t w = 0; w < coverWorkerCount; ++w) {
            coverWorkers.push_back(
                std::async(std::launch::async, [&, toResolveCopy = toResolve, resolvedPtr = &resolvedCovers,
                                                coverNextPtr = &coverNext]() mutable {
                    while (true) {
                        size_t idx = coverNextPtr->fetch_add(1);
                        if (idx >= toResolveCopy.size())
                            break;
                        try {
                            (*resolvedPtr)[idx] = resolveOneCover(toResolveCopy[idx]);
                        } catch (...) {
                        }
                    }
                }));
        }
        for (auto& f : coverWorkers)
            f.wait();
        {
            std::lock_guard<std::mutex> lock(coverMutex);
            for (size_t i = 0; i < toResolve.size(); ++i) {
                coverCache[toResolve[i]] = CoverCacheEntry{resolvedCovers[i], nowTs};
                covers[toResolve[i]] = resolvedCovers[i];
            }
        }

        std::ostringstream json;
        json << "[";
        for (size_t i = 0; i < scripts.size(); ++i) {
            std::string cover = covers.count(scripts[i].primaryAppId) ? covers[scripts[i].primaryAppId] : "";
            if (cover.empty() && scripts[i].primaryAppId != 0) {
                cover = "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/" +
                        std::to_string(scripts[i].primaryAppId) + "/header.jpg";
            }
            json << "{\"fileName\":\"" << OmniPlatform::Encoding::EscapeJson(scripts[i].fileName)
                 << "\",\"fullPath\":\"" << OmniPlatform::Encoding::EscapeJson(scripts[i].fullPath) << "\",\"title\":\""
                 << OmniPlatform::Encoding::EscapeJson(scripts[i].title)
                 << "\",\"primaryAppId\":" << scripts[i].primaryAppId << ",\"headerImage\":\""
                 << OmniPlatform::Encoding::EscapeJson(cover) << "\""
                 << ",\"enabled\":" << (scripts[i].enabled ? "true" : "false")
                 << ",\"fileSize\":" << scripts[i].fileSize << "}";
            if (i + 1 < scripts.size())
                json << ",";
        }
        json << "]";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 8. /api/unlock - Unlock Game & Match Keys
    if (RouteIs(request, "POST /api/unlock")) {
        const std::string body = GetRequestBody(request);
        const uint32_t appId = GetBodyAppId(body);
        if (appId == 0) {
            return MakeHttpResponse(400, "application/json",
                                    "{\"success\":false,\"message\":\"Missing or invalid appId\"}");
        }
        auto details = SteamApi::GetAppDetails(appId);
        UnlockGameSpec spec;
        spec.appId = appId;
        spec.gameName = details.name.empty() ? ("App_" + std::to_string(appId)) : details.name;
        spec.dlcAppIds = details.dlcAppIds;

        std::vector<uint32_t> targetDepotIds;
        auto appendOwnedDepots = [&targetDepotIds, &spec, appId](uint32_t ownerAppId) {
            std::set<uint32_t> uniqueDepots;
            for (const auto& d : SteamApi::GetAppDepots(ownerAppId)) {
                if (!d.isShared && uniqueDepots.insert(d.depotId).second) {
                    targetDepotIds.push_back(d.depotId);
                    uint32_t dlcOwner = d.dlcAppId != 0 ? d.dlcAppId : ownerAppId;
                    if (dlcOwner != appId) {
                        spec.depotOwners[d.depotId] = dlcOwner;
                    }
                }
            }
        };
        appendOwnedDepots(appId);
        for (uint32_t dlcAppId : details.dlcAppIds) {
            appendOwnedDepots(dlcAppId);
        }
        auto matchedKeys = DepotKeyStore::FindKeysForUnlock(appId, {}, targetDepotIds);
        for (const auto& [depotId, keyHex] : matchedKeys) {
            if (depotId == appId) {
                spec.depotKeyHex = keyHex;
            }
            spec.depotKeys[depotId] = keyHex;
        }
        const bool saved = ScriptManager::SaveGameUnlock(spec);
        std::ostringstream json;
        json << "{\"success\":" << (saved ? "true" : "false") << ",\"appId\":" << appId
             << ",\"dlcCount\":" << spec.dlcAppIds.size();
        if (!saved) {
            json << ",\"message\":\"Failed to write unlock script\"";
        }
        json << "}";
        return MakeHttpResponse(saved ? 200 : 500, "application/json", json.str());
    }

    // 8a. /api/keys/app-counts - Lightweight local count of keys per appId
    if (RouteIs(request, "POST /api/keys/app-counts")) {
        const std::string body = GetRequestBody(request);
        if (body.size() > 16384) {
            return MakeHttpResponse(400, "application/json", "{\"success\":false,\"message\":\"Payload too large\"}");
        }
        const size_t arrPos = body.find('[');
        const std::string appIdsArr = arrPos == std::string::npos ? "" : body.substr(arrPos);
        std::ostringstream json;
        json << "{\"success\":true,\"counts\":{";
        bool first = true;
        if (!appIdsArr.empty()) {
            const size_t closeBracket = appIdsArr.find(']');
            const std::string inner = appIdsArr.substr(0, closeBracket);
            uint32_t scanned = 0;
            static const std::regex numRegex("\\d{1,10}");
            for (auto it = std::sregex_iterator(inner.begin(), inner.end(), numRegex); it != std::sregex_iterator();
                 ++it) {
                if (++scanned > 200)
                    break;
                uint32_t appId = 0;
                if (!ParseUint32Safe(it->str(), appId) || appId == 0)
                    continue;
                const size_t count = DepotKeyStore::FindDepotKeysForApp(appId).size();
                if (!first)
                    json << ",";
                first = false;
                json << "\"" << appId << "\":" << count;
            }
        }
        json << "}}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 8a-2. /api/lua-source/search - Search/browse PanTools Lua library (争渡宝库)
    if (RouteIs(request, "POST /api/lua-source/search")) {
        const std::string body = GetRequestBody(request);
        std::string keyword, userId, folderId, parentPath;
        GetBodyStringField(body, "keyword", keyword);
        GetBodyStringField(body, "userId", userId);
        GetBodyStringField(body, "folderId", folderId);
        GetBodyStringField(body, "parentPath", parentPath);
        if (userId.empty())
            userId = "u_Elx65wZv";
        // Allow only safe alphanumeric/underscore PanTools user IDs.
        static const std::regex userIdRe("^[A-Za-z0-9_]{1,40}$");
        if (!std::regex_match(userId, userIdRe) || (keyword.empty() && folderId.empty())) {
            return MakeHttpResponse(400, "application/json",
                                    "{\"success\":false,\"message\":\"Invalid userId or missing keyword\"}");
        }
        if (keyword.size() > 120) {
            return MakeHttpResponse(400, "application/json", "{\"success\":false,\"message\":\"Keyword too long\"}");
        }

        const std::string browserUa = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like "
                                      "Gecko) Chrome/131.0.0.0 Safari/537.36";
        auto getApiJson = [&](const std::string& url) -> std::string {
            auto resp = OmniPlatform::Http::Get(url, 10000, browserUa.c_str());
            if (resp.statusCode != 200 || resp.body.empty() ||
                resp.body.find("\"success\":true") == std::string::npos) {
                return "";
            }
            return resp.body;
        };
        auto enc = [](const std::string& s) { return OmniPlatform::Encoding::UrlEncode(s); };

        struct LuaItem {
            std::string id, name, parentPath, sizeText;
            bool isDir = false;
        };
        auto parseItems = [](const std::string& respText) {
            std::vector<LuaItem> out;
            const std::string dataObj = OmniPlatform::JsonField::ObjectText(respText, "data");
            const std::string listArr = [&]() {
                size_t p = dataObj.find("\"list\"");
                if (p == std::string::npos)
                    return std::string();
                size_t lb = dataObj.find('[', p);
                if (lb == std::string::npos)
                    return std::string();
                size_t rb = OmniPlatform::JsonField::FindContainerEnd(dataObj, lb);
                if (rb == std::string::npos)
                    return std::string();
                return dataObj.substr(lb, rb - lb + 1);
            }();
            if (listArr.empty())
                return out;
            size_t pos = 0;
            while ((pos = listArr.find('{', pos)) != std::string::npos) {
                size_t end = OmniPlatform::JsonField::FindContainerEnd(listArr, pos);
                if (end == std::string::npos)
                    break;
                std::string obj = listArr.substr(pos, end - pos + 1);
                LuaItem it;
                it.id = OmniPlatform::JsonField::GetString(obj, "id");
                it.name = OmniPlatform::JsonField::GetString(obj, "name");
                it.parentPath = OmniPlatform::JsonField::GetString(obj, "path");
                it.sizeText = OmniPlatform::JsonField::GetString(obj, "size_formatted");
                it.isDir = OmniPlatform::JsonField::GetBool(obj, "is_dir") ||
                           OmniPlatform::JsonField::GetUint(obj, "is_dir") != 0;
                if (!it.id.empty() && !it.name.empty())
                    out.push_back(std::move(it));
                pos = end + 1;
            }
            return out;
        };

        std::vector<LuaItem> results;
        std::string breadcrumb;
        if (!folderId.empty()) {
            const std::string url = "https://list.pantools.cn/api/files.php?action=list&user_id=" + enc(userId) +
                                    "&fid=" + enc(folderId) + "&path=" + enc(parentPath) +
                                    "&page=1&num=50&order=name&asc=1";
            auto items = parseItems(getApiJson(url));
            for (auto& it : items) {
                const bool isLua = it.name.size() >= 4 && ToLowerCopy(it.name).rfind(".lua") == it.name.size() - 4;
                if (it.isDir || isLua) {
                    results.push_back(std::move(it));
                }
            }
            breadcrumb = folderId;
        } else {
            const std::string url = "https://list.pantools.cn/api/files.php?action=search&user_id=" + enc(userId) +
                                    "&keyword=" + enc(keyword) + "&page=1&num=40&order=name&asc=1";
            auto items = parseItems(getApiJson(url));
            // 1. Direct .lua files matching the query first
            for (const auto& it : items) {
                if (!it.isDir && it.name.size() >= 4 && ToLowerCopy(it.name).rfind(".lua") == it.name.size() - 4) {
                    results.push_back(it);
                }
            }
            // 2. If keyword was a game title and search mostly matched folders, drill into matching game folders
            //    to find their contained .lua files (typically <appid>.lua).
            if (results.empty() || keyword.find_first_not_of("0123456789") != std::string::npos) {
                std::vector<LuaItem> dirs;
                for (const auto& it : items) {
                    if (it.isDir)
                        dirs.push_back(it);
                }
                size_t scannedDirs = 0;
                for (const auto& d : dirs) {
                    if (scannedDirs >= 3 || results.size() >= 12)
                        break;
                    // Skip non-lua media/mod/docx folders when the name doesn't look like a game depot entry
                    const std::string lowerName = ToLowerCopy(d.name);
                    if (lowerName.find("教程") != std::string::npos || lowerName.find(".rar") != std::string::npos ||
                        lowerName.find(".mp4") != std::string::npos || lowerName.find(".docx") != std::string::npos ||
                        lowerName.find("补丁") != std::string::npos || lowerName.find("修改器") != std::string::npos) {
                        continue;
                    }
                    ++scannedDirs;
                    const std::string subUrl =
                        "https://list.pantools.cn/api/files.php?action=list&user_id=" + enc(userId) +
                        "&fid=" + enc(d.id) + "&path=" + enc(d.parentPath) + "&page=1&num=50&order=name&asc=1";
                    auto subItems = parseItems(getApiJson(subUrl));
                    for (const auto& sub : subItems) {
                        if (!sub.isDir && sub.name.size() >= 4 &&
                            ToLowerCopy(sub.name).rfind(".lua") == sub.name.size() - 4) {
                            results.push_back(sub);
                        }
                    }
                    if (results.size() >= 12)
                        break;
                }
            }
        }

        // Cap result count to keep payload tidy
        if (results.size() > 30)
            results.resize(30);

        std::ostringstream json;
        json << "{\"success\":true,\"userId\":\"" << OmniPlatform::Encoding::EscapeJson(userId) << "\",\"items\":[";
        for (size_t i = 0; i < results.size(); ++i) {
            if (i)
                json << ",";
            json << "{\"id\":\"" << OmniPlatform::Encoding::EscapeJson(results[i].id) << "\",\"name\":\""
                 << OmniPlatform::Encoding::EscapeJson(results[i].name) << "\",\"parentPath\":\""
                 << OmniPlatform::Encoding::EscapeJson(results[i].parentPath) << "\",\"sizeText\":\""
                 << OmniPlatform::Encoding::EscapeJson(results[i].sizeText)
                 << "\",\"isDir\":" << (results[i].isDir ? "true" : "false") << "}";
        }
        json << "]}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    if (RouteIs(request, "POST /api/lua-source/share-link")) {
        const std::string body = GetRequestBody(request);
        std::string fileId, fileName, fatherId, userId;
        GetBodyStringField(body, "fileId", fileId);
        GetBodyStringField(body, "fileName", fileName);
        GetBodyStringField(body, "fatherId", fatherId);
        GetBodyStringField(body, "userId", userId);
        if (userId.empty())
            userId = "u_Elx65wZv";
        const bool forceRefresh =
            body.find("\"refresh\":true") != std::string::npos || body.find("\"refresh\": true") != std::string::npos;
        static const std::regex uidRe("^[A-Za-z0-9_]{1,40}$");
        if (fileId.empty() || fileName.empty() || fileName.size() > 300 || !std::regex_match(userId, uidRe) ||
            fileId.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
            return MakeHttpResponse(400, "application/json",
                                    "{\"success\":false,\"message\":\"Invalid file parameters\"}");
        }

        struct GuestSession {
            std::string cookie;
            std::chrono::steady_clock::time_point fetchedAt;
        };
        static std::mutex sessionMutex;
        static std::map<std::string, GuestSession> sessions;
        const std::string browserUa = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like "
                                      "Gecko) Chrome/131.0.0.0 Safari/537.36";
        const std::string referer = "https://list.pantools.cn/" + userId;

        auto acquireSession = [&](bool forceNew) -> std::string {
            const auto nowT = std::chrono::steady_clock::now();
            {
                std::lock_guard<std::mutex> lock(sessionMutex);
                auto it = sessions.find(userId);
                if (!forceNew && it != sessions.end() && (nowT - it->second.fetchedAt) < std::chrono::hours(10)) {
                    return it->second.cookie;
                }
            }
            // Perform network I/O WITHOUT holding sessionMutex (avoids parking all
            // concurrent share-link threads behind one HTTP timeout).
            auto r = OmniPlatform::Http::Get("https://list.pantools.cn/api/users.php?action=get&user_id=" +
                                                 OmniPlatform::Encoding::UrlEncode(userId),
                                             8000, browserUa.c_str());
            std::map<std::string, std::string> kv;
            for (const auto& sc : r.setCookies) {
                const auto semi = sc.find(';');
                const std::string pair = sc.substr(0, semi);
                const auto eq = pair.find('=');
                if (eq != std::string::npos)
                    kv[pair.substr(0, eq)] = pair.substr(eq + 1);
            }
            std::string cookieStr;
            if (kv.count("pt_vid"))
                cookieStr += "pt_vid=" + kv["pt_vid"];
            if (kv.count("pt_vt")) {
                if (!cookieStr.empty())
                    cookieStr += "; ";
                cookieStr += "pt_vt=" + kv["pt_vt"];
            }
            if (cookieStr.empty())
                return "";
            {
                std::lock_guard<std::mutex> lock(sessionMutex);
                sessions[userId] = GuestSession{cookieStr, nowT};
            }
            return cookieStr;
        };

        auto doShare = [&](const std::string& cookie, bool refresh) {
            std::string url =
                "https://list.pantools.cn/api/share.php?file_id=" + OmniPlatform::Encoding::UrlEncode(fileId) +
                "&user_id=" + OmniPlatform::Encoding::UrlEncode(userId) +
                "&file_name=" + OmniPlatform::Encoding::UrlEncode(fileName) +
                "&father_id=" + OmniPlatform::Encoding::UrlEncode(fatherId);
            if (refresh)
                url += "&refresh=true";
            std::vector<std::string> hdrs = {"Referer: " + referer, "Content-Type: application/json",
                                             "Accept: application/json, text/plain, */*"};
            if (!cookie.empty())
                hdrs.push_back("Cookie: " + cookie);
            return OmniPlatform::Http::Get(url, 15000, browserUa.c_str(), hdrs);
        };

        auto extractLinkAndPwd = [](const std::string& bodyText, std::string& link, std::string& pwd) {
            link = OmniPlatform::JsonField::GetString(bodyText, "link");
            if (link.empty())
                link = OmniPlatform::JsonField::GetString(bodyText, "share_url");
            size_t sp = 0;
            while ((sp = link.find("\\/", sp)) != std::string::npos) {
                link.erase(sp, 1);
                ++sp;
            }
            pwd = OmniPlatform::JsonField::GetString(bodyText, "pwd");
        };

        // Check a Quark share link liveness (token API returns HTTP 200 + code:0 when alive,
        // HTTP 404 / non-zero code when deleted or cancelled). Non-quark links skip the check.
        auto isQuarkLinkAlive = [&](const std::string& linkText, const std::string& pwdText) -> bool {
            const size_t sPos = linkText.find("/s/");
            if (sPos == std::string::npos)
                return true; // not a quark /s/ link; trust share.php response
            size_t idStart = sPos + 3;
            size_t idEnd = linkText.find_first_of("?#/&", idStart);
            const std::string pwdId =
                linkText.substr(idStart, (idEnd == std::string::npos ? linkText.size() : idEnd) - idStart);
            if (pwdId.empty())
                return true;
            const std::string tokenBody = "{\"pwd_id\":\"" + OmniPlatform::Encoding::EscapeJson(pwdId) +
                                           "\",\"passcode\":\"" + OmniPlatform::Encoding::EscapeJson(pwdText) + "\"}";
            auto tr =
                OmniPlatform::Http::Post("https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=PC&fr=pc",
                                         tokenBody, "application/json", 8000, browserUa.c_str());
            if (tr.statusCode == 200 && tr.body.find("\"code\":0") != std::string::npos) {
                return true;
            }
            // Timeout/network failure (statusCode==0) shouldn't trigger a false refresh
            if (tr.statusCode == 0)
                return true;
            return false;
        };

        auto resp = doShare(acquireSession(false), forceRefresh);
        if (resp.statusCode == 403 || resp.body.find("访客凭据已失效") != std::string::npos ||
            resp.body.find("\"success\":true") == std::string::npos) {
            resp = doShare(acquireSession(true), forceRefresh);
        }

        std::string link, pwd;
        extractLinkAndPwd(resp.body, link, pwd);
        bool autoRefreshed = false;
        if (forceRefresh && link.empty()) {
            resp = doShare(acquireSession(true), true);
            extractLinkAndPwd(resp.body, link, pwd);
        }
        if (!link.empty() && link.rfind("https://", 0) != 0 && link.rfind("http://", 0) != 0) {
            link.clear(); // reject javascript:/data: or non-http links from external share API
        }
        if (link.empty()) {
            std::string apiMsg = OmniPlatform::JsonField::GetString(resp.body, "message");
            std::ostringstream err;
            err << "{\"success\":false,\"message\":\""
                << OmniPlatform::Encoding::EscapeJson(apiMsg.empty() ? "生成分享链接失败，请稍后重试" : apiMsg)
                << "\"}";
            return MakeHttpResponse(200, "application/json", err.str());
        }

        // Auto-heal dead cached shares even when PanTools thought its cached link was still good.
        if (!forceRefresh && !isQuarkLinkAlive(link, pwd)) {
            auto refreshed = doShare(acquireSession(false), true);
            std::string newLink, newPwd;
            extractLinkAndPwd(refreshed.body, newLink, newPwd);
            if (!newLink.empty()) {
                link = newLink;
                pwd = newPwd;
                autoRefreshed = true;
            }
        }

        std::ostringstream json;
        json << "{\"success\":true,\"link\":\"" << OmniPlatform::Encoding::EscapeJson(link) << "\",\"pwd\":\""
             << OmniPlatform::Encoding::EscapeJson(pwd) << "\",\"autoRefreshed\":" << (autoRefreshed ? "true" : "false")
             << "}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 8b. /api/keys/check & /api/keys/merge - Inspect and merge pasted depot keys
    if (RouteIs(request, "POST /api/keys/check")) {
        std::string text;
        if (!GetBodyStringField(GetRequestBody(request), "text", text) || text.size() > 512 * 1024) {
            return MakeHttpResponse(400, "application/json",
                                    "{\"success\":false,\"message\":\"Missing or oversized text\"}");
        }
        auto parsed = DepotKeyStore::ParseKeyEntries(text);
        return MakeHttpResponse(200, "application/json",
                                SerializeKeyPreviewItems(DepotKeyStore::PreviewKeyEntries(parsed)));
    }

    if (RouteIs(request, "POST /api/keys/merge")) {
        const std::string body = GetRequestBody(request);
        std::string text;
        if (!GetBodyStringField(body, "text", text) || text.size() > 512 * 1024) {
            return MakeHttpResponse(400, "application/json",
                                    "{\"success\":false,\"message\":\"Missing or oversized text\"}");
        }
        const bool overwrite = body.find("\"overwrite\":true") != std::string::npos ||
                               body.find("\"overwrite\": true") != std::string::npos;
        auto parsed = DepotKeyStore::ParseKeyEntries(text);
        auto preview = DepotKeyStore::PreviewKeyEntries(parsed);
        const std::string previewJson = SerializeKeyPreviewItems(preview);

        size_t added = 0, updated = 0;
        std::string errorMsg;
        if (!DepotKeyStore::MergeLocalKeys(parsed, overwrite, &added, &updated, &errorMsg)) {
            std::ostringstream err;
            err << "{\"success\":false,\"message\":\"" << OmniPlatform::Encoding::EscapeJson(errorMsg) << "\"}";
            return MakeHttpResponse(500, "application/json", err.str());
        }
        std::ostringstream json;
        json << "{\"success\":true,\"added\":" << added << ",\"updated\":" << updated
             << ",\"totalKeys\":" << DepotKeyStore::Count() << ",\"preview\":" << previewJson << "}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 9. /api/toggle & /api/delete
    if (RouteIs(request, "POST /api/toggle")) {
        std::string body = GetRequestBody(request);
        bool ok = false;
        if (!body.empty()) {
            std::regex pathRegex("\"filePath\"\\s*:\\s*\"([^\"]+)\"");
            std::regex enableRegex("\"enable\"\\s*:\\s*(true|false)");
            std::smatch mPath, mEnable;
            if (std::regex_search(body, mPath, pathRegex) && std::regex_search(body, mEnable, enableRegex)) {
                std::string path = mPath[1].str();
                bool enable = (mEnable[1].str() == "true");
                ok = ScriptManager::ToggleScript(path, enable);
            }
        }
        return MakeSuccessResponse(ok);
    }

    if (RouteIs(request, "POST /api/delete")) {
        std::string body = GetRequestBody(request);
        bool ok = false;
        if (!body.empty()) {
            std::regex pathRegex("\"filePath\"\\s*:\\s*\"([^\"]+)\"");
            std::smatch mPath;
            if (std::regex_search(body, mPath, pathRegex)) {
                std::string path = mPath[1].str();
                ok = ScriptManager::DeleteScript(path);
            }
        }
        return MakeSuccessResponse(ok);
    }

    // 10. /api/cloud/* - WebDAV Cloud Save Endpoints
    if (RouteIs(request, "GET /api/cloud/config")) {
        auto cfg = ConfigManager::ReadConfig();
        std::ostringstream json;
        json << "{"
             << "\"enabled\":" << (cfg.cloudEnabled ? "true" : "false") << ","
             << "\"serverUrl\":\"" << OmniPlatform::Encoding::EscapeJson(cfg.webdavServerUrl) << "\","
             << "\"username\":\"" << OmniPlatform::Encoding::EscapeJson(cfg.webdavUsername) << "\","
             << "\"password\":\"\","
             << "\"passwordSet\":" << (!cfg.webdavPassword.empty() ? "true" : "false") << ","
             << "\"remoteRoot\":\"" << OmniPlatform::Encoding::EscapeJson(cfg.webdavRemoteRoot) << "\""
             << "}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    if (RouteIs(request, "POST /api/cloud/config")) {
        std::string body = GetRequestBody(request);
        bool ok = false;
        if (!body.empty()) {
            auto cfg = ConfigManager::ReadConfig();

            std::regex enabledRegex("\"enabled\"\\s*:\\s*(true|false)");
            std::regex urlRegex("\"serverUrl\"\\s*:\\s*\"([^\"]*)\"");
            std::regex userRegex("\"username\"\\s*:\\s*\"([^\"]*)\"");
            std::regex passRegex("\"password\"\\s*:\\s*\"([^\"]*)\"");
            std::regex rootRegex("\"remoteRoot\"\\s*:\\s*\"([^\"]*)\"");

            std::smatch m;
            const std::string oldUrl = cfg.webdavServerUrl;
            if (std::regex_search(body, m, enabledRegex))
                cfg.cloudEnabled = (m[1].str() == "true");
            if (std::regex_search(body, m, urlRegex)) {
                std::string newUrl = m[1].str();
                if (!newUrl.empty() && !IsValidWebDavUrl(newUrl)) {
                    return MakeHttpResponse(400, "application/json",
                                            "{\"success\":false,\"message\":\"Invalid WebDAV server URL\"}");
                }
                cfg.webdavServerUrl = newUrl;
            }
            const bool urlChanged = !oldUrl.empty() && cfg.webdavServerUrl != oldUrl;
            if (std::regex_search(body, m, userRegex))
                cfg.webdavUsername = m[1].str();
            if (std::regex_search(body, m, passRegex)) {
                std::string incoming = m[1].str();
                if (incoming != kKeepPasswordMarker) {
                    cfg.webdavPassword = incoming;
                } else if (urlChanged) {
                    cfg.webdavPassword.clear();
                }
            } else if (urlChanged) {
                cfg.webdavPassword.clear();
            }
            if (std::regex_search(body, m, rootRegex))
                cfg.webdavRemoteRoot = m[1].str();

            ok = ConfigManager::SaveConfig(cfg);
        }
        return MakeSuccessResponse(ok);
    }

    if (RouteIs(request, "POST /api/cloud/test")) {
        std::string body = GetRequestBody(request);
        WebDavConfig webdav;
        if (!body.empty()) {
            std::regex urlRegex("\"serverUrl\"\\s*:\\s*\"([^\"]*)\"");
            std::regex userRegex("\"username\"\\s*:\\s*\"([^\"]*)\"");
            std::regex passRegex("\"password\"\\s*:\\s*\"([^\"]*)\"");
            std::regex rootRegex("\"remoteRoot\"\\s*:\\s*\"([^\"]*)\"");
            std::smatch m;
            if (std::regex_search(body, m, urlRegex))
                webdav.serverUrl = m[1].str();
            if (std::regex_search(body, m, userRegex))
                webdav.username = m[1].str();
            if (std::regex_search(body, m, passRegex))
                webdav.password = m[1].str();
            if (std::regex_search(body, m, rootRegex))
                webdav.remoteRootPath = m[1].str();
        }
        if (webdav.serverUrl.empty()) {
            webdav = WebDavConfigFromStore();
        } else if (webdav.password.empty() || webdav.password == kKeepPasswordMarker) {
            // "Saved password, left blank" must test with the stored credential
            // (config-save __OMNI_KEEP__ contract), or the dashboard's Test
            // button always fails for password-protected servers.
            const auto stored = WebDavConfigFromStore();
            if (webdav.serverUrl == stored.serverUrl) {
                if (webdav.password.empty() || webdav.password == kKeepPasswordMarker)
                    webdav.password = stored.password;
                if (webdav.username.empty())
                    webdav.username = stored.username;
            }
        }
        if (!IsValidWebDavUrl(webdav.serverUrl)) {
            return MakeHttpResponse(400, "application/json",
                                    "{\"success\":false,\"statusCode\":0,\"message\":\"Invalid WebDAV server URL\"}");
        }

        auto testResp = WebDavClient::MkCol(webdav, webdav.remoteRootPath);
        bool success = testResp.isSuccess() || testResp.statusCode == 405;
        std::string errMsg = testResp.error.empty() ? ("HTTP " + std::to_string(testResp.statusCode)) : testResp.error;

        std::ostringstream json;
        json << "{\"success\":" << (success ? "true" : "false") << ",\"statusCode\":" << testResp.statusCode
             << ",\"message\":\"" << (success ? "OK" : OmniPlatform::Encoding::EscapeJson(errMsg)) << "\"}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    if (RouteIs(request, "POST /api/cloud/backup")) {
        return HandleCloudOperation(request, CloudSaveManager::BackupAppSaves, "Backup completed",
                                    "No save files found or WebDAV connection failed");
    }

    if (RouteIs(request, "POST /api/cloud/restore")) {
        return HandleCloudOperation(
            request,
            [](uint32_t appId, const WebDavConfig& cfg) { return CloudSaveManager::RestoreAppSaves(appId, cfg); },
            "Restore completed", "No remote backups found or WebDAV connection failed");
    }
    if (RouteIs(request, "GET /api/cloud/status")) {
        const uint32_t appId = GetQueryParamUint32(request, "appid");

        std::ostringstream json;
        if (appId != 0) {
            auto opt = CloudSaveManager::GetSyncStatus(appId);
            if (opt) {
                json << "{"
                     << "\"appId\":" << opt->appId << ","
                     << "\"action\":\"" << OmniPlatform::Encoding::EscapeJson(opt->action) << "\","
                     << "\"status\":\"" << OmniPlatform::Encoding::EscapeJson(opt->status) << "\","
                     << "\"timestamp\":\"" << OmniPlatform::Encoding::EscapeJson(opt->timestamp) << "\","
                     << "\"fileCount\":" << opt->fileCount << ","
                     << "\"totalBytes\":" << opt->totalBytes << ","
                     << "\"message\":\"" << OmniPlatform::Encoding::EscapeJson(opt->message) << "\""
                     << "}";
            } else {
                json << "{\"appId\":" << appId << ",\"status\":\"idle\",\"message\":\"No sync history\"}";
            }
        } else {
            auto all = CloudSaveManager::GetAllSyncStatuses();
            json << "[";
            for (size_t i = 0; i < all.size(); ++i) {
                const auto& s = all[i];
                json << "{"
                     << "\"appId\":" << s.appId << ","
                     << "\"action\":\"" << OmniPlatform::Encoding::EscapeJson(s.action) << "\","
                     << "\"status\":\"" << OmniPlatform::Encoding::EscapeJson(s.status) << "\","
                     << "\"timestamp\":\"" << OmniPlatform::Encoding::EscapeJson(s.timestamp) << "\","
                     << "\"fileCount\":" << s.fileCount << ","
                     << "\"totalBytes\":" << s.totalBytes << ","
                     << "\"message\":\"" << OmniPlatform::Encoding::EscapeJson(s.message) << "\""
                     << "}" << (i + 1 < all.size() ? "," : "");
            }
            json << "]";
        }
        return MakeHttpResponse(200, "application/json", json.str());
    }
    // 15b. /api/autostart - "start daemon at login" registration.
    // The OS entry is the source of truth (HKCU Run / XDG autostart); no
    // config mirror, so deleting the entry by hand is honored.
    if (RouteIs(request, "GET /api/autostart")) {
        std::ostringstream json;
        json << "{\"enabled\":" << (Autostart::IsEnabled() ? "true" : "false") << "}";
        return MakeHttpResponse(200, "application/json", json.str());
    }
    if (RouteIs(request, "POST /api/autostart")) {
        const std::string body = GetRequestBody(request);
        std::smatch m;
        const std::regex enabledRegex("\"enabled\"\\s*:\\s*(true|false)");
        if (body.empty() || !std::regex_search(body, m, enabledRegex)) {
            return MakeHttpResponse(400, "application/json",
                                    "{\"success\":false,\"message\":\"Missing enabled flag\"}");
        }
        const bool enable = m[1].str() == "true";
        // Register the port this dashboard is actually served on, so the
        // login-started daemon answers on the same URL the user bookmarked.
        uint16_t port = WebServer::GetPort();
        if (port == 0)
            port = 8080;
        const bool ok = Autostart::SetEnabled(enable, port);
        std::ostringstream json;
        json << "{\"success\":" << (ok ? "true" : "false")
             << ",\"enabled\":" << (Autostart::IsEnabled() ? "true" : "false") << "}";
        return MakeHttpResponse(ok ? 200 : 500, "application/json", json.str());
    }
    // 16. /api/doctor - System Diagnostics
    if (RouteIs(request, "GET /api/doctor")) {
        auto report = Doctor::RunDiagnostics();
        std::ostringstream json;
        json << "{"
             << "\"overallHealthy\":" << (report.overallHealthy ? "true" : "false") << ","
             << "\"passCount\":" << report.passCount << ","
             << "\"warningCount\":" << report.warningCount << ","
             << "\"errorCount\":" << report.errorCount << ","
             << "\"items\":[";
        for (size_t i = 0; i < report.items.size(); ++i) {
            const auto& item = report.items[i];
            std::string lvl = "pass";
            if (item.level == DiagnosticLevel::Warning)
                lvl = "warning";
            else if (item.level == DiagnosticLevel::Error)
                lvl = "error";
            else if (item.level == DiagnosticLevel::Info)
                lvl = "info";

            json << "{"
                 << "\"category\":\"" << OmniPlatform::Encoding::EscapeJson(item.category) << "\","
                 << "\"name\":\"" << OmniPlatform::Encoding::EscapeJson(item.name) << "\","
                 << "\"level\":\"" << lvl << "\","
                 << "\"message\":\"" << OmniPlatform::Encoding::EscapeJson(item.message) << "\","
                 << "\"recommendation\":\"" << OmniPlatform::Encoding::EscapeJson(item.recommendation) << "\""
                 << "}";
            if (i + 1 < report.items.size())
                json << ",";
        }
        json << "]}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    return MakeHttpResponse(404, "text/plain", "404 Not Found");
}

} // namespace Manager
