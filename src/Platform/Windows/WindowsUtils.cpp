#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bcrypt.h>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <winhttp.h>

#include "OmniPlatform/OmniPlatform.h"

namespace fs = std::filesystem;

namespace OmniPlatform {

static std::atomic<bool> g_httpAllowInsecureTls{false};
static std::atomic<bool> g_watchRunning{false};

// One watch generation: the detached thread cannot be joined; `cancel` lets it
// exit on its own, `closed` lets StopWatch wait for real handle release instead
// of guessing with a fixed sleep.
struct WatchState {
    std::atomic<bool> cancel{false};
    std::atomic<bool> closed{false};
};
static std::shared_ptr<WatchState> g_watchState;

// StopWatch wait budget, same derivation on all three backends: worst case is
// one wait-period (wake, re-check cancel, break) plus the handle close. Twice
// the period covers that; 500ms is slack for a scheduler stall or slow close.
constexpr auto kStopWaitBudget = std::chrono::milliseconds(2 * 200 + 500);

void Http::SetAllowInsecureTls(bool allowed) {
    g_httpAllowInsecureTls.store(allowed, std::memory_order_relaxed);
}

bool Http::IsInsecureTlsAllowed() {
    return g_httpAllowInsecureTls.load(std::memory_order_relaxed);
}

namespace {
// Mirrors the libcurl allow-list on Posix (CURLOPT_PROTOCOLS /
// CURLOPT_REDIR_PROTOCOLS): a poisoned config must not make WinHTTP fetch a
// non-HTTP scheme.
bool IsSupportedHttpScheme(INTERNET_SCHEME scheme) {
    return scheme == INTERNET_SCHEME_HTTP || scheme == INTERNET_SCHEME_HTTPS;
}

// The opt-in chain-validation bypass must apply to POST too, or self-signed
// WebAPI endpoints work for manifest lookups and fail on submissions.
void ApplyTlsVerification(HINTERNET hRequest, INTERNET_SCHEME scheme) {
    if (scheme != INTERNET_SCHEME_HTTPS || !Http::IsInsecureTlsAllowed()) {
        return;
    }
    DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                     SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
}
} // namespace

bool DirectoryWatch::StartWatch(const std::vector<std::string>& directories, const Callback& onChange) {
    if (directories.empty() || !onChange || g_watchRunning.load())
        return false;

    // Register on the CALLER's thread: a watch immediately followed by an edit
    // must not lose it to thread startup latency, and failed registration must
    // return false. Handles stay aligned with the directories that actually
    // registered, so the wait index maps back to the right root.
    std::vector<HANDLE> changeHandles;
    std::vector<std::string> watchedDirs;
    for (const auto& dir : directories) {
        if (fs::exists(dir)) {
            std::wstring wDir = Encoding::Utf8ToWide(dir);
            HANDLE hChange = FindFirstChangeNotificationW(wDir.c_str(), TRUE,
                                                          FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
            if (hChange != INVALID_HANDLE_VALUE) {
                changeHandles.push_back(hChange);
                watchedDirs.push_back(dir);
            }
        }
    }
    if (changeHandles.empty()) {
        return false;
    }

    // Two flags: g_watchRunning is the shared "armed" contract StartWatch
    // checks; `cancel` is per-generation. The detached thread blocks up to
    // 200ms in WaitForMultipleObjects and must not read the shared flag - a new
    // StartWatch could set it true again, leaving the old thread running
    // forever alongside the new watcher, double-firing onChange.
    auto state = std::make_shared<WatchState>();
    state->cancel.store(false);
    g_watchState = state;
    g_watchRunning.store(true);
    std::thread([watchedDirs, onChange, changeHandles, state]() {
        while (!state->cancel.load()) {
            DWORD waitStatus =
                WaitForMultipleObjects(static_cast<DWORD>(changeHandles.size()), changeHandles.data(), FALSE, 200);
            // Re-check after the wait: an event queued before StopWatch would
            // otherwise dispatch to a callback whose captures the caller has
            // already torn down.
            if (state->cancel.load()) {
                break;
            }
            if (waitStatus >= WAIT_OBJECT_0 && waitStatus < WAIT_OBJECT_0 + changeHandles.size()) {
                size_t idx = waitStatus - WAIT_OBJECT_0;
                // Re-scan recursively: LuaConfig parses subdirectories too.
                try {
                    for (const auto& entry : fs::recursive_directory_iterator(watchedDirs[idx])) {
                        if (entry.is_regular_file()) {
                            onChange(entry.path().generic_string(), false);
                        }
                    }
                } catch (...) {
                }
                FindNextChangeNotification(changeHandles[idx]);
            }
        }

        for (HANDLE h : changeHandles) {
            FindCloseChangeNotification(h);
        }
        // Publish `closed` only after the handles are released: a caller
        // removing the directory right after StopWatch must not race an open
        // notification handle (that corrupted the heap).
        state->closed.store(true);
        // ponytail: teardown leaves the detached watcher to the OS; add a
        // controlled shutdown hook if DLL hot-unload is ever required.
    }).detach();
    return true;
}

void DirectoryWatch::StopWatch() {
    g_watchRunning.store(false);
    // The detached thread owns the handles: wait for it to close them instead
    // of a fixed sleep - re-arming or deleting the directory meanwhile used to
    // race an open handle.
    std::shared_ptr<WatchState> state = g_watchState;
    if (!state) {
        return;
    }
    state->cancel.store(true);
    // Deadline, not a spin count: Sleep(1) rounds up to the timer resolution
    // (~15.6ms), so "2000 x 1ms" actually waited ~31s on a hung watcher.
    // Budget: the 200ms wait timeout plus the handle-close loop, doubled.
    const auto deadline = std::chrono::steady_clock::now() + kStopWaitBudget;
    while (!state->closed.load() && std::chrono::steady_clock::now() < deadline) {
        Sleep(1);
    }
    if (g_watchState == state) {
        g_watchState.reset();
    }
}

namespace {
// RAII bundle for one WinHTTP request lifecycle (session -> connect -> request).
struct WinHttpHandles {
    HINTERNET session = nullptr;
    HINTERNET connect = nullptr;
    HINTERNET request = nullptr;
    ~WinHttpHandles() {
        if (request)
            WinHttpCloseHandle(request);
        if (connect)
            WinHttpCloseHandle(connect);
        if (session)
            WinHttpCloseHandle(session);
    }
};

// Cracks the URL, opens session/connect/request with the shared proxy,
// timeout and TLS policy. Returns false with res.error set on any failure.
bool OpenWinHttpRequest(const std::string& url, const wchar_t* method, int timeoutMs, const char* userAgent,
                        URL_COMPONENTS& urlComp, std::wstring& hostName, WinHttpHandles& handles, Http::Response& res) {
    const std::wstring wUrl = Encoding::Utf8ToWide(url);
    urlComp = URL_COMPONENTS{};
    urlComp.dwStructSize = sizeof(urlComp);
    urlComp.dwHostNameLength = static_cast<DWORD>(-1);
    urlComp.dwUrlPathLength = static_cast<DWORD>(-1);
    urlComp.dwExtraInfoLength = static_cast<DWORD>(-1);
    urlComp.dwSchemeLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.length()), 0, &urlComp)) {
        res.error = "Invalid URL format (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    if (!IsSupportedHttpScheme(urlComp.nScheme)) {
        res.error = "Unsupported URL scheme (only http and https are allowed)";
        return false;
    }

