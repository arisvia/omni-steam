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
#include <cctype>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <regex>
#include <set>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <toml++/toml.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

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
    // overflow behaviour differed between 32-bit and 64-bit unsigned long
    // ("-1" passed on Windows, failed on Linux). IDs are never negative.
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

// Raw value of a "?key=value" query parameter (first occurrence, URL-encoded
// as received; callers decode). "" when absent. Stops at '&', space or CRLF.
// Scoped to the request line: searching the whole request let a Referer or
// Cookie header ("...?q=evil") shadow the real query string.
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

// Request body (everything past the header/body CRLF separator). "" when the
// separator is absent, matching every historical handler's guard.
std::string GetRequestBody(const std::string& request) {
    const size_t bodyPos = request.find("\r\n\r\n");
    return bodyPos == std::string::npos ? "" : request.substr(bodyPos + 4);
}

// Prefix route match with a path boundary: "GET /api/status" must not also
// match "/api/statusfoo". The next character after the route must end the
// path (space, '?', or end of request line).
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
        // them the same way through /api/status as through the raw file, so a
        // missing key means "never observed" and must not serialize as "0/0 ok".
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
        for (auto& dlc : details.dlcList) {
            if (dlc.name.rfind("DLC ", 0) == 0) {
                const std::string picsName = SteamApi::GetPicsAppName(dlc.dlcId);
                if (!picsName.empty()) {
                    dlc.name = picsName;
                }
            }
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
            json << "{\"appId\":" << results[i].appId << ",\"name\":\""
                 << OmniPlatform::Encoding::EscapeJson(results[i].name) << "\",\"tinyImage\":\""
                 << OmniPlatform::Encoding::EscapeJson(results[i].tinyImage) << "\"}";
            if (i + 1 < results.size())
                json << ",";
        }
        json << "]";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 7. /api/scripts - Script Listing
    if (RouteIs(request, "GET /api/scripts")) {
        auto scripts = ScriptManager::ListScripts();
        std::ostringstream json;
        json << "[";
        for (size_t i = 0; i < scripts.size(); ++i) {
            json << "{\"fileName\":\"" << OmniPlatform::Encoding::EscapeJson(scripts[i].fileName)
                 << "\",\"fullPath\":\"" << OmniPlatform::Encoding::EscapeJson(scripts[i].fullPath) << "\",\"title\":\""
                 << OmniPlatform::Encoding::EscapeJson(scripts[i].title)
                 << "\",\"primaryAppId\":" << scripts[i].primaryAppId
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
            // "Saved password, left blank" must test with the stored credential,
            // mirroring the config-save __OMNI_KEEP__ contract; otherwise the
            // dashboard's Test button always fails for password-protected servers.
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
    // config-file mirror exists, so deleting the entry by hand is honored.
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
