#include "Hooks_Package.h"
#if !defined(OMNI_PLATFORM_WINDOWS)
#include <dlfcn.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <spdlog/spdlog.h>
#include <string>
#include <unordered_set>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"
#include "OmniPlatform/SteamTypes.h"

#include "Utils/Config/Config.h"
#include "Utils/Config/LuaConfig.h"
#include "Utils/Metadata/DlcStore.h"
#include "Utils/Metadata/PatternLoader.h"
#include "Utils/Security/AntiCheatGuard.h"

#include "Hook/HookMacros.h"
#include "Hook/HookStatus.h"
#include "Hook/Hooks_CallBack.h"

namespace {

void* AtomicLoadPtr(std::atomic<void*>& slot) {
    return slot.load(std::memory_order_acquire);
}

void* CaptureOnce(std::atomic<void*>& slot, void* value) {
    void* expected = nullptr;
    if (value && slot.compare_exchange_strong(expected, value, std::memory_order_acq_rel)) {
        return value;
    }
    return slot.load(std::memory_order_acquire);
}

std::atomic<void*> g_pCUser{nullptr};
std::atomic<void*> g_pCPackageInfo{nullptr};
std::atomic<bool> g_licenseInitialized{false};
std::atomic<bool> g_licenseRefreshPending{false};
std::atomic<bool> g_hotReloadDeltaPending{false}; // set by watcher thread; applied on a Steam thread
std::atomic<bool> g_inBroadcast{false};

PackageInfo* g_pInjectedPackage = nullptr;
std::set<AppId_t> g_currentInjectedAppIdSet;
std::vector<AppId_t> g_currentInjectedAppIds;
std::vector<DepotId_t> g_currentInjectedDepotIds;

std::mutex g_injectMutex;

constexpr PackageId_t kInjectedPackageId = kSteamDefaultBasePackageId;
constexpr uint64_t kInjectedPkgAccessToken = kSteamDefaultBasePackageAccessToken;

RESOLVE_FUNC(MarkLicenseAsChanged, int64_t, void*, uint32_t, bool);
RESOLVE_FUNC(ProcessPendingLicenseUpdates, bool, void*);

} // namespace

// File scope (outside the anonymous namespace) so the header-resident GrowAndAppend
// template reads the exact pointer Install() writes via the accessor.
RESOLVE_FUNC(CUtlMemoryGrow, void*, void*, int);

namespace Hooks_Package::detail {
void SetCUtlMemoryGrowForTests(CUtlMemoryGrowFn fn) {
    oCUtlMemoryGrow = fn;
}
CUtlMemoryGrowFn GetCUtlMemoryGrow() {
    return oCUtlMemoryGrow;
}

namespace {
PlatAllocFn g_platAlloc = nullptr;
PlatFreeFn g_platFree = nullptr;

void ResolvePlatAllocatorOnce() {
    if (g_platAlloc)
        return;
#if defined(OMNI_PLATFORM_WINDOWS)
    using DynLib = OmniPlatform::DynamicLibrary;
    auto mod = DynLib::GetLoadedModule("tier0_s64.dll");
    if (mod) {
        g_platAlloc = reinterpret_cast<PlatAllocFn>(DynLib::GetFunction(mod, "Plat_Alloc"));
        g_platFree = reinterpret_cast<PlatFreeFn>(DynLib::GetFunction(mod, "Plat_Free"));
    }
#else
    void* handle = dlopen("libtier0_s.so", RTLD_NOW | RTLD_NOLOAD);
#if defined(__APPLE__)
    if (!handle)
        handle = dlopen("libtier0.dylib", RTLD_NOW);
#else
    if (!handle)
        handle = dlopen("tier0_s.so", RTLD_NOW | RTLD_NOLOAD);
#endif
    if (handle) {
        g_platAlloc = reinterpret_cast<PlatAllocFn>(dlsym(handle, "Plat_Alloc"));
        g_platFree = reinterpret_cast<PlatFreeFn>(dlsym(handle, "Plat_Free"));
        // Keep handle open for the process lifetime (Steam already has it loaded).
    }
#endif
}
} // namespace

void SetPlatAllocatorForTests(PlatAllocFn allocFn, PlatFreeFn freeFn) {
    g_platAlloc = allocFn;
    g_platFree = freeFn;
}

std::mutex g_ownedBlocksMutex;
std::unordered_set<void*> g_ownedBlocks;

void* PlatAlloc(size_t bytes) {
    ResolvePlatAllocatorOnce();
    return g_platAlloc ? g_platAlloc(bytes) : nullptr;
}

void RegisterOwnedBlock(void* ptr) {
    if (!ptr)
        return;
    std::lock_guard<std::mutex> lock(g_ownedBlocksMutex);
    g_ownedBlocks.insert(ptr);
}

void ReleaseOwnedBlockIfOurs(void* ptr) {
    if (!ptr)
        return;
    bool ours = false;
    {
        std::lock_guard<std::mutex> lock(g_ownedBlocksMutex);
        auto it = g_ownedBlocks.find(ptr);
        if (it != g_ownedBlocks.end()) {
            g_ownedBlocks.erase(it);
            ours = true;
        }
    }
    if (ours)
        PlatFree(ptr);
}

void FreeOwnedBlocksForTests() {
    std::vector<void*> toFree;
    {
        std::lock_guard<std::mutex> lock(g_ownedBlocksMutex);
        for (void* p : g_ownedBlocks)
            toFree.push_back(p);
        g_ownedBlocks.clear();
    }
    for (void* p : toFree)
        PlatFree(p);
}

void PlatFree(void* ptr) {
    if (!ptr)
        return;
    ResolvePlatAllocatorOnce();
    if (g_platFree)
        g_platFree(ptr);
}
} // namespace Hooks_Package::detail

