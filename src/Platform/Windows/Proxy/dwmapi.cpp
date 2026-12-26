#include <windows.h>

#include <cctype>
#include <string>

// dwmapi proxy: Steam's own entry point into the client.
//
// SteamUI.dll and bin\vgui2_s.dll both STATICALLY import dwmapi.dll, so the
// loader resolves it while steam.exe is still bringing up its UI - before
// steamclient64.dll is mapped. That ordering is what the core needs: it can
// hash the target module and install hooks without racing the client.
//
// dwmapi is not in the KnownDLLs list, and steam.exe's embedded manifest
// declares only Microsoft.Windows.Common-Controls, so neither KnownDLLs nor
// SxS redirects this import - the application directory wins and this proxy
// loads.
//
// Scope: the two exports Steam imports by name get exact signatures. The rest
// of the public Dwm* API is re-exported with matching parameter widths so the
// proxy is a drop-in for anything that resolves dwmapi by name from the Steam
// root. Opaque SDK types are spelled as pointer/DWORD equivalents rather than
// pulled from dwmapi.h: the x64 ABI only cares about argument widths, and this
// keeps the build free of a Windows SDK header dependency. Dwmp* internals are
// deliberately NOT exported - their signatures are undocumented, and a proxy
// that guesses them would hand callers a wrong-ABI function.
//
// ABI hazard: a wrapper MUST NOT call anything before forwarding. On x64 a
// call clobbers rcx/rdx/r8/r9 and xmm0-3, which hold the caller's arguments,
// so a lazy "resolve the real DLL if the handle is null" branch would hand the
// real function garbage. The real DLL is therefore loaded exactly once in
// DllMain on the loader thread, and the wrappers only ever read a global.

