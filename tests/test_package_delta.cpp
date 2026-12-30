// Package 0 license delta injection regression ("zero bloat" hot reload).
// Exercises the Hooks_Package::detail test seams without installing hooks.
#include "omni_check.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "OmniPlatform/SteamTypes.h"

#include "Utils/Config/LuaConfig.h"

#include "Hook/Hooks_Package.h"

// ---------------------------------------------------------------------------
// Link stubs. The production Hooks_Package.cpp compiles Install()/Uninstall()
// (never called here), whose macro expansions reference these externals:
//   - Hooks_CallBack::PostLicensesUpdated  (MarkLicenseAsChangedAndProcessUpdates)
//   - HookManager::SetHookActive           (ATTACH_HOOK / INSTALL_RESOLVED_HOOK)
// funchook itself needs no stub: OmniPlatform links it PUBLIC and the Detour
// wrappers live in the OmniPlatform static lib.
// ---------------------------------------------------------------------------
namespace Hooks_CallBack {
void PostLicensesUpdated(HSteamUser /*hUser*/) {}
} // namespace Hooks_CallBack
namespace HookManager {
void SetHookActive(const char* /*name*/, bool /*active*/) {}
} // namespace HookManager

namespace {

namespace detail = Hooks_Package::detail;

// A CUtlVector whose backing store starts as a test-owned stack array. If a
// production path (malloc fallback / fake native grow) replaces m_pMemory,
// the replacement is heap memory we must free; the original array is not.
template <typename T> struct TestVec {
    T* original;
    CUtlVector<T> vec;

    TestVec(T* storage, int capacity, int size) : original(storage) {
        vec.m_Memory.m_pMemory = storage;
        vec.m_Memory.m_nAllocationCount = capacity;
        vec.m_Memory.m_nGrowSize = 0;
        vec.m_Size = size;
    }

    ~TestVec() {
        if (vec.m_Memory.m_pMemory != original) {
            detail::ReleaseOwnedBlockIfOurs(vec.m_Memory.m_pMemory); // Plat_Alloc block
        }
    }

    bool IsHeapBacked() const { return vec.m_Memory.m_pMemory != original; }

    std::set<T> Elements() const { return std::set<T>(vec.m_Memory.m_pMemory, vec.m_Memory.m_pMemory + vec.m_Size); }

    TestVec(const TestVec&) = delete;
    TestVec& operator=(const TestVec&) = delete;
};

template <typename T> bool SetEq(const CUtlVector<T>& vec, const std::set<T>& expected) {
    const std::set<T> actual(vec.m_Memory.m_pMemory, vec.m_Memory.m_pMemory + vec.m_Size);
    return actual == expected && vec.m_Size == static_cast<int>(expected.size());
}

// PackageInfo on the stack; Steam-owned apps 7/10 and depots 500/501.
struct TestPackage {
    AppId_t appStorage[16] = {7, 10};
    DepotId_t depotStorage[16] = {500, 501};
    PackageInfo pkg{};
    TestVec<AppId_t> apps{appStorage, 16, 2};
    TestVec<DepotId_t> depots{depotStorage, 16, 2};

    TestPackage() {
        pkg.PackageId = kSteamDefaultBasePackageId;
        pkg.Status = EPackageStatus::Available;
        pkg.AppIdVec = apps.vec;
        pkg.DepotIdVec = depots.vec;
    }

    ~TestPackage() {
        // Propagate any reallocation back so TestVec frees the right block.
        apps.vec = pkg.AppIdVec;
        depots.vec = pkg.DepotIdVec;
    }
};

void ResetLuaToEmpty() {
    // ReloadDirectories swaps in a freshly cleared snapshot even when the
    // directory does not exist, so this deterministically empties the store.
    LuaConfig::ReloadDirectories(std::string("Z:/omni_no_such_lua_dir_pkg_delta"));
}

// ---------------------------------------------------------------------------
// GrowAndAppend
// ---------------------------------------------------------------------------
void TestGrowInPlaceWhenCapacitySuffices() {
    AppId_t storage[8] = {7, 10};
    TestVec<AppId_t> tv(storage, 8, 2);

    OMNI_CHECK(detail::GrowAndAppend(&tv.vec, std::vector<AppId_t>{100, 200}));
    OMNI_CHECK(tv.vec.m_Size == 4);
    OMNI_CHECK(!tv.IsHeapBacked()); // appended in place, no allocation
    OMNI_CHECK(tv.vec.m_Memory.m_nAllocationCount == 8);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[0] == 7); // old elements preserved
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[1] == 10);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[2] == 100);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[3] == 200);
    std::cout << "[PASS] TestGrowInPlaceWhenCapacitySuffices\n";
}