namespace {

using Hooks_Package::detail::FastRemoveValue;
using Hooks_Package::detail::GrowAndAppend;

struct BroadcastGuard {
    std::atomic<bool>& flag;
    bool acquired = false;

    explicit BroadcastGuard(std::atomic<bool>& f) : flag(f) {
        bool expected = false;
        acquired = flag.compare_exchange_strong(expected, true, std::memory_order_acq_rel);
    }

    ~BroadcastGuard() {
        if (acquired) {
            flag.store(false, std::memory_order_release);
        }
    }

    BroadcastGuard(const BroadcastGuard&) = delete;
    BroadcastGuard& operator=(const BroadcastGuard&) = delete;
};

bool MarkLicenseAsChangedAndProcessUpdates() {
    void* cuser = AtomicLoadPtr(g_pCUser);
    if (!cuser || !oMarkLicenseAsChanged || !oProcessPendingLicenseUpdates) {
        return false;
    }
    // Guard BEFORE posting the callback or invoking Steam: ProcessPendingLicenseUpdates
    // re-enters CheckAppOwnership synchronously on the same thread, which used to
    // queue dozens of duplicate 125 callbacks (observed: 85 callbacks in 1 ms).
    BroadcastGuard guard(g_inBroadcast);
    if (!guard.acquired) {
        return false;
    }
    oMarkLicenseAsChanged(cuser, kInjectedPackageId, true);
    oProcessPendingLicenseUpdates(cuser);
    // Native ProcessPendingLicenseUpdates already notifies subscribers; one
    // coalesced synthetic 125 is enough to nudge the UI sidebar refresh.
    Hooks_CallBack::PostLicensesUpdated();
    spdlog::info("Hooks_Package: Dispatched AppLicensesChanged notification to Steam UI");
    return true;
}

void TryProcessPendingLicenseRefresh() {
    if (!g_licenseRefreshPending.load())
        return;
    if (MarkLicenseAsChangedAndProcessUpdates()) {
        g_licenseRefreshPending.store(false);
    }
}

} // namespace

