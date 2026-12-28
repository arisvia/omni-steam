// HookManager lifecycle regression with the REAL hook modules linked (no
// Install/Uninstall stubs): with no Steam client loaded, every signature
// resolution misses and the full InstallHooks/UninstallHooks pass must still
// complete, report every hook as inactive (never fake-green), stay idempotent
// and leave the Detour transaction layer reusable. Complements HookStatusTests,
// which exercises the registry API against stub modules.
//
// Also pins the Detour transaction contract directly: Begin/Commit are
// idempotent, Detach without a live transaction succeeds as a no-op, and a
// prepare-only transaction rolls back cleanly (the old code destroyed the
// shared funchook handle on the FIRST Detach, failing every later module).
#include "omni_check.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

#include "Utils/Config/Config.h"
#include "Utils/Config/LuaConfig.h"

#include "Hook/HookManager.h"

namespace fs = std::filesystem;

namespace {

// The 12-hook surface the smoke gate expects (tools/smoke_status.py). Every
// one must appear in the registry after InstallHooks - missing entries are
// exactly the "fake green by omission" class this suite guards against.
const char* const kExpectedHooks[] = {
    "Steam_BGetCallback", "Steam_FreeLastCallback", "ConfigStoreGetBinary",    "IPCProcessMessage", "SpawnProcess",
    "OptedInMask",        "GetOrAddAppDataHook",    "BBuildAndAsyncSendFrame", "RecvPkt",           "CheckAppOwnership",
    "GetPackageInfo",     "FillInAppOverview",
};

bool HasHook(const std::vector<std::pair<std::string, bool>>& states, const std::string& name) {
    for (const auto& [n, active] : states) {
        if (n == name) {
            return true;
        }
    }
    return false;
}

void TestInstallWithoutClientReportsAllInactive() {
    HookManager::InstallHooks();
    const auto states = HookManager::GetHookStates();
    for (const char* expected : kExpectedHooks) {
        OMNI_CHECK(HasHook(states, expected));
        OMNI_CHECK(!HookManager::IsHookActive(expected)); // no Steam -> never attached
    }
    // Sorted snapshot invariant survives a real install pass.
    for (size_t i = 1; i < states.size(); ++i) {
        OMNI_CHECK(states[i - 1].first < states[i].first);
    }
}

void TestInstallIsIdempotent() {
    const auto before = HookManager::GetHookStates();
    HookManager::InstallHooks(); // second pass: no duplicates, no state flips
    const auto after = HookManager::GetHookStates();
    OMNI_CHECK(before.size() == after.size());
    for (size_t i = 0; i < before.size(); ++i) {
        OMNI_CHECK(before[i].first == after[i].first);
        OMNI_CHECK(before[i].second == after[i].second);
    }
}

void TestUninstallWithoutInstallIsSafe() {
    // Every module's Uninstall resolves addresses through PatternLoader; with
    // no client loaded each lookup returns 0 and the detach is skipped. The
    // full pass must not crash or mutate the registry.
    const auto before = HookManager::GetHookStates();
    HookManager::UninstallHooks();
    const auto after = HookManager::GetHookStates();
    OMNI_CHECK(before.size() == after.size());
    // Registry keeps reporting the failed installs (status is history, not
    // live attachment): uninstall does not fake-delete the evidence.
    for (const char* expected : kExpectedHooks) {
        OMNI_CHECK(HasHook(after, expected));
    }
}

void TestReinstallAfterUninstall() {
    HookManager::UninstallHooks();
    HookManager::InstallHooks();
    for (const char* expected : kExpectedHooks) {
        OMNI_CHECK(HasHook(HookManager::GetHookStates(), expected));
        OMNI_CHECK(!HookManager::IsHookActive(expected));
    }
    HookManager::UninstallHooks();
}

void TestDetourTransactionContract() {
    // Detach with no transaction at all: no-op success (old code returned
    // false, which read as "uninstall failed" in every module's teardown).
    OMNI_CHECK(OmniPlatform::Detour::Detach(nullptr, nullptr));

    // Begin twice: same transaction, still committable.
    OMNI_CHECK(OmniPlatform::Detour::BeginTransaction());
    OMNI_CHECK(OmniPlatform::Detour::BeginTransaction());

    // Prepare-only transaction (no Commit): Detach must roll back cleanly and
    // leave the layer reusable - this is the mid-install failure path.
    OMNI_CHECK(OmniPlatform::Detour::Detach(nullptr, nullptr));
    OMNI_CHECK(OmniPlatform::Detour::BeginTransaction());
    OMNI_CHECK(OmniPlatform::Detour::Detach(nullptr, nullptr));

    // Commit with zero prepared hooks installs nothing but must succeed and
    // stay idempotent; Detach then restores the pristine state.
    OMNI_CHECK(OmniPlatform::Detour::BeginTransaction());
    OMNI_CHECK(OmniPlatform::Detour::CommitTransaction());
    OMNI_CHECK(OmniPlatform::Detour::CommitTransaction()); // second commit: no-op true
    OMNI_CHECK(OmniPlatform::Detour::Detach(nullptr, nullptr));
    OMNI_CHECK(OmniPlatform::Detour::Detach(nullptr, nullptr)); // repeat detach: no-op true
}

// A real attach/detach round trip on a test-owned function proves the funchook
// handle restores the ORIGINAL code for EVERY entry with one uninstall, and
// that a second Detach (as issued by each subsequent hook module) is a safe
// no-op instead of the old spurious failure.
#if !defined(__APPLE__)
// Everything below exists only to give funchook something to patch. macOS
// cannot patch this executable (see TestAttachDetachRoundTrip), so the whole
// group is compiled out there rather than left as unused functions - the
// project's clang-tidy config promotes clang-diagnostic-* to errors, and an
// unused-function warning would fail the macOS build.
using RoundTripFn = int (*)(int);
RoundTripFn g_original = nullptr;

// noinline + distinct bodies: the optimizer must neither inline the call
// sites (which would bypass the patched prologue) nor fold the two functions
// into one (identical-code folding would make the assertions meaningless).
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int TargetFunction(int x) {
    volatile int v = x;
    return v + 1;
}

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int DetourFunction(int x) {
    volatile int v = x;
    return v + 100;
}

// Indirect call through a volatile pointer: never devirtualized/inlined.
int CallTarget(int x) {
    RoundTripFn volatile fn = &TargetFunction;
    return fn(x);
}
#endif // !__APPLE__

void TestAttachDetachRoundTrip() {
#if defined(__APPLE__)
    // Skipped: funchook cannot patch this executable on macOS.
    // funchook_unprotect_begin mprotects RWX first and only falls back to RW
    // when that fails with EACCES; macOS hardened runtime answers EINVAL, so
    // the fallback never runs and funchook_install reports "Failed to unprotect
    // memory ... error=Invalid argument". That is upstream funchook v1.1.3
    // behaviour, and patching the vendored dependency is out of scope.
    //
    // The real target is unaffected: the smoke gate attaches 10/12 hooks in the
    // actual steam_osx process with this same libfunchook.a, because that binary
    // is Apple-signed. Everything else in this file - the InstallHooks /
    // UninstallHooks passes and the whole Detour transaction contract, none of
    // which needs a live patch - still runs on macOS.
    std::printf("[SKIP] attach/detach round trip: funchook cannot unprotect on macOS\n");
#else
    OMNI_CHECK(CallTarget(1) == 2);
    OMNI_CHECK(OmniPlatform::Detour::BeginTransaction());
    g_original = &TargetFunction;
    OMNI_CHECK(
        OmniPlatform::Detour::Attach(reinterpret_cast<void**>(&g_original), reinterpret_cast<void*>(&DetourFunction)));
    OMNI_CHECK(OmniPlatform::Detour::CommitTransaction());
    OMNI_CHECK(CallTarget(1) == 101); // detour live
    OMNI_CHECK(g_original(1) == 2);   // trampoline reaches the original

    // First module detaches: restores ALL entries (funchook uninstall is
    // whole-handle). Later modules' Detach calls must be no-op successes.
    OMNI_CHECK(
        OmniPlatform::Detour::Detach(reinterpret_cast<void**>(&g_original), reinterpret_cast<void*>(&DetourFunction)));
    OMNI_CHECK(CallTarget(1) == 2); // original code restored
    OMNI_CHECK(OmniPlatform::Detour::Detach(nullptr, nullptr));
    OMNI_CHECK(OmniPlatform::Detour::Detach(nullptr, nullptr));

    // The layer is reusable after a full cycle (hot-unload then reload).
    OMNI_CHECK(OmniPlatform::Detour::BeginTransaction());
    g_original = &TargetFunction;
    OMNI_CHECK(
        OmniPlatform::Detour::Attach(reinterpret_cast<void**>(&g_original), reinterpret_cast<void*>(&DetourFunction)));
    OMNI_CHECK(OmniPlatform::Detour::CommitTransaction());
    OMNI_CHECK(CallTarget(1) == 101);
    OMNI_CHECK(
        OmniPlatform::Detour::Detach(reinterpret_cast<void**>(&g_original), reinterpret_cast<void*>(&DetourFunction)));
    OMNI_CHECK(CallTarget(1) == 2);
#endif
}

} // namespace

