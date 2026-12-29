#include "omni_check.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "OmniPlatform/OmniEndpoints.h"

namespace fs = std::filesystem;

namespace {
std::string ResolvePath(const std::string& relativePath) {
    std::vector<std::string> prefixes = {"", "../", "../../", "../../../"};
    for (const auto& p : prefixes) {
        std::string full = p + relativePath;
        if (fs::exists(full))
            return full;
    }
    return "";
}

bool FindFile(const std::string& relativePath) {
    return !ResolvePath(relativePath).empty();
}
} // namespace

void TestPackagingDefinitions() {
    OMNI_CHECK(FindFile("scripts/omnisteam.sh"));
    OMNI_CHECK(FindFile("scripts/install-steamos.sh"));
    std::cout << "[PASS] TestPackagingDefinitions\n";
}

void TestDeckyPluginSchema() {
    std::string pluginPath = ResolvePath("plugins/decky-omnisteam/plugin.json");
    OMNI_CHECK(!pluginPath.empty());
    const std::string content = ReadTestFile(pluginPath);
    OMNI_CHECK(!content.empty());
    OMNI_CHECK(content.find("\"name\": \"OmniSteam\"") != std::string::npos);
    OMNI_CHECK(content.find("\"api_version\": 2") != std::string::npos);
    // The release zip ships dist/index.js (package.json "main"); a source-only
    // package would load nothing in Decky Loader. Pin the real build contract.
    const std::string pkg = ReadTestFile(ResolvePath("plugins/decky-omnisteam/package.json"));
    OMNI_CHECK(pkg.find("\"main\": \"dist/index.js\"") != std::string::npos);
    OMNI_CHECK(pkg.find("rollup -c") != std::string::npos);
    OMNI_CHECK(FindFile("plugins/decky-omnisteam/rollup.config.mjs"));
    // Decky Python backend: browser fetch() is blocked by CEF CORS/Origin, so
    // the frontend must go through serverApi.callPluginMethod into main.py.
    const std::string mainPy = ReadTestFile(ResolvePath("plugins/decky-omnisteam/main.py"));
    OMNI_CHECK(!mainPy.empty());
    OMNI_CHECK(mainPy.find("async def get_scripts") != std::string::npos);
    OMNI_CHECK(mainPy.find("async def unlock_app") != std::string::npos);
    const std::string frontend = ReadTestFile(ResolvePath("plugins/decky-omnisteam/src/index.tsx"));
    OMNI_CHECK(frontend.find("callPluginMethod") != std::string::npos);
    // Pin the no-browser-direct-HTTP contract: zero fetch() in the frontend.
    OMNI_CHECK(frontend.find("fetch(") == std::string::npos);
    // Release zip must ship the Python backend alongside the built bundle.
    const std::string release = ReadTestFile(ResolvePath(".github/workflows/release.yml"));
    OMNI_CHECK(release.find("plugin.json package.json main.py dist") != std::string::npos);
    std::cout << "[PASS] TestDeckyPluginSchema\n";
}

void TestSignatureAssetsIntegrity() {
    OMNI_CHECK(FindFile("signatures/anchor-map-windows.json"));
    OMNI_CHECK(std::string(OmniEndpoints::SignatureDb::kJsDelivrBase).find("@data/signatures") != std::string::npos);
    OMNI_CHECK(std::string(OmniEndpoints::SignatureDb::kRawBase).find("/data/signatures") != std::string::npos);
    const std::string map = ReadTestFile(ResolvePath("signatures/anchor-map-windows.json"));
    // CUserAppInfo vtable slot 0 is a string-keyed getter, not the three-argument
    // CAppInfoCache::GetOrAddAppData. The latter is derived from its VProf name.
    OMNI_CHECK(map.find("GetAppDataFromAppInfo") == std::string::npos);
    std::cout << "[PASS] TestSignatureAssetsIntegrity\n";
}

void TestXInputProxyDefinitions() {
    std::string defPath = ResolvePath("src/Platform/Windows/Proxy/xinput1_4.def");
    OMNI_CHECK(!defPath.empty());
    const std::string content = ReadTestFile(defPath);
    OMNI_CHECK(!content.empty());
    OMNI_CHECK(content.find("XInputGetState @2") != std::string::npos);
    OMNI_CHECK(content.find("XInputSetState @3") != std::string::npos);
    OMNI_CHECK(content.find("XInputOrdinal100 @100 NONAME") != std::string::npos);
    std::cout << "[PASS] TestXInputProxyDefinitions\n";
}

void TestBuildAndLaunchContracts() {
    const std::string cmake = ReadTestFile(ResolvePath("CMakeLists.txt"));
    OMNI_CHECK(cmake.find("cmake/UpdateBuildInfo.cmake") != std::string::npos);
    OMNI_CHECK(cmake.find("add_custom_target(omnisteam_build_info ALL") != std::string::npos);
    OMNI_CHECK(!ReadTestFile(ResolvePath("cmake/UpdateBuildInfo.cmake")).empty());

    const std::string launcher = ReadTestFile(ResolvePath("apps/manager/src/SteamLauncher.cpp"));
    OMNI_CHECK(launcher.find("the dwmapi.dll proxy injects the core automatically") != std::string::npos);
    OMNI_CHECK(launcher.find("the xinput1_4 proxy") == std::string::npos);
    std::cout << "[PASS] TestBuildAndLaunchContracts\n";
}

int main() {
    std::cout << "Running OmniSteam Packaging & Decky Integration Tests...\n";
    TestPackagingDefinitions();
    TestDeckyPluginSchema();
    TestSignatureAssetsIntegrity();
    TestXInputProxyDefinitions();
    TestBuildAndLaunchContracts();
    std::cout << "All Packaging & Integration Tests Passed!\n";
    return 0;
}
