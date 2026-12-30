// Offline ApiRouter contract tests (ctest: ApiRouterTests).
//
// Scope: security gates (Host/Origin loopback shield, [webui] token), the
// offline route table, numeric appId bounds, cloud-config password semantics
// and HTTP response framing. Routes whose success path touches the network
// (unlock / search / appdetails / cloud test-with-URL) are only exercised on
// their parameter-validation failure branches.
//
// Environment notes:
//  * ConfigManager::GetConfigFilePath() prefers ./omnisteam.toml and
//    ./config/omnisteam.toml over OMNISTEAM_CONFIG_DIR. main() refuses to run
//    when either exists in the cwd (build/) so the temp config dir wins.
//  * ValidateAccessToken caches the token in a function-local static on the
//    FIRST HandleRequest call ever. Therefore the token config must be on disk
//    before the very first request, and every later request carries the token.
//  * ScriptManager's Lua directories do NOT follow OMNISTEAM_CONFIG_DIR (they
//    come from Steam install path / cwd / APPDATA). On a machine with a real
//    Steam install, GET /api/scripts returns real entries; the empty-array
//    contract is pinned via the direct ListScripts(tempDir) API instead.
//  * DepotKeyStore::Count() only reads the in-memory store (no Initialize()
//    call here), so /api/status stays offline.

#include "ApiRouter.h"
#include "Autostart.h"
#include "ConfigManager.h"
#include "DepotKeyStore.h"
#include "ScriptManager.h"
#include "omni_check.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using Manager::ApiRouter;

namespace {

std::string BuildRequest(const std::string& method, const std::string& target, const std::string& host,
                         const std::string& extraHeaders = "", const std::string& body = "") {
    std::string req = method + " " + target + " HTTP/1.1\r\n";
    req += "Host: " + host + "\r\n";
    req += extraHeaders;
    if (!body.empty())
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n";
    req += body;
    return req;
}

std::string TokenHeader() {
    return "X-Omni-Token: sekrit\r\n";
}

// Authorized request against the loopback authority.
std::string Req(const std::string& method, const std::string& target, const std::string& body = "") {
    return BuildRequest(method, target, "127.0.0.1:8080", TokenHeader(), body);
}

int StatusCode(const std::string& response) {
    // "HTTP/1.1 <code> <text>\r\n"
    OMNI_CHECK(response.rfind("HTTP/1.1 ", 0) == 0);
    OMNI_CHECK(response.size() > 12);
    return std::stoi(response.substr(9, 3));
}

std::string ResponseBody(const std::string& response) {
    const size_t sep = response.find("\r\n\r\n");
    OMNI_CHECK(sep != std::string::npos);
    return response.substr(sep + 4);
}

bool HasHeader(const std::string& response, const std::string& line) {
    const size_t sep = response.find("\r\n\r\n");
    OMNI_CHECK(sep != std::string::npos);
    return response.substr(0, sep).find(line) != std::string::npos;
}

void WriteConfig(const fs::path& dir, const std::string& contents) {
    std::ofstream out(dir / "omnisteam.toml", std::ios::trunc);
    OMNI_CHECK(static_cast<bool>(out));
    out << contents;
}

void TestResponseFraming() {
    // Pure serializer: no config access, safe before the token gate is primed.
    const std::string body = "{\"ok\":true}";
    const std::string resp = ApiRouter::MakeHttpResponse(200, "application/json", body);
    OMNI_CHECK(resp.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    OMNI_CHECK(HasHeader(resp, "Content-Type: application/json; charset=utf-8"));
    OMNI_CHECK(HasHeader(resp, "Content-Length: " + std::to_string(body.size())));
    OMNI_CHECK(HasHeader(resp, "Cache-Control: no-store"));
    OMNI_CHECK(HasHeader(resp, "Connection: close"));
    OMNI_CHECK(ResponseBody(resp) == body);

    // Content-Length must count bytes, not characters (UTF-8 body).
    const std::string utf8Body = "\xE4\xB8\xAD\xE6\x96\x87"; // 6 bytes, 2 chars
    const std::string utf8Resp = ApiRouter::MakeHttpResponse(200, "text/plain", utf8Body);
    OMNI_CHECK(HasHeader(utf8Resp, "Content-Length: 6"));

    OMNI_CHECK(ApiRouter::MakeHttpResponse(404, "text/plain", "x").rfind("HTTP/1.1 404 Not Found", 0) == 0);
    OMNI_CHECK(ApiRouter::MakeHttpResponse(413, "text/plain", "x").rfind("HTTP/1.1 413 Payload Too Large", 0) == 0);
    OMNI_CHECK(ApiRouter::MakeHttpResponse(500, "text/plain", "x").rfind("HTTP/1.1 500 Internal Server Error", 0) == 0);
    std::cout << "[PASS] TestResponseFraming\n";
}

void TestTokenGate() {
    // FIRST HandleRequest calls in this process: the static token is latched
    // here from the config main() wrote ([webui] token = "sekrit").
    const std::string noToken = BuildRequest("GET", "/api/scripts", "127.0.0.1:8080");
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(noToken)) == 401);