void* TestPlatFallbackAlloc(size_t bytes) {
    return std::malloc(bytes);
}
void TestPlatFallbackFree(void* p) {
    std::free(p);
}

void TestGrowMallocFallbackWhenUnresolved() {
    detail::SetCUtlMemoryGrowForTests(nullptr); // native routine unresolved
    detail::SetPlatAllocatorForTests(&TestPlatFallbackAlloc, &TestPlatFallbackFree);
    AppId_t storage[2] = {7, 10};
    TestVec<AppId_t> tv(storage, 2, 2);

    OMNI_CHECK(detail::GrowAndAppend(&tv.vec, std::vector<AppId_t>{100, 200, 300}));
    // needed = 2 + 3 = 5 -> fallback capacity = 5 * 2 + 64 = 74
    OMNI_CHECK(tv.IsHeapBacked());
    OMNI_CHECK(tv.vec.m_Memory.m_nAllocationCount == 74);
    OMNI_CHECK(tv.vec.m_Size == 5);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[0] == 7); // memcpy kept old data
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[1] == 10);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[2] == 100);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[3] == 200);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[4] == 300);
    OMNI_CHECK(storage[0] == 7 && storage[1] == 10); // original untouched
    std::cout << "[PASS] TestGrowMallocFallbackWhenUnresolved\n";
}

// Fake "native" CUtlMemoryGrow: exercises branch 2 (resolved routine path).
void* FakeNativeGrow(void* pVec, int numToAdd) {
    auto* v = static_cast<CUtlVector<AppId_t>*>(pVec);
    const int needed = v->m_Size + numToAdd;
    const int newCap = needed * 2;
    auto* mem = static_cast<AppId_t*>(std::malloc(sizeof(AppId_t) * newCap));
    if (!mem)
        return nullptr;
    if (v->m_Size > 0)
        std::memcpy(mem, v->m_Memory.m_pMemory, sizeof(AppId_t) * v->m_Size);
    v->m_Memory.m_pMemory = mem;
    v->m_Memory.m_nAllocationCount = newCap;
    return mem;
}

void TestGrowUsesResolvedNativeRoutine() {
    detail::FreeOwnedBlocksForTests();
    detail::SetPlatAllocatorForTests(nullptr, nullptr);
    AppId_t storage[2] = {7, 10};
    TestVec<AppId_t> tv(storage, 2, 2);
    detail::SetCUtlMemoryGrowForTests(&FakeNativeGrow);

    OMNI_CHECK(detail::GrowAndAppend(&tv.vec, std::vector<AppId_t>{100}));
    OMNI_CHECK(tv.IsHeapBacked());
    OMNI_CHECK(tv.vec.m_Memory.m_nAllocationCount == 6); // fake grow: needed*2, not *2+64
    OMNI_CHECK(tv.vec.m_Size == 3);
    OMNI_CHECK(SetEq(tv.vec, {7, 10, 100}));

    detail::SetCUtlMemoryGrowForTests(nullptr);
    detail::FreeOwnedBlocksForTests();
    std::cout << "[PASS] TestGrowUsesResolvedNativeRoutine\n";
}

void TestGrowEmptyValuesIsNoOp() {
    AppId_t storage[4] = {7, 10};
    TestVec<AppId_t> tv(storage, 4, 2);

    OMNI_CHECK(detail::GrowAndAppend(&tv.vec, std::vector<AppId_t>{}));
    OMNI_CHECK(tv.vec.m_Size == 2);
    OMNI_CHECK(!tv.IsHeapBacked());
    OMNI_CHECK(tv.vec.m_Memory.m_nAllocationCount == 4);
    OMNI_CHECK(SetEq(tv.vec, {7, 10}));
    std::cout << "[PASS] TestGrowEmptyValuesIsNoOp\n";
}

void TestGrowNullVectorIsNoOp() {
    OMNI_CHECK(detail::GrowAndAppend<AppId_t>(nullptr, std::vector<AppId_t>{100}));
    OMNI_CHECK(detail::GrowAndAppend<AppId_t>(nullptr, std::vector<AppId_t>{}));
    std::cout << "[PASS] TestGrowNullVectorIsNoOp\n";
}

