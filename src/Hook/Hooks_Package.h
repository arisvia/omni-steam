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
// True when the id is in our injected Package 0 set; consumed by the GetOrAddAppData hook.
bool IsInjectedAppId(uint32_t appId);

// ---------------------------------------------------------------------------
// Test seams: production bodies exposed so delta regression tests run without
// installing hooks; the cpp pulls them back in with using-declarations.
// ---------------------------------------------------------------------------
namespace detail {

// Native CUtlMemoryGrow (nullptr until Install()). Accessor so the header template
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

    if (neededCapacity <= pVec->m_Memory.m_nAllocationCount && pVec->m_Memory.m_pMemory) {
        for (int i = 0; i < numToAdd; ++i) {
            pVec->m_Memory.m_pMemory[oldSize + i] = values[i];
        }
        pVec->m_Size = neededCapacity;
        return true;
    }

    CUtlMemoryGrowFn oCUtlMemoryGrow = GetCUtlMemoryGrow();
    if (oCUtlMemoryGrow && oCUtlMemoryGrow(pVec, numToAdd)) {
        for (int i = 0; i < numToAdd; ++i) {
            pVec->m_Memory.m_pMemory[oldSize + i] = values[i];
        }
        pVec->m_Size = neededCapacity;
        return true;
    }

    // Fallback: self-managed allocation, works even if the signature drifts.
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

// Delta apply: repeated invocations (hot reload, racing threads) never duplicate;
// removals only touch IDs we injected. Body in the cpp (file-level state).
void ApplyDesiredLicenseDelta(PackageInfo* pPkg, const std::vector<AppId_t>& desiredApps,
                              const std::vector<DepotId_t>& desiredDepots);

// Status gate + one-shot init used by the GetPackageInfo hook.
bool InitFakeLicenseOnce(PackageInfo* pPkg);

// LuaConfig snapshot + DLC store, Valve redistributables filtered; exposed for tests.
std::vector<AppId_t> CollectDesiredAppIds();
std::vector<DepotId_t> CollectDesiredDepotIds();

// test-only: clears injection bookkeeping between cases. Does NOT free vector memory
// (owned by Steam in production, by the test's allocator here).
void ResetInjectionStateForTests();

} // namespace detail

} // namespace Hooks_Package