    hostName.assign(urlComp.lpszHostName, urlComp.dwHostNameLength);
    std::wstring urlPath;
    if (urlComp.dwUrlPathLength > 0 && urlComp.lpszUrlPath) {
        urlPath = std::wstring(urlComp.lpszUrlPath, urlComp.dwUrlPathLength);
    } else {
        urlPath = L"/";
    }
    if (urlComp.dwExtraInfoLength > 0 && urlComp.lpszExtraInfo) {
        urlPath += std::wstring(urlComp.lpszExtraInfo, urlComp.dwExtraInfoLength);
    }

    // Use WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY (4) on Windows 8.1+ to inherit system VPN / proxy settings
    const std::wstring requestAgent =
        Encoding::Utf8ToWide(userAgent ? userAgent : OmniEndpoints::Http::UserAgentForUrl(url));
    handles.session = WinHttpOpen(requestAgent.c_str(), 4 /* WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY */,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!handles.session) {
        handles.session = WinHttpOpen(requestAgent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!handles.session) {
        res.error = "WinHttpOpen failed";
        return false;
    }

    if (timeoutMs > 0) {
        WinHttpSetTimeouts(handles.session, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    }

    DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(handles.session, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols));

    handles.connect = WinHttpConnect(handles.session, hostName.c_str(), urlComp.nPort, 0);
    if (!handles.connect) {
        res.error = "WinHttpConnect failed";
        return false;
    }

    const DWORD flags = (urlComp.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    handles.request = WinHttpOpenRequest(handles.connect, method, urlPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!handles.request) {
        res.error = "WinHttpOpenRequest failed";
        return false;
    }

    // Opt-in only (security.allow_insecure_tls): skipping chain validation lets a MITM
    // tamper with manifest request codes, signature documents and depot keys.
    ApplyTlsVerification(handles.request, urlComp.nScheme);
    return true;
}

// Drains the response body after WinHttpReceiveResponse succeeded.
void ReadWinHttpBody(HINTERNET hRequest, std::string& body) {
    body.clear();
    DWORD dwSize = 0;
    do {
        dwSize = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &dwSize))
            break;
        if (dwSize == 0)
            break;

        std::vector<char> buffer(dwSize);
        DWORD dwDownloaded = 0;
        if (WinHttpReadData(hRequest, buffer.data(), dwSize, &dwDownloaded)) {
            body.append(buffer.data(), dwDownloaded);
        } else {
            break;
        }
    } while (dwSize > 0);
}
} // namespace