    const std::string wrongToken = BuildRequest("GET", "/api/scripts", "127.0.0.1:8080", "X-Omni-Token: wrong\r\n");
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(wrongToken)) == 401);

    // Case-insensitive header name, exact-match value.
    const std::string lowerName = BuildRequest("GET", "/api/scripts", "127.0.0.1:8080", "x-omni-token: sekrit\r\n");
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(lowerName)) == 200);

    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("GET", "/api/scripts"))) == 200);
    std::cout << "[PASS] TestTokenGate\n";
}

void TestOriginGate() {
    // DNS-rebinding shield: non-loopback Host is rejected even with the token.
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(BuildRequest("GET", "/api/scripts", "evil.com", TokenHeader()))) ==
               403);
    // Prefix-confusion attack: 127.0.0.1.evil.com must NOT pass as loopback.
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(
                   BuildRequest("GET", "/api/scripts", "127.0.0.1.evil.com", TokenHeader()))) == 403);

    // Browser CSRF shield: a POST carrying a non-loopback Origin is rejected.
    // This is exactly the shape a Decky/Steam-overlay browser page would send
    // (Origin: https://steamloopback.host); pin it as blocked.
    const std::string deckyPost =
        BuildRequest("POST", "/api/unlock", "127.0.0.1:8080", TokenHeader() + "Origin: https://steamloopback.host\r\n",
                     "{\"appId\":440}");
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(deckyPost)) == 403);

    // Gate ordering: Host check runs before the token check (403, not 401).
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(BuildRequest("GET", "/", "evil.com"))) == 403);

    // Allowed loopback authorities.
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(
                   BuildRequest("GET", "/api/scripts", "127.0.0.1:8080", TokenHeader()))) == 200);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(
                   BuildRequest("GET", "/api/scripts", "localhost:8080", TokenHeader()))) == 200);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(BuildRequest("GET", "/api/scripts", "[::1]:8080", TokenHeader()))) ==
               200);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(BuildRequest("GET", "/api/scripts", "127.0.0.1", TokenHeader()))) ==
               200);

    // Loopback Origin on POST passes the gate (400 here is the appId check,
    // proving the request reached the route handler).
    const std::string localOriginPost =
        BuildRequest("POST", "/api/unlock", "127.0.0.1:8080", TokenHeader() + "Origin: http://localhost:8080\r\n", "");
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(localOriginPost)) == 400);

    // GET requests are not Origin-checked (only state-changing methods are).
    const std::string getWithForeignOrigin =
        BuildRequest("GET", "/api/scripts", "127.0.0.1:8080", TokenHeader() + "Origin: https://evil.com\r\n");
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(getWithForeignOrigin)) == 200);
    std::cout << "[PASS] TestOriginGate\n";
}

void TestStaticRoot() {
    const std::string resp = ApiRouter::HandleRequest(Req("GET", "/"));
    OMNI_CHECK(StatusCode(resp) == 200);
    OMNI_CHECK(HasHeader(resp, "Content-Type: text/html"));
    OMNI_CHECK(ResponseBody(resp).find("<!DOCTYPE html>") != std::string::npos);

    const std::string index = ApiRouter::HandleRequest(Req("GET", "/index.html"));
    OMNI_CHECK(StatusCode(index) == 200);
    OMNI_CHECK(HasHeader(index, "Content-Type: text/html"));

    // Settings panel contract: the autostart/cloud toggles and their handlers
    // ship in the dashboard, wired to the real API routes (bilingual keys).
    const std::string html = ResponseBody(resp);
    OMNI_CHECK(html.find("id=\"settingsModal\"") != std::string::npos);
    OMNI_CHECK(html.find("id=\"autostartEnabled\"") != std::string::npos);
    OMNI_CHECK(html.find("toggleAutostart") != std::string::npos);
    OMNI_CHECK(html.find("toggleCloudSync") != std::string::npos);
    OMNI_CHECK(html.find("/api/autostart") != std::string::npos);
    OMNI_CHECK(html.find("autostartEnable:") != std::string::npos);
    OMNI_CHECK(html.find("openSettingsModal") != std::string::npos);
    std::cout << "[PASS] TestStaticRoot\n";
}