namespace Hooks_Package::detail {

std::vector<AppId_t> CollectDesiredAppIds() {
    auto unlockedApps = LuaConfig::GetUnlockedApps();
    std::set<AppId_t> allApps(unlockedApps.begin(), unlockedApps.end());
    if (Config::IsAutoUnlockDlcEnabled()) {
        // Scope DLC auto-unlock to bases STILL configured via Lua; otherwise removed
        // scripts leave their dlc_cache.bin DLCs unlocking forever (zombie DLCs).
        auto baseApps = unlockedApps;
        auto scopedDlcs = Metadata::DlcStore::GetDlcsForBases(std::set<uint32_t>(baseApps.begin(), baseApps.end()));
        allApps.insert(scopedDlcs.begin(), scopedDlcs.end());
    }
    // Only REAL apps may enter AppIdVec: ProcessPendingLicenseUpdates blocks until
    // every entry has appinfo, so pure depot ids stall the license refresh. Keyed
    // main games are already promoted into unlockedApps by LuaConfig. Never inject
    // Valve redistributables (VC++ runtimes, DirectX...).
    std::vector<AppId_t> filtered;
    filtered.reserve(allApps.size());
    size_t excluded = 0;
    for (AppId_t id : allApps) {
        if (IsValveRedistributionAppId(id)) {
            ++excluded;
            continue;
        }
        filtered.push_back(id);
    }
    if (excluded > 0) {
        spdlog::info("Hooks_Package: Excluded {} Valve redistributable AppID(s) from license injection", excluded);
    }
    return filtered;
}

std::vector<DepotId_t> CollectDesiredDepotIds() {
    auto depotKeys = LuaConfig::GetDepotKeys();
    std::set<DepotId_t> allDepots;
    for (const auto& [depotId, _] : depotKeys) {
        allDepots.insert(depotId);
    }
    return std::vector<DepotId_t>(allDepots.begin(), allDepots.end());
}

void ApplyDesiredLicenseDelta(PackageInfo* pPkg, const std::vector<AppId_t>& desiredApps,
                              const std::vector<DepotId_t>& desiredDepots) {
    std::set<AppId_t> desiredAppComponent(desiredApps.begin(), desiredApps.end());
    std::set<DepotId_t> desiredDepotComponent(desiredDepots.begin(), desiredDepots.end());

    size_t removedApps = 0;
    size_t removedDepots = 0;
    for (AppId_t id : g_currentInjectedAppIds) {
        if (!desiredAppComponent.count(id) && FastRemoveValue(&pPkg->AppIdVec, id)) {
            ++removedApps;
        }
    }
    for (DepotId_t id : g_currentInjectedDepotIds) {
        if (!desiredDepotComponent.count(id) && FastRemoveValue(&pPkg->DepotIdVec, id)) {
            ++removedDepots;
        }
    }

    std::unordered_set<AppId_t> presentInVec;
    presentInVec.reserve(static_cast<size_t>(pPkg->AppIdVec.m_Size));
    for (int i = 0; i < pPkg->AppIdVec.m_Size; ++i) {
        presentInVec.insert(pPkg->AppIdVec.m_Memory.m_pMemory[i]);
    }
    std::vector<AppId_t> appAdditions;
    for (AppId_t id : desiredApps) {
        if (!presentInVec.count(id)) {
            appAdditions.push_back(id);
        }
    }

    std::unordered_set<DepotId_t> presentDepotsInVec;
    presentDepotsInVec.reserve(static_cast<size_t>(pPkg->DepotIdVec.m_Size));
    for (int i = 0; i < pPkg->DepotIdVec.m_Size; ++i) {
        presentDepotsInVec.insert(pPkg->DepotIdVec.m_Memory.m_pMemory[i]);
    }
    std::vector<DepotId_t> depotAdditions;
    for (DepotId_t id : desiredDepots) {
        if (!presentDepotsInVec.count(id)) {
            depotAdditions.push_back(id);
        }
    }

    bool appsOk = GrowAndAppend(&pPkg->AppIdVec, appAdditions);
    bool depotsOk = GrowAndAppend(&pPkg->DepotIdVec, depotAdditions);

    if (appsOk) {
        g_currentInjectedAppIds.assign(desiredApps.begin(), desiredApps.end());
        g_currentInjectedAppIdSet.clear();
        g_currentInjectedAppIdSet.insert(desiredApps.begin(), desiredApps.end());
    }
    if (depotsOk) {
        g_currentInjectedDepotIds.assign(desiredDepots.begin(), desiredDepots.end());
    }

    spdlog::info("Hooks_Package: License delta applied (+{} apps, +{} depots, -{} apps, -{} depots; AppIdVec: {}, "
                 "DepotIdVec: {})",
                 appAdditions.size(), depotAdditions.size(), removedApps, removedDepots, pPkg->AppIdVec.m_Size,
                 pPkg->DepotIdVec.m_Size);
}

bool InitFakeLicenseOnce(PackageInfo* pPkg) {
    if (!pPkg)
        return false;

    // Injecting into a non-Available package (Preorder/Unavailable/Invalid) corrupts the license view.
    if (pPkg->Status != EPackageStatus::Available) {
        spdlog::warn("Hooks_Package: Package 0 status {} != Available, deferring license injection",
                     static_cast<int>(pPkg->Status));
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_injectMutex);
        auto desiredApps = CollectDesiredAppIds();
        auto desiredDepots = CollectDesiredDepotIds();

        ApplyDesiredLicenseDelta(pPkg, desiredApps, desiredDepots);

        g_pInjectedPackage = pPkg;
        g_licenseInitialized.store(true);
    }
    // Refresh OUTSIDE g_injectMutex: ProcessPendingLicenseUpdates re-enters our
    // GetOrAddAppData hook, whose rare path locks the same mutex -> self-deadlock.
    g_licenseRefreshPending.store(true);
    TryProcessPendingLicenseRefresh();
    return true;
}

} // namespace Hooks_Package::detail