Http::Response Http::Get(const std::string& url, int timeoutMs, const char* userAgent,
                         const std::vector<std::string>& extraHeaders) {
    Response res;
    if (url.empty()) {
        res.error = "URL is empty";
        return res;
    }

    std::wstring additionalHeaders;
    for (const auto& h : extraHeaders) {
        additionalHeaders += Encoding::Utf8ToWide(h);
        additionalHeaders += L"\r\n";
    }

    std::string currentUrl = url;
    int maxRedirects = 8;

    while (maxRedirects-- > 0) {
        URL_COMPONENTS urlComp{};
        std::wstring hostName;
        WinHttpHandles handles;
        if (!OpenWinHttpRequest(currentUrl, L"GET", timeoutMs, userAgent, urlComp, hostName, handles, res))
            return res;

        // NEVER auto-follow inside WinHttpReceiveResponse: auto-follow re-sends our
        // additionalHeaders (Cookie/Auth) to the redirect target before our manual
        // cross-host stripping below can run.
        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(handles.request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        BOOL bResults = WinHttpSendRequest(
            handles.request, additionalHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : additionalHeaders.c_str(),
            additionalHeaders.empty() ? 0 : static_cast<DWORD>(additionalHeaders.length()), WINHTTP_NO_REQUEST_DATA, 0,
            0, 0);
        if (bResults) {
            bResults = WinHttpReceiveResponse(handles.request, nullptr);
        }

        if (bResults) {
            DWORD statusCode = 0;
            DWORD size = sizeof(statusCode);
            WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &size, WINHTTP_NO_HEADER_INDEX);
            res.statusCode = static_cast<int>(statusCode);
            if (statusCode < 300 || statusCode >= 400) {
                DWORD idx = 0;
                while (true) {
                    std::vector<wchar_t> buf(2048, 0);
                    DWORD bufBytes = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
                    if (!WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX,
                                             buf.data(), &bufBytes, &idx)) {
                        break;
                    }
                    res.setCookies.push_back(Encoding::WideToUtf8(buf.data()));
                }
            }

            // Handle HTTP Redirects (301, 302, 303, 307, 308) across domains (e.g. GitHub to CDN)
            if (statusCode >= 300 && statusCode < 400) {
                DWORD locSize = 0;
                WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                                    &locSize, WINHTTP_NO_HEADER_INDEX);
                if (locSize > 0) {
                    std::vector<wchar_t> locBuf(locSize / sizeof(wchar_t) + 1);
                    if (WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                            locBuf.data(), &locSize, WINHTTP_NO_HEADER_INDEX)) {
                        std::string nextUrl = Encoding::WideToUtf8(locBuf.data());
                        if (nextUrl.rfind("//", 0) == 0) {
                            std::string scheme = (urlComp.nScheme == INTERNET_SCHEME_HTTPS) ? "https:" : "http:";
                            nextUrl = scheme + nextUrl;
                        } else if (nextUrl.rfind("/", 0) == 0) {
                            std::string scheme = (urlComp.nScheme == INTERNET_SCHEME_HTTPS) ? "https://" : "http://";
                            std::string host = Encoding::WideToUtf8(hostName);
                            nextUrl = scheme + host + nextUrl;
                        } else if (nextUrl.rfind("http://", 0) != 0 && nextUrl.rfind("https://", 0) != 0) {
                            // Relative path reference (RFC 3986): resolve against current directory.
                            std::wstring pathStr(urlComp.lpszUrlPath, urlComp.dwUrlPathLength);
                            const size_t lastSlash = pathStr.find_last_of(L'/');
                            std::string dir = lastSlash == std::wstring::npos
                                                  ? "/"
                                                  : Encoding::WideToUtf8(pathStr.substr(0, lastSlash + 1));
                            std::string scheme = (urlComp.nScheme == INTERNET_SCHEME_HTTPS) ? "https://" : "http://";
                            nextUrl = scheme + Encoding::WideToUtf8(hostName) + dir + nextUrl;
                        }

                        std::wstring wNextUrl = Encoding::Utf8ToWide(nextUrl);
                        URL_COMPONENTS nextComp{};
                        nextComp.dwStructSize = sizeof(nextComp);
                        nextComp.dwHostNameLength = static_cast<DWORD>(-1);
                        nextComp.dwUrlPathLength = static_cast<DWORD>(-1);
                        nextComp.dwExtraInfoLength = static_cast<DWORD>(-1);
                        nextComp.dwSchemeLength = static_cast<DWORD>(-1);
                        if (!WinHttpCrackUrl(wNextUrl.c_str(), static_cast<DWORD>(wNextUrl.length()), 0, &nextComp) ||
                            !IsSupportedHttpScheme(nextComp.nScheme)) {
                            res.statusCode = 0;
                            res.body.clear();
                            res.error = "Unsupported redirect URL scheme (only http and https are allowed)";
                            return res;
                        }
                        if (urlComp.nScheme == INTERNET_SCHEME_HTTPS && nextComp.nScheme != INTERNET_SCHEME_HTTPS) {
                            res.statusCode = 0;
                            res.body.clear();
                            res.error = "Refused HTTPS-to-HTTP redirect downgrade";
                            return res;
                        }

                        // Never forward caller-supplied Cookie/Authorization headers to a different host.
                        std::wstring nextHostLower(nextComp.lpszHostName, nextComp.dwHostNameLength);
                        std::transform(nextHostLower.begin(), nextHostLower.end(), nextHostLower.begin(), ::towlower);
                        if (_wcsicmp(hostName.c_str(), nextHostLower.c_str()) != 0) {
                            additionalHeaders.clear();
                        }

                        currentUrl = nextUrl;
                        continue; // handles released by RAII before the next hop
                    }
                }
            }

            ReadWinHttpBody(handles.request, res.body);
        } else {
            res.error = "WinHttp request failed (error " + std::to_string(GetLastError()) + ")";
        }
        return res;
    }

    res.error = "Too many redirects";
    return res;
}