void TestStatusRoute() {
    // Offline by construction: IsSteamRunning enumerates local processes,
    // CoreInstaller::GetStatus reads local files, DepotKeyStore::Count reads
    // the (uninitialized => empty) in-memory store.
    const std::string resp = ApiRouter::HandleRequest(Req("GET", "/api/status"));
    OMNI_CHECK(StatusCode(resp) == 200);
    OMNI_CHECK(HasHeader(resp, "Content-Type: application/json"));
    const std::string body = ResponseBody(resp);
    OMNI_CHECK(body.find("\"steamRunning\":") != std::string::npos);
    OMNI_CHECK(body.find("\"depotKeysCount\":") != std::string::npos);
    OMNI_CHECK(body.find("\"core\":{") != std::string::npos);
    OMNI_CHECK(Manager::DepotKeyStore::Count() == 0); // never initialized in this process
    OMNI_CHECK(body.find("\"depotKeysCount\":0") != std::string::npos);
    std::cout << "[PASS] TestStatusRoute\n";
}

void TestScriptsRoute(const fs::path& tempRoot) {
    const std::string resp = ApiRouter::HandleRequest(Req("GET", "/api/scripts"));
    OMNI_CHECK(StatusCode(resp) == 200);
    OMNI_CHECK(HasHeader(resp, "Content-Type: application/json"));
    const std::string body = ResponseBody(resp);
    OMNI_CHECK(!body.empty() && body.front() == '[' && body.back() == ']');

    // ScriptManager directories come from the Steam install / cwd / APPDATA,
    // NOT from OMNISTEAM_CONFIG_DIR, so on a dev machine with a real Steam
    // install this list may be non-empty. Pin the empty-directory => []
    // contract through the direct API on a directory we control.
    const fs::path emptyLua = tempRoot / "lua_empty";
    fs::create_directories(emptyLua);
    OMNI_CHECK(Manager::ScriptManager::ListScripts(emptyLua.generic_string()).empty());
    if (Manager::ScriptManager::ListScripts().empty()) {
        OMNI_CHECK(body == "[]"); // no Steam scripts on this machine: exact []
    }
    std::cout << "[PASS] TestScriptsRoute\n";
}

void TestUnlockValidation() {
    // Only the appId-validation (400) branches: any accepted appId would hit
    // SteamApi over the network, which this offline suite must not do.
    const char* badBodies[] = {
        "",                        // empty body
        "{}",                      // missing appId
        "{\"appId\":0}",           // zero
        "{\"appId\":4294967296}",  // 2^32 overflow
        "{\"appId\":99999999999}", // >10 digits (ParseUint32Safe length gate)
        "{\"appId\":-1}",          // sign: \d+ never matches a leading '-'
        "{\"appId\":\"440\"}",     // string, not number
        "{\"appId\":   }",         // whitespace-only value: no digits
    };
    // Only strictly-rejected bodies belong here. Bodies like {"appId":440x}
    // or {"appId": 42 } DO regex-match a valid number and would enter the
    // networked success path - never send them from this offline suite.
    for (const char* badBody : badBodies) {
        const std::string resp = ApiRouter::HandleRequest(Req("POST", "/api/unlock", badBody));
        OMNI_CHECK(StatusCode(resp) == 400);
        OMNI_CHECK(ResponseBody(resp).find("\"success\":false") != std::string::npos);
        OMNI_CHECK(ResponseBody(resp).find("Missing or invalid appId") != std::string::npos);
    }
    std::cout << "[PASS] TestUnlockValidation\n";
}

