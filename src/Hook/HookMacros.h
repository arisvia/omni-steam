#pragma once
#include "HookManager.h"

#include <cstdint>
#include <spdlog/spdlog.h>

#include "OmniPlatform/OmniPlatform.h"

#define RESOLVE_FUNC(name, retType, ...)                                                                               \
    typedef retType (*name##_t)(__VA_ARGS__);                                                                          \
    static name##_t o##name = nullptr

#define HOOK_FUNC(name, retType, ...)                                                                                  \
    typedef retType (*name##_t)(__VA_ARGS__);                                                                          \
    static name##_t o##name = nullptr;                                                                                 \
    static retType h##name(__VA_ARGS__)

#define ATTACH_HOOK(addr, name)                                                                                        \
    do {                                                                                                               \
        o##name = reinterpret_cast<name##_t>(addr);                                                                    \
        bool attached_ = (addr) != 0 && OmniPlatform::Detour::Attach(reinterpret_cast<void**>(&o##name),               \
                                                                     reinterpret_cast<void*>(h##name));                \
        HookManager::SetHookActive(#name, attached_);                                                                  \
    } while (0)

// Resolve + attach + report the standard "installed / not resolved" lifecycle
// for one hook. `component` is the log prefix (e.g. "Hooks_IPC"), `symbol` the
// PatternLoader key, `name` the HOOK_FUNC basename (also the registry key).
// Hooks with extra success-path work (provider registration, thunk fallback)
// keep their bespoke if-blocks instead.
#define INSTALL_RESOLVED_HOOK(component, symbol, name)                                                                 \
    do {                                                                                                               \
        uintptr_t fn_##name = PatternLoader::GetFunctionAddress(symbol);                                               \
        if (fn_##name) {                                                                                               \
            ATTACH_HOOK(fn_##name, name);                                                                              \
            spdlog::info(component ": Successfully installed " symbol " hook at {:p}",                                 \
                         reinterpret_cast<void*>(fn_##name));                                                          \
        } else {                                                                                                       \
            spdlog::warn(component ": " symbol " signature not resolved");                                             \
            HookManager::SetHookActive(#name, false);                                                                  \
        }                                                                                                              \
    } while (0)

#define DETACH_HOOK(addr, name)                                                                                        \
    do {                                                                                                               \
        OmniPlatform::Detour::Detach(reinterpret_cast<void**>(&o##name), reinterpret_cast<void*>(h##name));            \
    } while (0)