// ---------------------------------------------------------------------------
// FastRemoveValue
// ---------------------------------------------------------------------------
void TestRemoveHitSwapsWithLast() {
    AppId_t storage[8] = {7, 10, 100, 200};
    TestVec<AppId_t> tv(storage, 8, 4);

    OMNI_CHECK(detail::FastRemoveValue(&tv.vec, AppId_t{10}));
    OMNI_CHECK(tv.vec.m_Size == 3);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[1] == 200); // hole filled by old last
    OMNI_CHECK(SetEq(tv.vec, {7, 100, 200}));
    std::cout << "[PASS] TestRemoveHitSwapsWithLast\n";
}

void TestRemoveMissLeavesVectorUnchanged() {
    AppId_t storage[8] = {7, 10, 100};
    TestVec<AppId_t> tv(storage, 8, 3);

    OMNI_CHECK(!detail::FastRemoveValue(&tv.vec, AppId_t{999}));
    OMNI_CHECK(tv.vec.m_Size == 3);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[0] == 7);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[1] == 10);
    OMNI_CHECK(tv.vec.m_Memory.m_pMemory[2] == 100);
    std::cout << "[PASS] TestRemoveMissLeavesVectorUnchanged\n";
}

void TestRemoveSingleAndLastElement() {
    AppId_t storage[4] = {42};
    TestVec<AppId_t> tv(storage, 4, 1);
    OMNI_CHECK(detail::FastRemoveValue(&tv.vec, AppId_t{42}));
    OMNI_CHECK(tv.vec.m_Size == 0);
    OMNI_CHECK(!detail::FastRemoveValue(&tv.vec, AppId_t{42})); // empty now

    DepotId_t depots[4] = {500, 501, 502};
    TestVec<DepotId_t> dv(depots, 4, 3);
    OMNI_CHECK(detail::FastRemoveValue(&dv.vec, DepotId_t{502})); // last element
    OMNI_CHECK(dv.vec.m_Size == 2);
    OMNI_CHECK(SetEq(dv.vec, {500, 501}));
    std::cout << "[PASS] TestRemoveSingleAndLastElement\n";
}

// ---------------------------------------------------------------------------
// ApplyDesiredLicenseDelta - the "zero bloat" regression
// ---------------------------------------------------------------------------
void TestLicenseDeltaLifecycle() {
    detail::ResetInjectionStateForTests();
    TestPackage tp;

    // 1. Inject {100,200} / depots {900,901} alongside Steam's own 7/10, 500/501.
    detail::ApplyDesiredLicenseDelta(&tp.pkg, {100, 200}, {900, 901});
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 4);
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {7, 10, 100, 200}));
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 4);
    OMNI_CHECK(SetEq(tp.pkg.DepotIdVec, {500, 501, 900, 901}));
    OMNI_CHECK(Hooks_Package::IsInjectedAppId(100));
    OMNI_CHECK(Hooks_Package::IsInjectedAppId(200));
    OMNI_CHECK(!Hooks_Package::IsInjectedAppId(7)); // Steam's own, not ours

    // 2. CORE: repeating the SAME desired set must produce ZERO growth.
    AppId_t* appMemBefore = tp.pkg.AppIdVec.m_Memory.m_pMemory;
    DepotId_t* depotMemBefore = tp.pkg.DepotIdVec.m_Memory.m_pMemory;
    for (int i = 0; i < 5; ++i) {
        detail::ApplyDesiredLicenseDelta(&tp.pkg, {100, 200}, {900, 901});
        OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 4);
        OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 4);
    }
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {7, 10, 100, 200}));
    OMNI_CHECK(SetEq(tp.pkg.DepotIdVec, {500, 501, 900, 901}));
    OMNI_CHECK(tp.pkg.AppIdVec.m_Memory.m_pMemory == appMemBefore); // no realloc
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Memory.m_pMemory == depotMemBefore);

    // 3. Shrink to {100}/{900}: 200 and 901 removed, Steam's own survive.
    detail::ApplyDesiredLicenseDelta(&tp.pkg, {100}, {900});
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 3);
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {7, 10, 100}));
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 3);
    OMNI_CHECK(SetEq(tp.pkg.DepotIdVec, {500, 501, 900}));
    OMNI_CHECK(!Hooks_Package::IsInjectedAppId(200));

    // 4. Replace with {300}/{902}: 100/900 out, 300/902 in.
    detail::ApplyDesiredLicenseDelta(&tp.pkg, {300}, {902});
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 3);
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {7, 10, 300}));
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 3);
    OMNI_CHECK(SetEq(tp.pkg.DepotIdVec, {500, 501, 902}));
    OMNI_CHECK(Hooks_Package::IsInjectedAppId(300));
    OMNI_CHECK(!Hooks_Package::IsInjectedAppId(100));

    // 5. Empty desired: every injected id removed, only Steam's own remain.
    detail::ApplyDesiredLicenseDelta(&tp.pkg, {}, {});
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 2);
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {7, 10}));
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 2);
    OMNI_CHECK(SetEq(tp.pkg.DepotIdVec, {500, 501}));
    OMNI_CHECK(!Hooks_Package::IsInjectedAppId(300));

    // 6. Desired overlapping Steam's own id 7 / depot 500: never duplicated.
    detail::ApplyDesiredLicenseDelta(&tp.pkg, {7, 100}, {500, 900});
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 3);
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {7, 10, 100}));
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 3);
    OMNI_CHECK(SetEq(tp.pkg.DepotIdVec, {500, 501, 900}));
    detail::ApplyDesiredLicenseDelta(&tp.pkg, {7, 100}, {500, 900}); // stable
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 3);
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 3);

    // 7. Documented production semantics: an id that appears in desired is
    //    tracked as injected (g_currentInjectedAppIds = desired), even when
    //    Steam already owned it. Shrinking desired to {} therefore removes
    //    the overlapping 7/500 too; only never-desired ids (10/501) survive.
    detail::ApplyDesiredLicenseDelta(&tp.pkg, {}, {});
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 1);
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {10}));
    OMNI_CHECK(tp.pkg.DepotIdVec.m_Size == 1);
    OMNI_CHECK(SetEq(tp.pkg.DepotIdVec, {501}));

    detail::ResetInjectionStateForTests();
    OMNI_CHECK(!Hooks_Package::IsInjectedAppId(100));
    std::cout << "[PASS] TestLicenseDeltaLifecycle\n";
}