void TestToggleDeleteGuards(const fs::path& tempRoot) {
    // Malformed body: no filePath/enable pair => success:false.
    const std::string badToggle = ApiRouter::HandleRequest(Req("POST", "/api/toggle", "not json at all"));
    OMNI_CHECK(StatusCode(badToggle) == 200);
    OMNI_CHECK(ResponseBody(badToggle) == "{\"success\":false}");

    // Path traversal: canonicalizes outside every managed Lua root, so the
    // ScriptManager whitelist must reject it regardless of file existence.
    const std::string traversal =
        ApiRouter::HandleRequest(Req("POST", "/api/delete", "{\"filePath\":\"../../etc/passwd\"}"));
    OMNI_CHECK(StatusCode(traversal) == 200);
    OMNI_CHECK(ResponseBody(traversal) == "{\"success\":false}");

    const std::string traversalToggle =
        ApiRouter::HandleRequest(Req("POST", "/api/toggle", "{\"filePath\":\"../../etc/passwd\",\"enable\":true}"));
    OMNI_CHECK(ResponseBody(traversalToggle) == "{\"success\":false}");

    // A real file that lives outside the managed roots is still rejected.
    const fs::path outside = tempRoot / "outside.lua";
    {
        std::ofstream out(outside);
        out << "-- outside\n";
    }
    const std::string outsideDelete =
        ApiRouter::HandleRequest(Req("POST", "/api/delete", "{\"filePath\":\"" + outside.generic_string() + "\"}"));
    OMNI_CHECK(ResponseBody(outsideDelete) == "{\"success\":false}");
    OMNI_CHECK(fs::exists(outside)); // whitelist rejected before any removal

    // Nonexistent path => false (safe on every machine layout).
    const std::string missing = ApiRouter::HandleRequest(
        Req("POST", "/api/toggle", "{\"filePath\":\"Z:/no/such/dir/omni_missing.lua\",\"enable\":false}"));
    OMNI_CHECK(ResponseBody(missing) == "{\"success\":false}");
    std::cout << "[PASS] TestToggleDeleteGuards\n";
}

void TestCloudConfig(const fs::path& configDir) {
    // No body and no stored URL: validation fails before any network I/O.
    const std::string noStore = ApiRouter::HandleRequest(Req("POST", "/api/cloud/test", ""));
    OMNI_CHECK(StatusCode(noStore) == 400);
    OMNI_CHECK(ResponseBody(noStore).find("Invalid WebDAV server URL") != std::string::npos);

    // Fresh config: passwordSet present, password always serialized empty.
    const std::string initial = ApiRouter::HandleRequest(Req("GET", "/api/cloud/config"));
    OMNI_CHECK(StatusCode(initial) == 200);
    OMNI_CHECK(ResponseBody(initial).find("\"passwordSet\":false") != std::string::npos);
    OMNI_CHECK(ResponseBody(initial).find("\"password\":\"\"") != std::string::npos);

    // Scheme validation: ftp:// is not WebDAV.
    const std::string badUrl =
        ApiRouter::HandleRequest(Req("POST", "/api/cloud/config", "{\"serverUrl\":\"ftp://x\"}"));
    OMNI_CHECK(StatusCode(badUrl) == 400);
    OMNI_CHECK(ResponseBody(badUrl).find("Invalid WebDAV server URL") != std::string::npos);

    // Store a real password.
    const std::string save = ApiRouter::HandleRequest(
        Req("POST", "/api/cloud/config",
            "{\"enabled\":true,\"serverUrl\":\"https://dav.example.com/a\",\"username\":\"u1\","
            "\"password\":\"realpw\",\"remoteRoot\":\"RootA\"}"));
    OMNI_CHECK(StatusCode(save) == 200);
    OMNI_CHECK(ResponseBody(save) == "{\"success\":true}");

    const std::string toml1 = ReadTestFile(configDir / "omnisteam.toml");
    OMNI_CHECK(toml1.find("webdav_password = \"realpw\"") != std::string::npos);

    // Read-back never leaks the password, only the passwordSet flag.
    const std::string afterSave = ApiRouter::HandleRequest(Req("GET", "/api/cloud/config"));
    OMNI_CHECK(ResponseBody(afterSave).find("\"passwordSet\":true") != std::string::npos);
    OMNI_CHECK(ResponseBody(afterSave).find("\"password\":\"\"") != std::string::npos);
    OMNI_CHECK(ResponseBody(afterSave).find("realpw") == std::string::npos);

    // __OMNI_KEEP__ with an unchanged serverUrl keeps the stored password.
    const std::string keep = ApiRouter::HandleRequest(
        Req("POST", "/api/cloud/config",
            "{\"serverUrl\":\"https://dav.example.com/a\",\"username\":\"u2\",\"password\":\"__OMNI_KEEP__\"}"));
    OMNI_CHECK(ResponseBody(keep) == "{\"success\":true}");
    const std::string toml2 = ReadTestFile(configDir / "omnisteam.toml");
    OMNI_CHECK(toml2.find("webdav_password = \"realpw\"") != std::string::npos);
    OMNI_CHECK(toml2.find("webdav_username = \"u2\"") != std::string::npos);
    OMNI_CHECK(toml2.find("__OMNI_KEEP__") == std::string::npos); // marker never persisted

    // Changing the serverUrl while sending __OMNI_KEEP__ clears the password
    // (credentials must not silently follow to a different server).
    const std::string move = ApiRouter::HandleRequest(Req(
        "POST", "/api/cloud/config", "{\"serverUrl\":\"https://dav.example.com/b\",\"password\":\"__OMNI_KEEP__\"}"));
    OMNI_CHECK(ResponseBody(move) == "{\"success\":true}");
    const std::string toml3 = ReadTestFile(configDir / "omnisteam.toml");
    OMNI_CHECK(toml3.find("webdav_password = \"\"") != std::string::npos);
    const std::string afterMove = ApiRouter::HandleRequest(Req("GET", "/api/cloud/config"));
    OMNI_CHECK(ResponseBody(afterMove).find("\"passwordSet\":false") != std::string::npos);

    // Empty body => nothing saved => success:false (no config write).
    const std::string emptyPost = ApiRouter::HandleRequest(Req("POST", "/api/cloud/config", ""));
    OMNI_CHECK(ResponseBody(emptyPost) == "{\"success\":false}");
    std::cout << "[PASS] TestCloudConfig\n";
}

