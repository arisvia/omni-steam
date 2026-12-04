#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <spdlog/spdlog.h>
#include <vector>

#include "OmniPlatform/SteamTypes.h"

namespace Hooks_Package {

void Install();
void Uninstall();
void NotifyLicenseChanged();
// True when the id is currently part of our injected Package 0 set.
// Consumed by the GetOrAddAppData skip-flag hook (Hooks_Misc).
bool IsInjectedAppId(uint32_t appId);

// ---------------------------------------------------------------------------
// Test seams. The bodies below are the production implementations, moved
// verbatim out of the anonymous namespace in Hooks_Package.cpp so the delta
// regression tests can exercise them without installing any hook. The cpp
// pulls them back in with using-declarations; behavior is unchanged.
// ---------------------------------------------------------------------------
namespace detail {

// Resolved native CUtlMemoryGrow routine (nullptr until Install() resolves
// the signature). Exposed as an accessor so the header-resident template
// below observes exactly the pointer Install() writes.
using CUtlMemoryGrowFn = void* (*)(void*, int);
void SetCUtlMemoryGrowForTests(CUtlMemoryGrowFn fn); // test-only
CUtlMemoryGrowFn GetCUtlMemoryGrow();

template <typename T> bool GrowAndAppend(CUtlVector<T>* pVec, const std::vector<T>& values) {
    if (!pVec || values.empty())
        return true;

    const int oldSize = pVec->m_Size;
    const int numToAdd = static_cast<int>(values.size());
    const int neededCapacity = oldSize + numToAdd;

    // 1. If existing capacity is sufficient, append in-place directly
    if (neededCapacity <= pVec->m_Memory.m_nAllocationCount && pVec->m_Memory.m_pMemory) {
        for (int i = 0; i < numToAdd; ++i) {
            pVec->m_Memory.m_pMemory[oldSize + i] = values[i];
        }
        pVec->m_Size = neededCapacity;
        return true;
    }

    // 2. If capacity insufficient, try native CUtlMemoryGrow routine if resolved
    CUtlMemoryGrowFn oCUtlMemoryGrow = GetCUtlMemoryGrow();
    if (oCUtlMemoryGrow && oCUtlMemoryGrow(pVec, numToAdd)) {
        for (int i = 0; i < numToAdd; ++i) {
            pVec->m_Memory.m_pMemory[oldSize + i] = values[i];
        }
        pVec->m_Size = neededCapacity;
        return true;
    }

    // 3. Fallback: Self-managed allocation guarantee (never fails even if signature drifts)
    const int newCapacity = neededCapacity * 2 + 64;
    T* newMemory = static_cast<T*>(std::malloc(sizeof(T) * newCapacity));
    if (!newMemory) {
        spdlog::error("Hooks_Package: Failed to allocate {} elements for CUtlVector expansion", newCapacity);
        return false;
    }

    if (oldSize > 0 && pVec->m_Memory.m_pMemory) {
        std::memcpy(newMemory, pVec->m_Memory.m_pMemory, sizeof(T) * oldSize);
    }
    for (int i = 0; i < numToAdd; ++i) {
        newMemory[oldSize + i] = values[i];
    }

    pVec->m_Memory.m_pMemory = newMemory;
    pVec->m_Memory.m_nAllocationCount = newCapacity;
    pVec->m_Size = neededCapacity;
    return true;
}

template <typename T> bool FastRemoveValue(CUtlVector<T>* pVec, T value) {
    for (int i = 0; i < pVec->m_Size; ++i) {
        if (pVec->m_Memory.m_pMemory[i] == value) {
            pVec->m_Memory.m_pMemory[i] = pVec->m_Memory.m_pMemory[pVec->m_Size - 1];
            pVec->m_Size--;
            return true;
        }
    }
    return false;
}

// Applies the desired app/depot sets to Package 0 as a delta so repeated
// invocations (hot reload, racing hook threads) never duplicate entries.
// Removals only ever touch IDs previously injected by us.
// Implementation stays in Hooks_Package.cpp (operates file-level state).
void ApplyDesiredLicenseDelta(PackageInfo* pPkg, const std::vector<AppId_t>& desiredApps,
                              const std::vector<DepotId_t>& desiredDepots);

// Status gate + one-shot init used by the GetPackageInfo hook.
bool InitFakeLicenseOnce(PackageInfo* pPkg);

// Desired-set collectors (LuaConfig snapshot + DLC store, Valve
// redistributable filtering). Exposed for the filter regression test.
std::vector<AppId_t> CollectDesiredAppIds();
std::vector<DepotId_t> CollectDesiredDepotIds();

// test-only: clears the injected-id bookkeeping, the cached package pointer
// and the one-shot init flag between test cases. Does NOT free vector memory
// (owned by Steam in production, by the test's allocator here).
void ResetInjectionStateForTests();

} // namespace detail

} // namespace Hooks_Package
