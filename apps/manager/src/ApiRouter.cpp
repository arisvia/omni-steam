#include "ApiRouter.h"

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

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <regex>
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
#if defined(OMNI_PLATFORM_WINDOWS)
    auto pids = OmniPlatform::Process::FindProcessIdsByName("steam.exe");
#elif defined(OMNI_PLATFORM_MACOS)
    // The macOS host binary is steam_osx; the core's IsSteamHostProcess
    // accepts the same name, so probing only "steam" reported a false offline.
    auto pids = OmniPlatform::Process::FindProcessIdsByName("steam_osx");
    if (pids.empty())
        pids = OmniPlatform::Process::FindProcessIdsByName("steam");
#else
    auto pids = OmniPlatform::Process::FindProcessIdsByName("steam");
#endif
    if (pids.empty())
        return false;
    if (outPid)
        *outPid = pids.front();
    return true;
}

std::string MakeHttpResponse(int statusCode, const std::string& contentType, const std::string& body) {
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

bool ParseUint32Safe(const std::string& text, uint32_t& out) {
    if (text.empty())
        return false;
    try {
        unsigned long value = std::stoul(text);
        if (value > 0xFFFFFFFFul)
            return false;
        out = static_cast<uint32_t>(value);
        return true;
    } catch (...) {
        return false;
    }
}

constexpr const char* kKeepPasswordMarker = "__OMNI_KEEP__";

std::string ToLowerCopy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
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
    if (request.rfind("GET / ", 0) == 0 || request.rfind("GET /index.html", 0) == 0) {
        return MakeHttpResponse(200, "text/html", StaticAssets::GetIndexHtml());
    }

    // 2. /api/status - Live System & Hook States
    if (request.rfind("GET /api/status", 0) == 0) {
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
    if (request.rfind("GET /api/appdetails?", 0) == 0) {
        size_t idPos = request.find("appId=");
        uint32_t appId = 0;
        if (idPos != std::string::npos) {
            size_t endPos = request.find_first_of(" &\r\n", idPos);
            std::string idStr = request.substr(idPos + 6, endPos - (idPos + 6));
            try {
                appId = static_cast<uint32_t>(std::stoul(idStr));
            } catch (...) {
            }
        }

        auto details = SteamApi::GetAppDetails(appId);
        std::ostringstream json;
        json << "{"
             << "\"appId\":" << appId << ","
             << "\"name\":\"" << OmniPlatform::Encoding::EscapeJson(details.name) << "\","
             << "\"type\":\"" << OmniPlatform::Encoding::EscapeJson(details.type) << "\","
             << "\"headerImage\":\"" << OmniPlatform::Encoding::EscapeJson(details.headerImage) << "\","
             << "\"description\":\"" << OmniPlatform::Encoding::EscapeJson(details.description) << "\","
             << "\"dlcList\":[";
        for (size_t i = 0; i < details.dlcList.size(); ++i) {
            json << "{\"dlcId\":" << details.dlcList[i].dlcId << ",\"name\":\""
                 << OmniPlatform::Encoding::EscapeJson(details.dlcList[i].name) << "\"}";
            if (i + 1 < details.dlcList.size())
                json << ",";
        }
        json << "]}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 4. /api/core/install & /api/core/uninstall
    if (request.rfind("POST /api/core/install", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        std::string channel = "release";
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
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

    if (request.rfind("POST /api/core/uninstall", 0) == 0) {
        bool ok = CoreInstaller::UninstallCore();
        return MakeHttpResponse(200, "application/json", ok ? "{\"success\":true}" : "{\"success\":false}");
    }

    // 4b. /api/steam/launch - start Steam with platform injection active
    if (request.rfind("POST /api/steam/launch", 0) == 0) {
        auto res = SteamLauncher::Launch();
        std::ostringstream json;
        json << "{\"success\":" << (res.success ? "true" : "false") << ",\"message\":\""
             << OmniPlatform::Encoding::EscapeJson(res.message) << "\"}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 5. /api/denuvo/upload - Denuvo Tickets
    if (request.rfind("POST /api/denuvo/upload", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        std::string payload = (bodyPos != std::string::npos) ? request.substr(bodyPos + 4) : "";

        std::string filename = "";
        size_t fnPos = request.find("X-Filename:");
        if (fnPos != std::string::npos) {
            size_t fnEnd = request.find("\r\n", fnPos);
            std::string enc = request.substr(fnPos + 11, fnEnd - (fnPos + 11));
            while (!enc.empty() && enc.front() == ' ')
                enc.erase(0, 1);
            filename = OmniPlatform::Encoding::UrlDecode(enc);
        }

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
    if (request.rfind("GET /api/search?", 0) == 0) {
        size_t qPos = request.find("q=");
        std::string q = "";
        if (qPos != std::string::npos) {
            size_t endPos = request.find_first_of(" &\r\n", qPos);
            q = request.substr(qPos + 2, endPos - (qPos + 2));
        }

        std::string cc = "US";
        size_t ccPos = request.find("cc=");
        if (ccPos != std::string::npos) {
            size_t endPos = request.find_first_of(" &\r\n", ccPos);
            std::string rawCc = request.substr(ccPos + 3, endPos - (ccPos + 3));
            if (!rawCc.empty()) {
                cc = rawCc;
            }
        }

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
    if (request.rfind("GET /api/scripts", 0) == 0) {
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
    if (request.rfind("POST /api/unlock", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        uint32_t appId = 0;
        size_t dlcCount = 0;
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
            std::regex idRegex("\"appId\"\\s*:\\s*(\\d+)");
            std::smatch m;
            if (std::regex_search(body, m, idRegex)) {
                uint32_t parsed = 0;
                if (ParseUint32Safe(m[1].str(), parsed)) {
                    appId = parsed;
                    auto details = SteamApi::GetAppDetails(appId);
                    UnlockGameSpec spec;
                    spec.appId = appId;
                    spec.gameName = details.name.empty() ? ("App_" + std::to_string(appId)) : details.name;
                    spec.dlcAppIds = details.dlcAppIds;
                    dlcCount = spec.dlcAppIds.size();

                    // Resolve base depots and DLC-owned depots in one pass.
                    auto officialDepots = SteamApi::GetAppDepots(appId);
                    std::vector<uint32_t> targetDepotIds;
                    for (const auto& d : officialDepots) {
                        if (!d.isShared) {
                            targetDepotIds.push_back(d.depotId);
                        }
                    }
                    auto matchedKeys = DepotKeyStore::FindKeysForUnlock(appId, details.dlcAppIds, targetDepotIds);

                    for (const auto& [depotId, keyHex] : matchedKeys) {
                        if (depotId == appId) {
                            spec.depotKeyHex = keyHex;
                        }
                        spec.depotKeys[depotId] = keyHex;
                    }
                    ScriptManager::SaveGameUnlock(spec);
                }
            }
        }
        std::ostringstream json;
        json << "{\"success\":true,\"appId\":" << appId << ",\"dlcCount\":" << dlcCount << "}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    // 9. /api/toggle & /api/delete
    if (request.rfind("POST /api/toggle", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        bool ok = false;
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
            std::regex pathRegex("\"filePath\"\\s*:\\s*\"([^\"]+)\"");
            std::regex enableRegex("\"enable\"\\s*:\\s*(true|false)");
            std::smatch mPath, mEnable;
            if (std::regex_search(body, mPath, pathRegex) && std::regex_search(body, mEnable, enableRegex)) {
                std::string path = mPath[1].str();
                bool enable = (mEnable[1].str() == "true");
                ok = ScriptManager::ToggleScript(path, enable);
            }
        }
        return MakeHttpResponse(200, "application/json", ok ? "{\"success\":true}" : "{\"success\":false}");
    }

    if (request.rfind("POST /api/delete", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        bool ok = false;
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
            std::regex pathRegex("\"filePath\"\\s*:\\s*\"([^\"]+)\"");
            std::smatch mPath;
            if (std::regex_search(body, mPath, pathRegex)) {
                std::string path = mPath[1].str();
                ok = ScriptManager::DeleteScript(path);
            }
        }
        return MakeHttpResponse(200, "application/json", ok ? "{\"success\":true}" : "{\"success\":false}");
    }

    // 10. /api/cloud/* - WebDAV Cloud Save Endpoints
    if (request.rfind("GET /api/cloud/config", 0) == 0) {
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

    if (request.rfind("POST /api/cloud/config", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        bool ok = false;
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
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
        return MakeHttpResponse(200, "application/json", ok ? "{\"success\":true}" : "{\"success\":false}");
    }

    if (request.rfind("POST /api/cloud/test", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        WebDavConfig webdav;
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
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
            auto cfg = ConfigManager::ReadConfig();
            webdav.serverUrl = cfg.webdavServerUrl;
            webdav.username = cfg.webdavUsername;
            webdav.password = cfg.webdavPassword;
            webdav.remoteRootPath =
                cfg.webdavRemoteRoot.empty() ? OmniEndpoints::CloudSave::kDefaultRemoteRoot : cfg.webdavRemoteRoot;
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

    if (request.rfind("POST /api/cloud/backup", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        uint32_t appId = 0;
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
            std::regex idRegex("\"appId\"\\s*:\\s*(\\d+)");
            std::smatch m;
            if (std::regex_search(body, m, idRegex)) {
                ParseUint32Safe(m[1].str(), appId);
            }
        }
        auto cfg = ConfigManager::ReadConfig();
        WebDavConfig webdav;
        webdav.serverUrl = cfg.webdavServerUrl;
        webdav.username = cfg.webdavUsername;
        webdav.password = cfg.webdavPassword;
        webdav.remoteRootPath =
            cfg.webdavRemoteRoot.empty() ? OmniEndpoints::CloudSave::kDefaultRemoteRoot : cfg.webdavRemoteRoot;
        bool success = CloudSaveManager::BackupAppSaves(appId, webdav);
        std::ostringstream json;
        json << "{\"success\":" << (success ? "true" : "false") << ",\"message\":\""
             << (success ? "Backup completed" : "No save files found or WebDAV connection failed") << "\"}";
        return MakeHttpResponse(200, "application/json", json.str());
    }

    if (request.rfind("POST /api/cloud/restore", 0) == 0) {
        size_t bodyPos = request.find("\r\n\r\n");
        uint32_t appId = 0;
        if (bodyPos != std::string::npos) {
            std::string body = request.substr(bodyPos + 4);
            std::regex idRegex("\"appId\"\\s*:\\s*(\\d+)");
            std::smatch m;
            if (std::regex_search(body, m, idRegex)) {
                ParseUint32Safe(m[1].str(), appId);
            }
        }
        auto cfg = ConfigManager::ReadConfig();
        WebDavConfig webdav;
        webdav.serverUrl = cfg.webdavServerUrl;
        webdav.username = cfg.webdavUsername;
        webdav.password = cfg.webdavPassword;
        webdav.remoteRootPath =
            cfg.webdavRemoteRoot.empty() ? OmniEndpoints::CloudSave::kDefaultRemoteRoot : cfg.webdavRemoteRoot;
        bool success = CloudSaveManager::RestoreAppSaves(appId, webdav);
        std::ostringstream json;
        json << "{\"success\":" << (success ? "true" : "false") << ",\"message\":\""
             << (success ? "Restore completed" : "No remote backups found or WebDAV connection failed") << "\"}";
        return MakeHttpResponse(200, "application/json", json.str());
    }
    if (request.rfind("GET /api/cloud/status", 0) == 0) {
        size_t qPos = request.find("appid=");
        uint32_t appId = 0;
        if (qPos != std::string::npos) {
            size_t endPos = request.find_first_of(" &\r\n", qPos);
            std::string idStr = request.substr(qPos + 6, endPos - (qPos + 6));
            ParseUint32Safe(idStr, appId);
        }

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
    // 16. /api/doctor - System Diagnostics
    if (request.rfind("GET /api/doctor", 0) == 0) {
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