void TestCloudTestValidation() {
    // Invalid-scheme branch with an explicit body URL: validation fails
    // before any network I/O regardless of what the config store holds.
    // (The no-body/no-stored-URL 400 branch is covered in TestCloudConfig,
    // which runs while the store is still empty.)
    const std::string badScheme =
        ApiRouter::HandleRequest(Req("POST", "/api/cloud/test", "{\"serverUrl\":\"ftp://x\"}"));
    OMNI_CHECK(StatusCode(badScheme) == 400);
    OMNI_CHECK(ResponseBody(badScheme).find("Invalid WebDAV server URL") != std::string::npos);

    std::cout << "[PASS] TestCloudTestValidation\n";
}

void TestAutostartRoute(const fs::path& tempRoot) {
    // Redirect the registration backend so the suite never touches the real
    // HKCU Run key / ~/.config/autostart.
    const fs::path backendDir = tempRoot / "autostart-backend";
    Manager::Autostart::SetBackendDirectoryForTests(backendDir.generic_string());

    // Fresh backend: disabled.
    const std::string initial = ApiRouter::HandleRequest(Req("GET", "/api/autostart"));
    OMNI_CHECK(StatusCode(initial) == 200);
    OMNI_CHECK(ResponseBody(initial) == "{\"enabled\":false}");

    // Missing/invalid body: 400, backend untouched.
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("POST", "/api/autostart", ""))) == 400);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("POST", "/api/autostart", "{}"))) == 400);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("POST", "/api/autostart", "{\"enabled\":\"yes\"}"))) == 400);
    OMNI_CHECK(!Manager::Autostart::IsEnabled());

    // Enable: entry written, response reflects the real OS state.
    const std::string on = ApiRouter::HandleRequest(Req("POST", "/api/autostart", "{\"enabled\":true}"));
    OMNI_CHECK(StatusCode(on) == 200);
    OMNI_CHECK(ResponseBody(on) == "{\"success\":true,\"enabled\":true}");
    OMNI_CHECK(Manager::Autostart::IsEnabled());
    const std::string entry = ReadTestFile(backendDir / "omnisteam-autostart.txt");
    OMNI_CHECK(entry.find(" daemon") != std::string::npos);
    OMNI_CHECK(entry.find('"') != std::string::npos); // quoted exe path

    // GET reflects it; disable removes it; disabling twice stays successful.
    OMNI_CHECK(ResponseBody(ApiRouter::HandleRequest(Req("GET", "/api/autostart"))) == "{\"enabled\":true}");
    const std::string off = ApiRouter::HandleRequest(Req("POST", "/api/autostart", "{\"enabled\":false}"));
    OMNI_CHECK(ResponseBody(off) == "{\"success\":true,\"enabled\":false}");
    OMNI_CHECK(!Manager::Autostart::IsEnabled());
    OMNI_CHECK(ResponseBody(ApiRouter::HandleRequest(Req("POST", "/api/autostart", "{\"enabled\":false}"))) ==
               "{\"success\":true,\"enabled\":false}");

    // Route boundary: /api/autostartfoo must 404.
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("GET", "/api/autostartfoo"))) == 404);

    Manager::Autostart::SetBackendDirectoryForTests("");
    std::cout << "[PASS] TestAutostartRoute\n";
}

