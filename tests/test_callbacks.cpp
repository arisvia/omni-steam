#include "omni_check.h"

#include <cstdint>
#include <string>

#include "OmniPlatform/SteamTypes.h"

#include "Hook/Hooks_CallBack.h"
namespace HookManager {
void SetHookActive(const char*, bool) {}
} // namespace HookManager
namespace PatternLoader {
uintptr_t GetFunctionAddress(const std::string&) {
    return 0;
}
} // namespace PatternLoader

#include <iostream>

int main() {
    using namespace Hooks_CallBack;

    // 1. Coalescing & rate-limiting: repeated PostLicensesUpdated queues at most 1.
    detail::ResetCallbackStateForTests();
    LicensesUpdated_t param{};
    for (int i = 0; i < 100; ++i) {
        PostLicensesUpdated(0);
    }
    OMNI_CHECK(detail::PendingCallbackCountForTests() == 1);

    // 2. Same callback ID coalesces.
    detail::ResetCallbackStateForTests();
    PostSyntheticCallback(1, k_iCallback_LicensesUpdated, &param, sizeof(param));
    PostSyntheticCallback(1, k_iCallback_LicensesUpdated, &param, sizeof(param));
    OMNI_CHECK(detail::PendingCallbackCountForTests() == 1);

    // 3. BEFORE primary pipe is learned: callbacks must NOT be handed to an unknown pipe.
    detail::ResetCallbackStateForTests();
    PostLicensesUpdated(0);
    CallbackMsg_t msg{};
    // Native target is null offline (oSteam_BGetCallback == nullptr -> returns false).
    OMNI_CHECK(!detail::DispatchGetCallbackForTests(999, &msg)); // untouched -> native returns false
    OMNI_CHECK(detail::PendingCallbackCountForTests() == 1);     // still queued, not consumed by pipe 999

    // 4. After learning primary pipe 42 & user 1234: only pipe 42 receives it, with user 1234 filled in.
    detail::SetNativeCallbacksForTests(42, 1234);
    OMNI_CHECK(!detail::DispatchGetCallbackForTests(888, &msg)); // wrong pipe -> not delivered
    OMNI_CHECK(detail::PendingCallbackCountForTests() == 1);

    OMNI_CHECK(detail::DispatchGetCallbackForTests(42, &msg)); // primary pipe -> delivered
    OMNI_CHECK(detail::PendingCallbackCountForTests() == 0);
    OMNI_CHECK(msg.m_iCallback == k_iCallback_LicensesUpdated);
    OMNI_CHECK(msg.m_hSteamUser == 1234);
    OMNI_CHECK(msg.m_cubParam == static_cast<int32_t>(sizeof(LicensesUpdated_t)));

    // FreeLastCallback on a DIFFERENT pipe right after synthetic delivery must not leak state.
    detail::DispatchFreeLastCallbackForTests(888);
    // Next FreeLastCallback on pipe 42 is ignored cleanly (synthetic buffer was thread_local).
    detail::DispatchFreeLastCallbackForTests(42);

    detail::ResetCallbackStateForTests();
    std::cout << "All callback queue & pipe-routing tests passed.\n";
    return 0;
}
