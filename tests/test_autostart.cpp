// Autostart login-item registration contract (ctest: AutostartTests).
// Runs against the file-backed test backend so the real HKCU Run key /
// ~/.config/autostart is never touched. Covers command construction (quoted
// path, non-default port), idempotent removal, refresh-only-if-registered
// semantics and port preservation across a Refresh.
#include "Autostart.h"
#include "omni_check.h"

#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using Manager::Autostart;

namespace {

std::string ReadEntry(const fs::path& dir) {
    return ReadTestFile(dir / "omnisteam-autostart.txt");
}

void TestEnableDisableRoundTrip(const fs::path& backendDir) {
    OMNI_CHECK(!Autostart::IsEnabled());

    // Explicit exe path with spaces: must be quoted; non-default port appended.
    const std::string exe = (backendDir / "with spaces" / "omnisteam.exe").generic_string();
    OMNI_CHECK(Autostart::SetEnabled(true, 9090, exe));
    OMNI_CHECK(Autostart::IsEnabled());
    const std::string entry = ReadEntry(backendDir);
    OMNI_CHECK(entry == "\"" + exe + "\" daemon 9090");

    // Default port is omitted from the command line.
    OMNI_CHECK(Autostart::SetEnabled(true, 8080, exe));
    OMNI_CHECK(ReadEntry(backendDir) == "\"" + exe + "\" daemon");

    // Removal is idempotent.
    OMNI_CHECK(Autostart::SetEnabled(false));
    OMNI_CHECK(!Autostart::IsEnabled());
    OMNI_CHECK(Autostart::SetEnabled(false));
    OMNI_CHECK(!Autostart::IsEnabled());
}

void TestInvalidExecutableRefused(const fs::path& backendDir) {
    // An embedded quote would break out of the quoted Run-key command.
    OMNI_CHECK(!Autostart::SetEnabled(true, 8080, "C:\\evil\"path\\x.exe"));
    OMNI_CHECK(!Autostart::IsEnabled());
    OMNI_CHECK(ReadEntry(backendDir).empty());
}

void TestDefaultExecutableResolves() {
    // Empty exePath resolves the running executable (this test binary).
    OMNI_CHECK(Autostart::SetEnabled(true));
    OMNI_CHECK(Autostart::IsEnabled());
    OMNI_CHECK(Autostart::SetEnabled(false));
}

void TestRefreshNeverCreates(const fs::path& backendDir) {
    OMNI_CHECK(!Autostart::IsEnabled());
    Autostart::Refresh();
    OMNI_CHECK(!Autostart::IsEnabled()); // no implicit registration
    OMNI_CHECK(ReadEntry(backendDir).empty());
}

void TestRefreshPreservesPort(const fs::path& backendDir) {
    // Register a stale executable path with a user-chosen port.
    const std::string staleExe = (backendDir / "old-location" / "omnisteam.exe").generic_string();
    OMNI_CHECK(Autostart::SetEnabled(true, 9090, staleExe));

    // Refresh rewrites the path to the RUNNING executable but keeps the port.
    Autostart::Refresh();
    OMNI_CHECK(Autostart::IsEnabled());
    const std::string refreshed = ReadEntry(backendDir);
    OMNI_CHECK(refreshed.find(staleExe) == std::string::npos);
    OMNI_CHECK(refreshed.find(" daemon 9090") != std::string::npos);
    OMNI_CHECK(refreshed.front() == '"');

    // Default-port registration stays default after refresh.
    OMNI_CHECK(Autostart::SetEnabled(true, 8080, staleExe));
    Autostart::Refresh();
    const std::string defaultPort = ReadEntry(backendDir);
    OMNI_CHECK(defaultPort.find(" daemon 9090") == std::string::npos);
    OMNI_CHECK(defaultPort.rfind(" daemon") == defaultPort.size() - 7);

    OMNI_CHECK(Autostart::SetEnabled(false));
}

} // namespace

int main() {
    try {
        ScopedTempDir sandbox("omni_autostart_test");
        const fs::path backendDir = sandbox.path() / "backend";
        Autostart::SetBackendDirectoryForTests(backendDir.generic_string());

        TestEnableDisableRoundTrip(backendDir);
        TestInvalidExecutableRefused(backendDir);
        TestDefaultExecutableResolves();
        TestRefreshNeverCreates(backendDir);
        TestRefreshPreservesPort(backendDir);
        Autostart::SetBackendDirectoryForTests("");
    } catch (const std::exception& e) {
        // A throwing helper (incl. fs path conversion) is a test failure,
        // never a silent terminate.
        std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", e.what());
        return 1;
    }
    return 0;
}