void TestKeyEndpoints() {
    // Missing text -> 400 on both endpoints (no network / no store needed).
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("POST", "/api/keys/check", "{}"))) == 400);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("POST", "/api/keys/merge", "{}"))) == 400);

    // Valid check request runs offline against in-memory records (escaping newlines in JSON).
    const std::string body =
        "{\"text\":\"999999001: 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\\n\"}";
    const auto res = ApiRouter::HandleRequest(Req("POST", "/api/keys/check", body));
    OMNI_CHECK(StatusCode(res) == 200);
    OMNI_CHECK(ResponseBody(res).find("\"count\":1") != std::string::npos);
    OMNI_CHECK(ResponseBody(res).find("999999001") != std::string::npos);
    OMNI_CHECK(ResponseBody(res).find("\"status\":\"new\"") != std::string::npos);

    // Route boundary guard.
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("POST", "/api/keys/checkx", body))) == 404);

    // Local app-counts batch lookup is offline and returns exact counts per id.
    const auto countsRes = ApiRouter::HandleRequest(Req("POST", "/api/keys/app-counts", "{\"appIds\":[3527290,1]}"));
    OMNI_CHECK(StatusCode(countsRes) == 200);
    OMNI_CHECK(ResponseBody(countsRes).find("\"counts\":{") != std::string::npos);
    OMNI_CHECK(ResponseBody(countsRes).find("\"3527290\":") != std::string::npos);
    std::cout << "[PASS] TestKeyEndpoints\n";
}

void TestUnknownRoutes() {
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("GET", "/api/nope"))) == 404);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("POST", "/api/nope", "{}"))) == 404);

    // Audit G10 fixed: RouteIs enforces a path boundary, so "/api/statusfoo"
    // no longer shadows "/api/status".
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("GET", "/api/statusfoo"))) == 404);
    OMNI_CHECK(StatusCode(ApiRouter::HandleRequest(Req("GET", "/api/scriptsx"))) == 404);
    std::cout << "[PASS] TestUnknownRoutes\n";
}

} // namespace

int main() {
    try {
        // Guard the cwd-priority config lookup before touching anything.
        if (fs::exists("omnisteam.toml") || fs::exists("config/omnisteam.toml")) {
            std::fprintf(stderr, "[FAIL] cwd contains omnisteam.toml (or config/omnisteam.toml); "
                                 "it would shadow OMNISTEAM_CONFIG_DIR. Remove it from the test cwd.\n");
            return 1;
        }

        ScopedTempDir tempRoot("test_omnisteam_api_router");
        ScopedEnv configEnv("OMNISTEAM_CONFIG_DIR", tempRoot.path().generic_string());
        ScopedEnv cacheEnv("OMNISTEAM_CACHE_DIR", (tempRoot.path() / "cache").generic_string());
        const fs::path configDir = tempRoot.path();

        // The token is latched by a function-local static on the first
        // HandleRequest call, so it MUST be on disk before any request is routed.
        WriteConfig(configDir, "[webui]\ntoken = \"sekrit\"\n");

        TestResponseFraming();
        TestTokenGate();
        TestOriginGate();
        TestStaticRoot();
        TestStatusRoute();
        TestScriptsRoute(tempRoot.path());
        TestUnlockValidation();
        TestToggleDeleteGuards(tempRoot.path());
        TestCloudConfig(configDir);
        TestCloudTestValidation();
        TestAutostartRoute(tempRoot.path());
        TestKeyEndpoints();
        TestUnknownRoutes();
    } catch (const std::exception& e) {
        // A throwing helper (incl. fs path conversion) is a test failure,
        // never a silent terminate.
        std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", e.what());
        return 1;
    }

    std::cout << "All ApiRouter tests passed.\n";
    return 0;
}