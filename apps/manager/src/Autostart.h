#pragma once

#include <cstdint>
#include <string>

namespace Manager {

// User-level "start daemon at login" registration.
// Windows: HKCU\...\CurrentVersion\Run value "OmniSteamDaemon".
// Linux/macOS: ~/.config/autostart/omnisteam-daemon.desktop.
// The OS entry is the single source of truth - no omnisteam.toml mirror (a
// stale config bool could re-create an entry the user deleted by hand).
// Refresh() only rewrites an EXISTING entry (moved executable keeps working),
// never creates one implicitly.
class Autostart {
public:
    // True when the OS currently holds our entry.
    static bool IsEnabled();

    // Register/remove the entry for `exePath daemon [port]`; empty exePath
    // resolves the running executable. False when unresolvable or OS write fails.
    static bool SetEnabled(bool enabled, uint16_t port = 8080, const std::string& exePath = "");

    // Rewrite an existing entry with the current executable path (no-op when
    // not registered). Called on every manager launch.
    static void Refresh();

    // Test seams: redirect the backend away from the real HKCU Run key /
    // ~/.config/autostart (empty restores native). The entry then lives in
    // <dir>/omnisteam-autostart.txt (plain command line; absence = disabled),
    // so suite runs never touch the user's real login items.
    static void SetBackendDirectoryForTests(const std::string& dir);
};

} // namespace Manager