Http::Response Http::Post(const std::string& url, const std::string& body, const std::string& contentType,
                          int timeoutMs, const char* userAgent) {
    Response res;
    if (url.empty()) {
        res.error = "URL is empty";
        return res;
    }
    // WinHttpSendRequest takes the payload length as DWORD; refuse rather than silently
    // truncating a body whose size does not fit (the Posix backend uses *_LARGE).
    if (body.size() > 0xFFFFFFFFULL) {
        res.error = "POST body exceeds the 4 GiB WinHTTP limit";
        return res;
    }

    URL_COMPONENTS urlComp{};
    std::wstring hostName;
    WinHttpHandles handles;
    if (!OpenWinHttpRequest(url, L"POST", timeoutMs, userAgent, urlComp, hostName, handles, res))
        return res;

    const std::string headerStr = "Content-Type: " + contentType;
    const std::wstring wHeaders = Encoding::Utf8ToWide(headerStr);
    BOOL bResults = WinHttpSendRequest(handles.request, wHeaders.c_str(), static_cast<DWORD>(wHeaders.length()),
                                       const_cast<char*>(body.data()), static_cast<DWORD>(body.length()),
                                       static_cast<DWORD>(body.length()), 0);
    if (bResults) {
        bResults = WinHttpReceiveResponse(handles.request, nullptr);
    }

    if (bResults) {
        DWORD statusCode = 0;
        DWORD size = sizeof(statusCode);
        WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &size, WINHTTP_NO_HEADER_INDEX);
        res.statusCode = static_cast<int>(statusCode);
        ReadWinHttpBody(handles.request, res.body);
    } else {
        res.error = "WinHttp POST failed (error " + std::to_string(GetLastError()) + ")";
    }
    return res;
}

