#include "Hooks_CallBack.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <spdlog/spdlog.h>
#include <string>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"
#include "OmniPlatform/SteamTypes.h"

#include "Utils/Metadata/PatternLoader.h"
#include "Utils/Security/AntiCheatGuard.h"

#include "Hook/HookMacros.h"

namespace {

struct SyntheticEntry {
    HSteamUser hUser;
    int32_t iCallback;
    std::vector<uint8_t> data;
};

// Synthetic callbacks must ONLY be delivered to the specific Steam UI pipe they
// belong to. Delivering LicensesUpdated (125) to overlay/steamclient pipes caused
// cross-pipe callback mismatches and the m_nEventCount == 0 pipe asserts seen in
// crash dumps. We learn the primary UI pipe from its native SteamServersConnected
// (101) or any native callback carrying a non-zero m_hSteamUser.
std::deque<SyntheticEntry> g_syntheticQueue;
std::mutex g_queueMutex;
HSteamPipe g_primaryPipe = 0;                              // guarded by g_queueMutex
HSteamUser g_primaryUser = 0;                              // guarded by g_queueMutex
std::chrono::steady_clock::time_point g_lastLicensePost{}; // guarded by g_queueMutex

thread_local HSteamPipe t_lastSyntheticPipe = 0; // 0 = last callback on this thread was native

HOOK_FUNC(Steam_BGetCallback, bool, HSteamPipe hSteamPipe, CallbackMsg_t* pCallbackMsg) {
    if (pCallbackMsg) {
        SyntheticEntry entry{};
        bool haveSynthetic = false;
        {
            std::lock_guard<std::mutex> lock(g_queueMutex);
            if (!g_syntheticQueue.empty()) {
                // Only the primary UI pipe (or, before we learn it, never a random pipe)
                // may consume UI-targeted synthetic callbacks.
                if (hSteamPipe == 0 || (g_primaryPipe != 0 && hSteamPipe != g_primaryPipe)) {
                    // Not the target pipe: fall through to native callback handling.
                } else if (g_syntheticQueue.front().hUser == 0 && g_primaryUser == 0 && g_primaryPipe == 0) {
                    // Keep waiting until we know the real UI pipe & user handle.
                } else {
                    entry = std::move(g_syntheticQueue.front());
                    g_syntheticQueue.pop_front();
                    if (entry.hUser == 0)
                        entry.hUser = g_primaryUser;
                    haveSynthetic = true;
                }
            }
        }

        if (haveSynthetic) {
            static thread_local std::vector<uint8_t> s_paramBuffer;
            s_paramBuffer = std::move(entry.data);

            pCallbackMsg->m_hSteamUser = entry.hUser;
            pCallbackMsg->m_iCallback = entry.iCallback;
            pCallbackMsg->m_pubParam = s_paramBuffer.empty() ? nullptr : s_paramBuffer.data();
            pCallbackMsg->m_cubParam = static_cast<int32_t>(s_paramBuffer.size());

            t_lastSyntheticPipe = hSteamPipe;
            return true;
        }
    }

    // Native path: only clear our thread flag AFTER checking native result; a native
    // callback on this pipe must always go to FreeLastCallback.
    const bool result = oSteam_BGetCallback ? oSteam_BGetCallback(hSteamPipe, pCallbackMsg) : false;
    t_lastSyntheticPipe = 0;

    // Learn the primary UI pipe + Steam user from genuine native callbacks.
    if (result && pCallbackMsg && pCallbackMsg->m_hSteamUser != 0) {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        if (pCallbackMsg->m_iCallback == k_iCallback_SteamServersConnected) {
            g_primaryPipe = hSteamPipe;
            g_primaryUser = pCallbackMsg->m_hSteamUser;
        } else if (g_primaryPipe == 0) {
            g_primaryPipe = hSteamPipe;
            g_primaryUser = pCallbackMsg->m_hSteamUser;
        }
    }
    return result;
}

HOOK_FUNC(Steam_FreeLastCallback, void, HSteamPipe hSteamPipe) {
    if (t_lastSyntheticPipe != 0) {
        // Only skip freeing for the exact pipe whose callback was synthetic.
        if (t_lastSyntheticPipe == hSteamPipe) {
            t_lastSyntheticPipe = 0;
            return;
        }
        t_lastSyntheticPipe = 0;
    }
    if (oSteam_FreeLastCallback) {
        oSteam_FreeLastCallback(hSteamPipe);
    }
}

} // namespace