namespace {

using Hooks_Package::detail::ApplyDesiredLicenseDelta;
using Hooks_Package::detail::CollectDesiredAppIds;
using Hooks_Package::detail::CollectDesiredDepotIds;
using Hooks_Package::detail::InitFakeLicenseOnce;

HOOK_FUNC(GetPackageInfo, void*, void* pThis, uint32_t packageId, uint64_t accessToken) {
    CaptureOnce(g_pCPackageInfo, pThis);
    void* pPkg = oGetPackageInfo ? oGetPackageInfo(pThis, packageId, accessToken) : nullptr;
    if (packageId == kInjectedPackageId && pPkg && !g_licenseInitialized.load()) {
        InitFakeLicenseOnce(reinterpret_cast<PackageInfo*>(pPkg));
    }
    return pPkg;
}

bool TryInitFakeLicenseOnce() {
    if (g_licenseInitialized.load())
        return true;
    void* cpi = AtomicLoadPtr(g_pCPackageInfo);
    if (cpi && oGetPackageInfo) {
        PackageInfo* pPkg =
            reinterpret_cast<PackageInfo*>(oGetPackageInfo(cpi, kInjectedPackageId, kInjectedPkgAccessToken));
        if (!pPkg) {
            spdlog::warn("Hooks_Package: GetPackageInfo returned null for injected package");
            return false;
        }
        return InitFakeLicenseOnce(pPkg);
    }
    return false;
}

void UpdateInjectedPackages() {
    auto desiredApps = CollectDesiredAppIds();
    auto desiredDepots = CollectDesiredDepotIds();

    bool updated = false;
    {
        std::lock_guard<std::mutex> lock(g_injectMutex);
        if (g_pInjectedPackage) {
            ApplyDesiredLicenseDelta(g_pInjectedPackage, desiredApps, desiredDepots);
            updated = true;
        }
    }

    if (!updated) {
        void* cpi = AtomicLoadPtr(g_pCPackageInfo);
        if (cpi && oGetPackageInfo) {
            PackageInfo* pPkg =
                reinterpret_cast<PackageInfo*>(oGetPackageInfo(cpi, kInjectedPackageId, kInjectedPkgAccessToken));
            if (pPkg) {
                InitFakeLicenseOnce(pPkg);
            }
        }
        return;
    }

    spdlog::info("Hooks_Package: Prepared injected package payload with {} apps and {} depots", desiredApps.size(),
                 desiredDepots.size());

    g_licenseRefreshPending.store(true);
    TryProcessPendingLicenseRefresh();
}

void DrainPendingHotReloadOnSteamThread() {
    if (!g_hotReloadDeltaPending.load(std::memory_order_acquire))
        return;
    bool expected = true;
    if (!g_hotReloadDeltaPending.compare_exchange_strong(expected, false))
        return;
    UpdateInjectedPackages();
}

HOOK_FUNC(CheckAppOwnership, bool, void* pObj, uint32_t appId, void* pOwn) {
    DrainPendingHotReloadOnSteamThread(); // apply hot-reload vector delta on a Steam thread
    bool newlyCaptured = false;
    if (pObj && !AtomicLoadPtr(g_pCUser)) {
        CaptureOnce(g_pCUser, pObj);
        newlyCaptured = true;
    }

    bool result = oCheckAppOwnership ? oCheckAppOwnership(pObj, appId, pOwn) : false;
    if (result && pOwn) {
        // Layout probe (core_status.json / smoke gate): the client just filled this
        // AppOwnership for a real license, so our offsets must decode sanely:
        // bOwnsLicense (0x24) set, PackageId (0x00) non-zero, ReleaseState (0x04)
        // inside the enum. A one-byte shift fails all three at once.
        if (IsValveRedistributionAppId(appId)) {
            // Redistributables are owned via Package 0 by design; not evidence for the injected ABI.
            TryInitFakeLicenseOnce();
            TryProcessPendingLicenseRefresh();
            return true;
        }
        const auto* filled = reinterpret_cast<const AppOwnership*>(pOwn);
        const bool coherent =
            filled->bOwnsLicense && filled->PackageId != 0 &&
            static_cast<uint32_t>(filled->ReleaseState) <= static_cast<uint32_t>(EAppReleaseState::Disabled);
        HookStatus::RecordOwnershipProbe(coherent);
        if (!coherent) {
            static std::atomic<bool> layoutWarned{false};
            bool expected = false;
            if (layoutWarned.compare_exchange_strong(expected, true)) {
                spdlog::warn("Hooks_Package: AppOwnership layout probe mismatch (appId={} owns={} packageId={} "
                             "releaseState={}) - offsets no longer match this client build",
                             appId, filled->bOwnsLicense, filled->PackageId,
                             static_cast<uint32_t>(filled->ReleaseState));
            }
        }
    }
    TryInitFakeLicenseOnce();
    if (newlyCaptured) {
        g_licenseRefreshPending.store(true);
    }
    TryProcessPendingLicenseRefresh();
    // Anti-cheat protected apps: pass through to the native check for account safety.
    if (Security::AntiCheatGuard::IsProtectedApp(appId)) {
        spdlog::debug("Hooks_Package: AppID {} is protected by anti-cheat whitelist; executing native check", appId);
        return result;
    }

    if (result) {
        // Natively owned: discover DLCs only for Lua-configured base games, else the
        // injection set grows unboundedly with titles nobody asked to unlock. Has()
        // also matches depot ids (keyed addappid registers both), which sent 39
        // pointless startup lookups for depot ids like 105601 - hence IsConfiguredApp.
        if (Config::IsAutoUnlockDlcEnabled() && LuaConfig::IsConfiguredApp(appId)) {
            Metadata::DlcStore::AsyncFetchAppDlcs(appId);
        }
        return true;
    }

    bool isUnlocked =
        LuaConfig::Has(appId) || (Config::IsAutoUnlockDlcEnabled() && Metadata::DlcStore::IsKnownDlc(appId));

    if (isUnlocked) {
        if (pOwn) {
            auto* pOwnership = reinterpret_cast<AppOwnership*>(pOwn);
            pOwnership->PackageId = kInjectedPackageId;
            pOwnership->ReleaseState = EAppReleaseState::Released;
            pOwnership->ExistInPackageNums = kSteamDefaultInjectedPackageCount;
            pOwnership->bOwnsLicense = true;
            pOwnership->bFreeLicense = false;
            pOwnership->bBorrowed = false;
            pOwnership->bFamilyShared = false;
            // PackageId alone is not enough: residual flags from the client's unowned
            // verdict stay tracked - borrowed/shared entries consume the lender's slot
            // and can be reclaimed, locked/pending/expired force re-verification, guest
            // passes expire. Clearing them makes the grant look permanent first-party.
            pOwnership->bLicenseLocked = false;
            pOwnership->bLicensePending = false;
            pOwnership->bLicenseExpired = false;
            pOwnership->bGuestPass = false;
            pOwnership->bLicensePermanent = true;
            if (pOwnership->TimeStamp == 0) {
                pOwnership->TimeStamp = kSteamSyntheticPurchasedTime;
            }
        }
        spdlog::info("Hooks_Package: CheckAppOwnership(appId={}) -> unlocked via OmniSteam", appId);
        return true;
    }

    return false;
}
} // namespace

