#pragma once
#include <cstddef>
#include <cstdint>

#include "OmniPlatform/SteamTypes.h"

namespace Hooks_CallBack {

void Install();
void Uninstall();

// Queued for the next Steam_BGetCallback pump; thread-safe, never re-enters dispatch.
void PostSyntheticCallback(HSteamUser hUser, int32_t iCallback, const void* pData, size_t cubData);

// Specifically queues LicensesUpdated_t (125) to trigger Steam UI library sidebar refresh
void PostLicensesUpdated(HSteamUser hUser = 0);

namespace detail {
// Test-only introspection hooks (offline unit tests).
void ResetCallbackStateForTests();
void SetNativeCallbacksForTests(HSteamPipe pipe, HSteamUser user);
size_t PendingCallbackCountForTests();
bool DispatchGetCallbackForTests(HSteamPipe pipe, CallbackMsg_t* msg);
void DispatchFreeLastCallbackForTests(HSteamPipe pipe);
} // namespace detail

} // namespace Hooks_CallBack
