#pragma once

#include <cstdint>
#include <string>

namespace Manager {

struct LaunchResult {
    bool success = false;
    std::string message;
};

// Launch Steam with platform injection active: Windows uses the deployed
// dwmapi.dll proxy (xinput1_4.dll is opt-in); Linux prepends LD_PRELOAD=<steam>/ubuntu12_64/libomnisteam.so;
// macOS prepends DYLD_INSERT_LIBRARIES=<steam>/libomnisteam.dylib and execs
// steam_osx directly (open -a does not forward env vars). Refuses a second
// instance while Steam is running.
class SteamLauncher {
public:
    static LaunchResult Launch();
    static bool IsSteamRunning(uint32_t* outPid = nullptr);
};

} // namespace Manager