namespace Hooks_CallBack {

void PostSyntheticCallback(HSteamUser hUser, int32_t iCallback, const void* pData, size_t cubData) {
    if (cubData > 4096) {
        spdlog::warn("Hooks_CallBack: Ignoring oversized synthetic callback {} ({} bytes)", iCallback, cubData);
        return;
    }
    SyntheticEntry entry;
    entry.hUser = hUser;
    entry.iCallback = iCallback;
    if (pData && cubData > 0) {
        const auto* bytes = static_cast<const uint8_t*>(pData);
        entry.data.assign(bytes, bytes + cubData);
    }
    std::lock_guard<std::mutex> lock(g_queueMutex);
    // Coalesce duplicate pending callbacks of the same type (e.g. repeated license
    // updates must not stack dozens of identical 125 notifications).
    for (const auto& existing : g_syntheticQueue) {
        if (existing.iCallback == iCallback)
            return;
    }
    if (g_syntheticQueue.size() < 64) {
        g_syntheticQueue.push_back(std::move(entry));
    }
}

void PostLicensesUpdated(HSteamUser hUser) {
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        const auto now = std::chrono::steady_clock::now();
        // Minimum 2s interval between synthetic license notifications.
        if (g_lastLicensePost.time_since_epoch().count() != 0 && (now - g_lastLicensePost) < std::chrono::seconds(2)) {
            return;
        }
        g_lastLicensePost = now;
    }
    LicensesUpdated_t param{};
    PostSyntheticCallback(hUser, k_iCallback_LicensesUpdated, &param, sizeof(param));
}

void Install() {
    INSTALL_RESOLVED_HOOK("Hooks_CallBack", "Steam_BGetCallback", Steam_BGetCallback);

    uintptr_t fnFree = PatternLoader::GetFunctionAddress("Steam_FreeLastCallback");
    if (fnFree) {
        ATTACH_HOOK(fnFree, Steam_FreeLastCallback);
        spdlog::info("Hooks_CallBack: Successfully installed Steam_FreeLastCallback hook at {:p}",
                     reinterpret_cast<void*>(fnFree));
    } else {
        HookManager::SetHookActive("Steam_FreeLastCallback", false);
    }
}

void Uninstall() {
    uintptr_t fnGet = PatternLoader::GetFunctionAddress("Steam_BGetCallback");
    if (fnGet) {
        DETACH_HOOK(fnGet, Steam_BGetCallback);
    }
    uintptr_t fnFree = PatternLoader::GetFunctionAddress("Steam_FreeLastCallback");
    if (fnFree) {
        DETACH_HOOK(fnFree, Steam_FreeLastCallback);
    }
}

namespace detail {
void ResetCallbackStateForTests() {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_syntheticQueue.clear();
    g_primaryPipe = 0;
    g_primaryUser = 0;
    g_lastLicensePost = {};
    t_lastSyntheticPipe = 0;
}

void SetNativeCallbacksForTests(HSteamPipe pipe, HSteamUser user) {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_primaryPipe = pipe;
    g_primaryUser = user;
}

size_t PendingCallbackCountForTests() {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    return g_syntheticQueue.size();
}

// Test entry points invoke the real hook functions with stubbed native targets
// by installing the hook function pointers through test-only wrappers.
bool DispatchGetCallbackForTests(HSteamPipe pipe, CallbackMsg_t* msg) {
    return hSteam_BGetCallback(pipe, msg);
}
void DispatchFreeLastCallbackForTests(HSteamPipe pipe) {
    hSteam_FreeLastCallback(pipe);
}
} // namespace detail

} // namespace Hooks_CallBack
