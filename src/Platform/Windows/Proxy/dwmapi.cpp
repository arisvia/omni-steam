#include <windows.h>

#include <cctype>
#include <string>

// dwmapi proxy: Steam's own entry point into the client. SteamUI.dll and
// bin\vgui2_s.dll statically import dwmapi.dll, so it loads during UI bring-up,
// before steamclient64.dll - the core can hash and hook without racing the
// client. dwmapi is not a KnownDLL and steam.exe's manifest declares no SxS
// redirect for it, so the application-directory proxy wins.
//
// The two exports Steam imports get exact signatures; the rest of the public
// Dwm* API is re-exported with matching parameter widths (opaque SDK types as
// pointer/DWORD equivalents - the x64 ABI only cares about widths, and this
// avoids a dwmapi.h dependency). Dwmp* internals are NOT exported: undocumented
// signatures would hand callers a wrong-ABI function.
//
// ABI hazard: a wrapper MUST NOT call anything before forwarding - on x64 a
// call clobbers rcx/rdx/r8/r9 and xmm0-3, which hold the caller's arguments.
// The real DLL is therefore loaded exactly once in DllMain on the loader
// thread, and the wrappers only ever read a global.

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
    // Truncated/unreadable host path: skip injection rather than risk the wrong process.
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

    // Prefer the proxy's own directory: the core ships beside it in the Steam
    // root, immune to host CWD/exe relocation. Then host exe dir, then default
    // search order.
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

// Forward a register-passed export: read one global, then tail-call, so the
// caller's argument registers stay intact. A missing real function yields
// `fallback` - Steam cannot start without a working dwmapi.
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
// Steam imports none of these; they keep other tools that resolve dwmapi by
// name working.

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

// Spelled out: the forwarding macro needs at least one variadic argument.
HRESULT WINAPI DwmFlush() {
    using t = HRESULT(WINAPI*)();
    if (t real = Resolve<t>("DwmFlush"))
        return real();
    return E_NOTIMPL;
}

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

        // Resolve the real DLL on the loader thread so no forwarded call ever
        // invokes a function before tail-calling the real one (ABI note above).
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