int main() {
    try {
        // Sandbox every path the install pass touches (Lua dirs, caches, logs).
        ScopedTempDir sandbox("omni_hook_lifecycle");
        ScopedEnv configEnv("OMNISTEAM_CONFIG_DIR", sandbox.path().generic_string());
        ScopedEnv cacheEnv("OMNISTEAM_CACHE_DIR", (sandbox.path() / "cache").generic_string());
        ScopedEnv homeEnv("HOME", sandbox.path().generic_string());
#ifdef _WIN32
        ScopedEnv appDataEnv("APPDATA", sandbox.path().generic_string());
        ScopedEnv localEnv("LOCALAPPDATA", sandbox.path().generic_string());
#endif
        // Load an explicit empty config: Hooks_Manifest::Install iterates the Lua
        // manifest map (empty here), and no preset may trigger network access.
        const fs::path configPath = sandbox.path() / "omnisteam.toml";
        {
            std::ofstream out(configPath);
            out << "[stats]\nenable_api = false\n";
        }
        Config::Load(configPath.generic_string());
        LuaConfig::ReloadDirectories(std::vector<std::string>{});

        TestInstallWithoutClientReportsAllInactive();
        TestInstallIsIdempotent();
        TestUninstallWithoutInstallIsSafe();
        TestReinstallAfterUninstall();
        TestDetourTransactionContract();
        TestAttachDetachRoundTrip();
    } catch (const std::exception& e) {
        // A throwing helper (incl. fs path conversion) is a test failure,
        // never a silent terminate.
        std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", e.what());
        return 1;
    }
    return 0;
}