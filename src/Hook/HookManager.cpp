#include "HookManager.h"

#include "Hooks_CallBack.h"
#include "Hooks_Decryption.h"
#include "Hooks_IPC.h"
#include "Hooks_Misc.h"
#include "Hooks_NetPacket.h"
#include "Hooks_Package.h"
#include "Hooks_SteamUI.h"

#include <algorithm>
#include <mutex>
#include <spdlog/spdlog.h>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

// Hooks_Manifest has no public header (Install is a cache-directory sweep,
// Uninstall is an intentional no-op); keep its declaration local.
namespace Hooks_Manifest {
void Install();
void Uninstall();
} // namespace Hooks_Manifest

namespace HookManager {

namespace {
std::mutex g_statusMutex;
std::unordered_map<std::string, bool> g_hookStatus;
} // namespace

void SetHookActive(const char* name, bool active) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    g_hookStatus[name] = active;
}

bool IsHookActive(const char* name) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    auto it = g_hookStatus.find(name);
    return it != g_hookStatus.end() && it->second;
}

std::vector<std::pair<std::string, bool>> GetHookStates() {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    std::vector<std::pair<std::string, bool>> states(g_hookStatus.begin(), g_hookStatus.end());
    std::sort(states.begin(), states.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return states;
}

void InstallHooks() {
    OmniPlatform::Detour::BeginTransaction();

    Hooks_CallBack::Install();
    Hooks_Decryption::Install();
    Hooks_IPC::Install();
    Hooks_Manifest::Install();
    Hooks_Misc::Install();
    Hooks_NetPacket::Install();
    Hooks_Package::Install();
    Hooks_SteamUI::Install();
    if (OmniPlatform::Detour::CommitTransaction()) {
        spdlog::info("OmniSteam hooks installed successfully across current platform");
    } else {
        spdlog::error("Failed to commit hook transactions");
    }
}

void UninstallHooks() {
    Hooks_CallBack::Uninstall();
    Hooks_Decryption::Uninstall();
    Hooks_IPC::Uninstall();
    Hooks_Manifest::Uninstall();
    Hooks_Misc::Uninstall();
    Hooks_NetPacket::Uninstall();
    Hooks_Package::Uninstall();
    Hooks_SteamUI::Uninstall();
}

} // namespace HookManager
