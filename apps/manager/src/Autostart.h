#pragma once

#include <cstdint>
#include <string>

namespace Manager {

// User-level "start daemon at login" registration.
// Windows: HKCU\...\CurrentVersion\Run value "OmniSteamDaemon".
// Linux/macOS: ~/.config/autostart/omnisteam-daemon.desktop.
//
// The OS entry is the single source of truth; nothing is mirrored into
// omnisteam.toml (a stale config bool could re-create an entry the user
// deleted by hand). Refresh() only rewrites an EXISTING entry so a moved
// executable keeps working, and never creates one implicitly.
class Autostart {
public:
    // True when the OS currently holds our entry.
    static bool IsEnabled();

    // Registers/removes the entry for `exePath daemon [port]`. Empty exePath
    // resolves the running executable. Returns false when the executable
    // cannot be resolved or the OS write fails.
    static bool SetEnabled(bool enabled, uint16_t port = 8080, const std::string& exePath = "");

    // Rewrite an existing entry with the current executable path (no-op when
    // not registered). Called on every manager launch.
    static void Refresh();

    // Test seams: redirect the registration backend away from the real
    // HKCU Run key / ~/.config/autostart. Empty restores the native backend.
    // When set, the entry lives in <dir>/omnisteam-autostart.txt (plain text
    // command line; absence = disabled) so suite runs never touch the user's
    // real login items.
    static void SetBackendDirectoryForTests(const std::string& dir);
};

} // namespace Manager