void TestLicenseDeltaMallocFallbackPath() {
    detail::ResetInjectionStateForTests();
    detail::SetCUtlMemoryGrowForTests(nullptr);
    detail::SetPlatAllocatorForTests(&TestPlatFallbackAlloc, &TestPlatFallbackFree);

    // Capacity exactly 2: injection must take the malloc fallback branch.
    PackageInfo pkg{};
    pkg.Status = EPackageStatus::Available;
    AppId_t appStorage[2] = {7, 10};
    DepotId_t depotStorage[2] = {500, 501};
    TestVec<AppId_t> apps(appStorage, 2, 2);
    TestVec<DepotId_t> depots(depotStorage, 2, 2);
    pkg.AppIdVec = apps.vec;
    pkg.DepotIdVec = depots.vec;

    detail::ApplyDesiredLicenseDelta(&pkg, {100, 200}, {900});
    OMNI_CHECK(pkg.AppIdVec.m_Size == 4);
    OMNI_CHECK(SetEq(pkg.AppIdVec, {7, 10, 100, 200}));
    OMNI_CHECK(pkg.AppIdVec.m_Memory.m_pMemory != appStorage);
    OMNI_CHECK(pkg.AppIdVec.m_Memory.m_nAllocationCount == 4 * 2 + 64);
    OMNI_CHECK(pkg.DepotIdVec.m_Size == 3);
    OMNI_CHECK(SetEq(pkg.DepotIdVec, {500, 501, 900}));
    OMNI_CHECK(pkg.DepotIdVec.m_Memory.m_nAllocationCount == 3 * 2 + 64);

    // Zero-growth also holds on heap-backed vectors.
    detail::ApplyDesiredLicenseDelta(&pkg, {100, 200}, {900});
    OMNI_CHECK(pkg.AppIdVec.m_Size == 4);
    OMNI_CHECK(pkg.DepotIdVec.m_Size == 3);

    apps.vec = pkg.AppIdVec; // hand heap blocks to TestVec for freeing
    depots.vec = pkg.DepotIdVec;
    detail::ResetInjectionStateForTests();
    std::cout << "[PASS] TestLicenseDeltaMallocFallbackPath\n";
    detail::FreeOwnedBlocksForTests();
    detail::SetPlatAllocatorForTests(nullptr, nullptr);
}