std::string Hash::Sha256(const std::vector<uint8_t>& data) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return "";
    }

    DWORD hashObjectSize = 0, dataLen = 0;
    BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PBYTE>(&hashObjectSize), sizeof(DWORD), &dataLen, 0);
    std::vector<uint8_t> hashObject(hashObjectSize);

    DWORD hashLength = 0;
    BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PBYTE>(&hashLength), sizeof(DWORD), &dataLen, 0);
    std::vector<uint8_t> hash(hashLength);

    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptCreateHash(hAlg, &hHash, hashObject.data(), hashObjectSize, nullptr, 0, 0) == 0) {
        if (!data.empty()) {
            BCryptHashData(hHash, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), 0);
        }
        BCryptFinishHash(hHash, hash.data(), hashLength, 0);
        BCryptDestroyHash(hHash);
    }

    BCryptCloseAlgorithmProvider(hAlg, 0);
    return Encoding::BytesToHex(hash.data(), hash.size());
}

std::string Hash::Sha256File(const std::string& filePath) {
    std::ifstream file(filePath, std::ios::binary);
    if (!file)
        return "";
    std::vector<uint8_t> buffer((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return Sha256(buffer);
}

bool CredentialStore::WriteTicket(uint32_t appId, const std::string& ticketName, const std::string& hexValue) {
    HKEY hKey;
    std::string subKey = "Software\\Valve\\Steam\\Apps\\" + std::to_string(appId);
    if (RegCreateKeyExA(HKEY_CURRENT_USER, subKey.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) ==
        ERROR_SUCCESS) {
        RegSetValueExA(hKey, ticketName.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(hexValue.c_str()),
                       static_cast<DWORD>(hexValue.length() + 1));
        RegCloseKey(hKey);
        return true;
    }
    return false;
}

std::string CredentialStore::ReadTicket(uint32_t appId, const std::string& ticketName) {
    HKEY hKey;
    std::string subKey = "Software\\Valve\\Steam\\Apps\\" + std::to_string(appId);
    if (RegOpenKeyExA(HKEY_CURRENT_USER, subKey.c_str(), 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return "";

    std::string result;
    DWORD bufSize = 0;
    DWORD type = REG_SZ;
    // First query the real value size - app tickets routinely exceed 2 KB and
    // a fixed buffer would silently truncate (and corrupt) the credential.
    if (RegQueryValueExA(hKey, ticketName.c_str(), nullptr, &type, nullptr, &bufSize) == ERROR_SUCCESS && bufSize > 0) {
        std::vector<char> buf(bufSize, '\0');
        if (RegQueryValueExA(hKey, ticketName.c_str(), nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()),
                             &bufSize) == ERROR_SUCCESS) {
            result.assign(buf.data(), strnlen(buf.data(), bufSize));
        }
    }
    RegCloseKey(hKey);
    return result;
}

std::string CredentialStore::GetStoragePath() {
    return "HKCU\\Software\\Valve\\Steam\\Apps";
}

} // namespace OmniPlatform