namespace {

// From dwmapi.h; 16 bytes, always passed by pointer.
struct DwmMargins {
    int cxLeftWidth;
    int cxRightWidth;
    int cyTopHeight;
    int cyBottomHeight;
};

HMODULE g_hRealDwmapi = nullptr;
HMODULE g_selfModule = nullptr;

template <typename T> T Resolve(const char* name) {
    return g_hRealDwmapi ? reinterpret_cast<T>(GetProcAddress(g_hRealDwmapi, name)) : nullptr;
}

bool LoadRealDwmapi() {
    if (g_hRealDwmapi)
        return true;

    // Absolute System32 path: a bare LoadLibrary("dwmapi.dll") would re-enter
    // the application directory first and find this proxy, recursing forever.
    wchar_t sysDir[MAX_PATH];
    const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return false;

    std::wstring realPath(sysDir, len);
    realPath += L"\\dwmapi.dll";

    g_hRealDwmapi = LoadLibraryW(realPath.c_str());
    return g_hRealDwmapi != nullptr;
}

void LoadOmniSteamCore() {
    static bool loaded = false;
    if (loaded)
        return;
    loaded = true;

    char exePath[MAX_PATH] = {};
    const DWORD exeLen = GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    // A truncated or unreadable host path is not trustworthy: skip injection
    // rather than risk loading the core into the wrong process.
    if (exeLen == 0 || exeLen >= MAX_PATH)
        return;

    std::string exeName(exePath);
    const size_t slash = exeName.find_last_of("\\/");
    exeName = (slash == std::string::npos) ? exeName : exeName.substr(slash + 1);
    for (char& c : exeName) {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    if (exeName != "steam.exe") {
        return; // Never inject into steamwebhelper.exe
    }

    // Prefer the proxy's own directory: the core ships beside the proxy in the
    // Steam root, so this is immune to host CWD/exe relocation. Fall back to
    // the host exe directory and finally the default search order.
    if (g_selfModule) {
        char selfPath[MAX_PATH] = {};
        const DWORD selfLen = GetModuleFileNameA(g_selfModule, selfPath, MAX_PATH);
        if (selfLen != 0 && selfLen < MAX_PATH) {
            std::string dir(selfPath);
            const size_t pos = dir.find_last_of("\\/");
            if (pos != std::string::npos) {
                if (LoadLibraryA((dir.substr(0, pos + 1) + "libomnisteam.dll").c_str()))
                    return;
            }
        }
    }

    std::string dir(exePath);
    const size_t pos = dir.find_last_of("\\/");
    if (pos != std::string::npos) {
        if (LoadLibraryA((dir.substr(0, pos + 1) + "libomnisteam.dll").c_str()))
            return;
    }
    LoadLibraryA("libomnisteam.dll");
}

// Forward an export whose arguments are all register-passed on x64. The body
// reads one global and then tail-calls: nothing is invoked before the real
// function, so the caller's argument registers are still intact. A missing real
// function yields `fallback` instead of crashing - Steam cannot start without a
// working dwmapi, so a hard failure here would take the client out.
#define FORWARD(ret, fallback, name, params, ...)                                                                      \
    ret WINAPI name params {                                                                                           \
        using t = ret(WINAPI*) params;                                                                                 \
        if (t real = Resolve<t>(#name))                                                                                \
            return real(__VA_ARGS__);                                                                                  \
        return fallback;                                                                                               \
    }

} // namespace

extern "C" {

// ── The two exports Steam imports by name ───────────────────────────────────

FORWARD(HRESULT, E_NOTIMPL, DwmSetWindowAttribute,
        (HWND hwnd, DWORD dwAttribute, const void* pvAttribute, DWORD cbAttribute), hwnd, dwAttribute, pvAttribute,
        cbAttribute)

FORWARD(HRESULT, E_NOTIMPL, DwmExtendFrameIntoClientArea, (HWND hwnd, const DwmMargins* pMarInset), hwnd, pMarInset)

// ── Remaining public surface, forwarded so the proxy is a drop-in ────────────
// Steam imports none of these; they exist so a dwmapi.dll in the Steam root
// does not break another tool that resolves the module by name.

FORWARD(HRESULT, E_NOTIMPL, DwmEnableComposition, (UINT uCompositionAction), uCompositionAction)
FORWARD(HRESULT, E_NOTIMPL, DwmAttachMilContent, (HWND hwnd), hwnd)
FORWARD(HRESULT, E_NOTIMPL, DwmDetachMilContent, (HWND hwnd), hwnd)
FORWARD(HRESULT, E_NOTIMPL, DwmEnableBlurBehindWindow, (HWND hwnd, const void* pBlurBehind), hwnd, pBlurBehind)
FORWARD(HRESULT, E_NOTIMPL, DwmEnableMMCSS, (BOOL fEnableMMCSS), fEnableMMCSS)
FORWARD(HRESULT, E_NOTIMPL, DwmGetColorizationColor, (DWORD * pcrColorization, BOOL* pfOpaqueBlend), pcrColorization,
        pfOpaqueBlend)
FORWARD(HRESULT, E_NOTIMPL, DwmGetCompositionTimingInfo, (HWND hwnd, void* pTimingInfo), hwnd, pTimingInfo)
FORWARD(HRESULT, E_NOTIMPL, DwmGetGraphicsStreamClient, (HWND hwnd, const void* riid, void** ppv), hwnd, riid, ppv)
FORWARD(HRESULT, E_NOTIMPL, DwmGetGraphicsStreamTransformHint, (HWND hwnd, void* pTransform), hwnd, pTransform)
FORWARD(HRESULT, E_NOTIMPL, DwmGetTransportAttributes,
        (HWND hwnd, BOOL* pfIsRemoted, BOOL* pfIsDxCompositionSurface, DWORD* pTransportFlags), hwnd, pfIsRemoted,
        pfIsDxCompositionSurface, pTransportFlags)
FORWARD(HRESULT, E_NOTIMPL, DwmGetUnmetTabRequirements, (HWND hwnd, DWORD* pReason), hwnd, pReason)
FORWARD(HRESULT, E_NOTIMPL, DwmGetWindowAttribute, (HWND hwnd, DWORD dwAttribute, void* pvAttribute, DWORD cbAttribute),
        hwnd, dwAttribute, pvAttribute, cbAttribute)
FORWARD(HRESULT, E_NOTIMPL, DwmInvalidateIconicBitmaps, (HWND hwnd), hwnd)
FORWARD(HRESULT, E_NOTIMPL, DwmIsCompositionEnabled, (BOOL * pfEnabled), pfEnabled)
FORWARD(HRESULT, E_NOTIMPL, DwmModifyPreviousDxFrameDuration, (HWND hwnd, INT cRefreshes, BOOL fRelative), hwnd,
        cRefreshes, fRelative)
FORWARD(HRESULT, E_NOTIMPL, DwmQueryThumbnailSourceSize, (HANDLE hThumbnail, void* pSize), hThumbnail, pSize)
FORWARD(HRESULT, E_NOTIMPL, DwmRegisterThumbnail, (HWND hwndDestination, HWND hwndSource, HANDLE* phThumbnailId),
        hwndDestination, hwndSource, phThumbnailId)
FORWARD(HRESULT, E_NOTIMPL, DwmRenderGesture, (DWORD gt, UINT cGestures, const UINT* pGestureIds, ULONGLONG fFollowUp),
        gt, cGestures, pGestureIds, fFollowUp)
FORWARD(HRESULT, E_NOTIMPL, DwmSetDxFrameDuration, (HWND hwnd, INT cRefreshes), hwnd, cRefreshes)
FORWARD(HRESULT, E_NOTIMPL, DwmSetIconicLivePreviewBitmap,
        (HWND hwnd, HBITMAP hbmp, const void* pptClient, DWORD dwFlags), hwnd, hbmp, pptClient, dwFlags)
FORWARD(HRESULT, E_NOTIMPL, DwmSetIconicThumbnail, (HWND hwnd, HBITMAP hbmp, DWORD dwFlags), hwnd, hbmp, dwFlags)
FORWARD(HRESULT, E_NOTIMPL, DwmSetPresentParameters, (HWND hwnd, const void* pPresentParams), hwnd, pPresentParams)
FORWARD(HRESULT, E_NOTIMPL, DwmShowContact, (HWND hwnd, DWORD dwPointerID), hwnd, dwPointerID)
FORWARD(HRESULT, E_NOTIMPL, DwmTetherContact, (DWORD dwPointerID, BOOL fTether), dwPointerID, fTether)
FORWARD(HRESULT, E_NOTIMPL, DwmTetherTextContact, (DWORD dwPointerID, DWORD dwLeft, DWORD dwRight), dwPointerID, dwLeft,
        dwRight)
FORWARD(HRESULT, E_NOTIMPL, DwmTransitionOwnedWindow, (HWND hwnd, DWORD target, DWORD dwFlags), hwnd, target, dwFlags)
FORWARD(HRESULT, E_NOTIMPL, DwmUnregisterThumbnail, (HANDLE hThumbnailId), hThumbnailId)
FORWARD(HRESULT, E_NOTIMPL, DwmUpdateThumbnailProperties, (HANDLE hThumbnailId, const void* ptnProperties),
        hThumbnailId, ptnProperties)

// No-argument export: spelled out because the forwarding macro needs at least
// one variadic argument to form the call expression.
HRESULT WINAPI DwmFlush() {
    using t = HRESULT(WINAPI*)();
    if (t real = Resolve<t>("DwmFlush"))
        return real();
    return E_NOTIMPL;
}

// BOOL DwmDefWindowProc(HWND, UINT, WPARAM, LPARAM, LRESULT*) - out-param.
BOOL WINAPI DwmDefWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* plResult) {
    using t = BOOL(WINAPI*)(HWND, UINT, WPARAM, LPARAM, LRESULT*);
    if (t real = Resolve<t>("DwmDefWindowProc"))
        return real(hwnd, msg, wParam, lParam, plResult);
    return FALSE;
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID /*lpReserved*/) {
    if (dwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_selfModule = hModule;

        // Resolve the real DLL here, on the loader thread, so no forwarded call
        // ever has to invoke a function before tail-calling the real one (see
        // the ABI note above). dwmapi is a static import of SteamUI.dll, so this
        // runs at UI bring-up - far earlier than xinput1_4's lazy load.
        LoadRealDwmapi();

        HMODULE pinnedSelf = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&LoadOmniSteamCore), &pinnedSelf);

        HANDLE hThread = CreateThread(
            nullptr, 0,
            [](LPVOID) -> DWORD {
                LoadOmniSteamCore();
                return 0;
            },
            nullptr, 0, nullptr);
        if (hThread) {
            CloseHandle(hThread);
        }
    }
    return TRUE;
}