// ---------------------------------------------------------------------------
// InitFakeLicenseOnce status gate
// ---------------------------------------------------------------------------
void TestInitFakeLicenseStatusGate() {
    detail::ResetInjectionStateForTests();
    ResetLuaToEmpty(); // empty desired sets: no injection, no client calls

    OMNI_CHECK(!detail::InitFakeLicenseOnce(nullptr));

    TestPackage preorder;
    preorder.pkg.Status = EPackageStatus::Preorder;
    OMNI_CHECK(!detail::InitFakeLicenseOnce(&preorder.pkg));
    OMNI_CHECK(preorder.pkg.AppIdVec.m_Size == 2); // nothing injected
    OMNI_CHECK(preorder.pkg.DepotIdVec.m_Size == 2);
    OMNI_CHECK(!Hooks_Package::IsInjectedAppId(7));

    TestPackage unavailable;
    unavailable.pkg.Status = EPackageStatus::Unavailable;
    OMNI_CHECK(!detail::InitFakeLicenseOnce(&unavailable.pkg));
    OMNI_CHECK(unavailable.pkg.AppIdVec.m_Size == 2);

    // Available: succeeds. TryProcessPendingLicenseRefresh runs against the
    // PostLicensesUpdated no-op stub; g_pCUser/oMarkLicenseAsChanged are
    // unresolved so the refresh safely returns false without client calls.
    TestPackage available;
    OMNI_CHECK(detail::InitFakeLicenseOnce(&available.pkg));
    OMNI_CHECK(available.pkg.AppIdVec.m_Size == 2); // empty config -> no adds
    OMNI_CHECK(SetEq(available.pkg.AppIdVec, {7, 10}));

    detail::ResetInjectionStateForTests(); // also clears g_licenseInitialized
    std::cout << "[PASS] TestInitFakeLicenseStatusGate\n";
}

// ---------------------------------------------------------------------------
// CollectDesiredAppIds: Valve redistributable filtering via real LuaConfig
// ---------------------------------------------------------------------------
void TestCollectFiltersValveRedistributables() {
    detail::ResetInjectionStateForTests();
    ScopedTempDir dir("omni_pkg_delta_lua");
    const auto scriptPath = dir.path() / "unlock.lua";
    {
        std::ofstream out(scriptPath);
        OMNI_CHECK(out.good());
        out << "addappid(228980)\n" // DirectX Jun 2010 redist
            << "addappid(228991)\n" // VC++ redist upper bound
            << "addappid(100)\n"    // regular unlock
            << "addappid(200)\n"
            << "addappid(900, \"00112233445566778899aabbccddeeff\")\n"; // keyed depot
    }
    LuaConfig::ReloadDirectories(dir.path().string());
    OMNI_CHECK(LuaConfig::Has(228980)); // configured, but must be filtered below
    OMNI_CHECK(LuaConfig::Has(100));

    const auto apps = detail::CollectDesiredAppIds();
    const std::set<AppId_t> appSet(apps.begin(), apps.end());
    OMNI_CHECK(appSet.count(228980) == 0);
    OMNI_CHECK(appSet.count(228991) == 0);
    OMNI_CHECK(appSet.count(100) == 1);
    OMNI_CHECK(appSet.count(200) == 1);
    OMNI_CHECK(appSet.count(900) == 1); // keyed id promoted to unlock target
    OMNI_CHECK(apps.size() == 3);
    for (AppId_t id : apps) {
        OMNI_CHECK(!IsValveRedistributionAppId(id));
    }

    const auto depots = detail::CollectDesiredDepotIds();
    OMNI_CHECK(depots.size() == 1);
    OMNI_CHECK(depots[0] == 900);

    // The filtered set is what a delta injection actually installs.
    TestPackage tp;
    detail::ApplyDesiredLicenseDelta(&tp.pkg, apps, depots);
    OMNI_CHECK(tp.pkg.AppIdVec.m_Size == 5); // 7,10 + 100,200,900
    OMNI_CHECK(SetEq(tp.pkg.AppIdVec, {7, 10, 100, 200, 900}));
    OMNI_CHECK(!Hooks_Package::IsInjectedAppId(228980));

    detail::ResetInjectionStateForTests();
    ResetLuaToEmpty();
    OMNI_CHECK(!LuaConfig::Has(100));
    std::cout << "[PASS] TestCollectFiltersValveRedistributables\n";
}

} // namespace

int main() {
    TestGrowInPlaceWhenCapacitySuffices();
    TestGrowMallocFallbackWhenUnresolved();
    TestGrowUsesResolvedNativeRoutine();
    TestGrowEmptyValuesIsNoOp();
    TestGrowNullVectorIsNoOp();
    TestRemoveHitSwapsWithLast();
    TestRemoveMissLeavesVectorUnchanged();
    TestRemoveSingleAndLastElement();
    TestLicenseDeltaLifecycle();
    TestLicenseDeltaMallocFallbackPath();
    TestInitFakeLicenseStatusGate();
    TestCollectFiltersValveRedistributables();
    std::cout << "All PackageDelta tests passed.\n";
    return 0;
}