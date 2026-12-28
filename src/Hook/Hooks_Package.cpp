#include "Hooks_Package.h"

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

// CUtlMemoryGrow resolution lives at file scope (outside the anonymous
// namespace) so the header-resident detail::GrowAndAppend template reads the
// exact pointer Install() writes via the accessor below.
RESOLVE_FUNC(CUtlMemoryGrow, void*, void*, int);

namespace Hooks_Package::detail {
void SetCUtlMemoryGrowForTests(CUtlMemoryGrowFn fn) {
    oCUtlMemoryGrow = fn;
}
CUtlMemoryGrowFn GetCUtlMemoryGrow() {
    return oCUtlMemoryGrow;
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
    Hooks_CallBack::PostLicensesUpdated();
    void* cuser = AtomicLoadPtr(g_pCUser);
    if (!cuser || !oMarkLicenseAsChanged || !oProcessPendingLicenseUpdates) {
        return false;
    }
    BroadcastGuard guard(g_inBroadcast);
    if (!guard.acquired) {
        return false;
    }
    oMarkLicenseAsChanged(cuser, kInjectedPackageId, true);
    oProcessPendingLicenseUpdates(cuser);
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
        // Scope DLC auto-unlock to base games that are STILL configured via
        // Lua. Without this, removing a game's script leaves its previously
        // discovered DLCs in dlc_cache.bin unlocking forever (zombie DLCs).
        auto baseApps = unlockedApps;
        auto scopedDlcs = Metadata::DlcStore::GetDlcsForBases(std::set<uint32_t>(baseApps.begin(), baseApps.end()));
        allApps.insert(scopedDlcs.begin(), scopedDlcs.end());
    }
    // IMPORTANT: only REAL apps may enter Package 0's AppIdVec. The client's
    // ProcessPendingLicenseUpdates blocks until every entry has resolved
    // appinfo; pure depot ids (placeholders only) would stall the whole
    // license refresh and keep uninstalled games out of the library sidebar.
    // Main games carrying decryption keys are promoted into unlockedApps by
    // LuaConfig (script filename heuristic), so unlockedApps is sufficient.
    // Never inject Valve-shared redistributables (VC++ runtimes, DirectX...).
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

    // Mirror upstream: injecting into a package that is not yet Available
    // (Preorder/Unavailable/Invalid) silently corrupts the license view.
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
    // CRITICAL: run the refresh OUTSIDE g_injectMutex. oProcessPendingLicense
    // Updates executes client code that re-enters our GetOrAddAppData hook,
    // whose rare path locks the same mutex -> self-deadlock if held here.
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

HOOK_FUNC(CheckAppOwnership, bool, void* pObj, uint32_t appId, void* pOwn) {
    bool newlyCaptured = false;
    if (pObj && !AtomicLoadPtr(g_pCUser)) {
        CaptureOnce(g_pCUser, pObj);
        newlyCaptured = true;
    }

    bool result = oCheckAppOwnership ? oCheckAppOwnership(pObj, appId, pOwn) : false;
    if (result && pOwn) {
        // Layout probe for core_status.json / the smoke gate. The client just
        // filled this AppOwnership for a license it really holds, so the three
        // fields the injection writes must decode sanely AT OUR OFFSETS:
        // bOwnsLicense (0x24) set, a non-zero PackageId (0x00), and a
        // ReleaseState (0x04) inside the enum. A layout that shifted by a byte
        // fails all three at once, which is precisely the failure an attached
        // hook and a living process cannot show.
        if (IsValveRedistributionAppId(appId)) {
            // Public redistributables are owned through Package 0 by design;
            // their native result is not evidence for the injected-license ABI.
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
    // 1. Anti-Cheat Protected Game Check -> Silent bypass to native logic to guarantee account safety
    if (Security::AntiCheatGuard::IsProtectedApp(appId)) {
        spdlog::debug("Hooks_Package: AppID {} is protected by anti-cheat whitelist; executing native check", appId);
        return result;
    }

    if (result) {
        // App is natively owned; discover its DLCs ONLY when it is explicitly
        // configured via Lua. Discovering for every owned game would grow the
        // injection set unboundedly (Half-Life, Portal, ...) and re-pollute
        // the license view with titles the user never asked to unlock.
        // Only base games have DLC to discover. Has() is true for depot ids too
        // (a keyed addappid registers both a key and an unlock), which sent 39
        // pointless metadata lookups at startup for depot ids like 105601.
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
            // Pointing PackageId at the injected package is not enough on its
            // own: any residual license-state flag left over from the client's
            // own (unowned) verdict keeps being tracked by the client. A
            // borrowed/shared entry keeps consuming the lender's slot and can
            // still be reclaimed on expiry; a locked/pending/expired entry
            // makes the client re-verify before it will proceed, and a guest
            // pass expires on its own schedule. Clearing them makes the
            // injected license indistinguishable from a permanent first-party
            // grant, so the client follows its normal signed-in flow.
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
    UpdateInjectedPackages();
}
} // namespace Hooks_Package