namespace Hooks_Package::detail {

// test-only: resets the file-level injection bookkeeping between test cases.
void ResetInjectionStateForTests() {
    std::lock_guard<std::mutex> lock(g_injectMutex);
    g_currentInjectedAppIdSet.clear();
    g_currentInjectedAppIds.clear();
    g_currentInjectedDepotIds.clear();
    g_pInjectedPackage = nullptr;
    g_licenseInitialized.store(false);
    g_licenseRefreshPending.store(false);
}

} // namespace Hooks_Package::detail

namespace Hooks_Package {

bool IsInjectedAppId(uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_injectMutex);
    return g_currentInjectedAppIdSet.count(appId) != 0;
}

void Install() {
    uintptr_t fnGrow = PatternLoader::GetFunctionAddress("CUtlMemoryGrow");
    if (fnGrow) {
        oCUtlMemoryGrow = reinterpret_cast<CUtlMemoryGrow_t>(fnGrow);
        spdlog::info("Hooks_Package: Resolved CUtlMemoryGrow at {:p}", reinterpret_cast<void*>(fnGrow));
    } else {
        spdlog::warn("Hooks_Package: CUtlMemoryGrow signature not resolved");
    }

    INSTALL_RESOLVED_HOOK("Hooks_Package", "CheckAppOwnership", CheckAppOwnership);

    INSTALL_RESOLVED_HOOK("Hooks_Package", "GetPackageInfo", GetPackageInfo);

    uintptr_t fnMark = PatternLoader::GetFunctionAddress("MarkLicenseAsChanged");
    if (fnMark) {
        oMarkLicenseAsChanged = reinterpret_cast<MarkLicenseAsChanged_t>(fnMark);
        spdlog::info("Hooks_Package: Resolved MarkLicenseAsChanged at {:p}", reinterpret_cast<void*>(fnMark));
    } else {
        spdlog::warn("Hooks_Package: MarkLicenseAsChanged signature not resolved");
    }

    uintptr_t fnProcess = PatternLoader::GetFunctionAddress("ProcessPendingLicenseUpdates");
    if (fnProcess) {
        oProcessPendingLicenseUpdates = reinterpret_cast<ProcessPendingLicenseUpdates_t>(fnProcess);
        spdlog::info("Hooks_Package: Resolved ProcessPendingLicenseUpdates at {:p}",
                     reinterpret_cast<void*>(fnProcess));
    } else {
        spdlog::warn("Hooks_Package: ProcessPendingLicenseUpdates signature not resolved");
    }
}

void Uninstall() {
    uintptr_t fnCheck = PatternLoader::GetFunctionAddress("CheckAppOwnership");
    if (fnCheck) {
        DETACH_HOOK(fnCheck, CheckAppOwnership);
    }
    uintptr_t fnGetPkg = PatternLoader::GetFunctionAddress("GetPackageInfo");
    if (fnGetPkg) {
        DETACH_HOOK(fnGetPkg, GetPackageInfo);
    }
}

void NotifyLicenseChanged() {
    // Watcher callback runs on a background directory-watch thread. Never mutate
    // PackageInfo CUtlVectors or call ProcessPendingLicenseUpdates from that thread
    // (Steam UI threads iterate them without g_injectMutex). Flag for execution
    // on the next CheckAppOwnership / GetPackageInfo call inside a Steam thread.
    g_hotReloadDeltaPending.store(true, std::memory_order_release);
    g_licenseRefreshPending.store(true, std::memory_order_release);
}
} // namespace Hooks_Package
