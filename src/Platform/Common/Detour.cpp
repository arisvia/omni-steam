#include <funchook.h>
#include <mutex>
#include <spdlog/spdlog.h>

#include "OmniPlatform/OmniPlatform.h"

namespace OmniPlatform {

namespace {
funchook_t* g_funchook = nullptr;
bool g_installed = false;
std::mutex g_detourMutex;
} // namespace

bool Detour::BeginTransaction() {
    std::lock_guard<std::mutex> lock(g_detourMutex);
    if (g_funchook)
        return true;
    g_funchook = funchook_create();
    return g_funchook != nullptr;
}

bool Detour::Attach(void** ppPointer, void* pDetour) {
    std::lock_guard<std::mutex> lock(g_detourMutex);
    if (!g_funchook) {
        g_funchook = funchook_create();
        if (!g_funchook)
            return false;
    }
    int rv = funchook_prepare(g_funchook, ppPointer, pDetour);
    if (rv != 0) {
        spdlog::error("funchook_prepare failed: {}", funchook_error_message(g_funchook));
        return false;
    }
    return true;
}

bool Detour::CommitTransaction() {
    std::lock_guard<std::mutex> lock(g_detourMutex);
    if (!g_funchook)
        return false;
    if (g_installed)
        return true; // idempotent: a second install pass changes nothing
    int rv = funchook_install(g_funchook, 0);
    if (rv != 0) {
        spdlog::error("funchook_install failed: {}", funchook_error_message(g_funchook));
        funchook_destroy(g_funchook);
        g_funchook = nullptr;
        return false;
    }
    g_installed = true;
    return true;
}

bool Detour::Detach(void** /*ppPointer*/, void* /*pDetour*/) {
    std::lock_guard<std::mutex> lock(g_detourMutex);
    if (!g_funchook)
        return true; // nothing was ever attached: detaching is a no-op success
    if (!g_installed) {
        // Prepared but never committed (attach failed mid-transaction, or a
        // caller uninstalls without installing). No client code was patched,
        // so dropping the handle IS the complete rollback.
        funchook_destroy(g_funchook);
        g_funchook = nullptr;
        return true;
    }
    // funchook has no per-entry uninstall: one call restores EVERY hook this
    // handle installed. The old code ran uninstall+destroy on the first
    // Detach, so every later module's DETACH_HOOK hit a null handle and
    // failed - harmless only because the first call had already restored all
    // entries. Keep the handle alive after a failed uninstall so a retry can
    // still restore the client's original code.
    int rv = funchook_uninstall(g_funchook, 0);
    if (rv != 0) {
        spdlog::error("funchook_uninstall failed: {}", funchook_error_message(g_funchook));
        return false;
    }
    funchook_destroy(g_funchook);
    g_funchook = nullptr;
    g_installed = false;
    return true;
}

} // namespace OmniPlatform