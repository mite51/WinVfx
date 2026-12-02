#define WINVFX_HOOK_EXPORTS
#include "hook/CbtHook.h"

#include <cwchar>

#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK 13
#endif
#ifndef DWMWA_TRANSITIONS_FORCEDISABLED
#define DWMWA_TRANSITIONS_FORCEDISABLED 3
#endif

// Shared cross-process hook state in ONE non-zero-initialized struct so MSVC is
// guaranteed to place ALL fields in .shared (never optimizing zero-inits into unshared .bss!)
struct SharedHookState {
    DWORD magic;
    HHOOK callWndHook;
    HWND  hostHwnd;
    DWORD hostPid;
    LONG  enabled;
    UINT  wmHookShow;
    UINT  wmSetCloak;
};

#pragma data_seg(".shared")
SharedHookState g_shared = { 0x56465832u, nullptr, nullptr, 0, 0, 0, 0 };
#pragma data_seg()
#pragma comment(linker, "/SECTION:.shared,RWS")

static HMODULE g_hModule = nullptr;
static constexpr wchar_t kPropCloaked[] = L"WinVfx_CloakedByHook";
static constexpr wchar_t kPropOpenedOnce[] = L"WinVfx_OpenedOnce";
static constexpr wchar_t kPropWasMinimized[] = L"WinVfx_WasMinimized";

using FnDwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

namespace {

FnDwmSetWindowAttribute ResolveDwmSetAttr() {
    static FnDwmSetWindowAttribute s_fn = nullptr;
    static bool s_tried = false;
    if (!s_tried) {
        s_tried = true;
        HMODULE h = GetModuleHandleW(L"dwmapi.dll");
        if (!h) h = LoadLibraryW(L"dwmapi.dll");
        if (h) {
            s_fn = reinterpret_cast<FnDwmSetWindowAttribute>(GetProcAddress(h, "DwmSetWindowAttribute"));
        }
    }
    return s_fn;
}

bool SetCloakInProcess(HWND hwnd, bool cloak) {
    auto fn = ResolveDwmSetAttr();
    if (!fn) return false;
    BOOL val = cloak ? TRUE : FALSE;
    return SUCCEEDED(fn(hwnd, DWMWA_CLOAK, &val, sizeof(val)));
}

void SuppressTransitionsInProcess(HWND hwnd) {
    auto fn = ResolveDwmSetAttr();
    if (!fn) return;
    BOOL val = TRUE;
    fn(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &val, sizeof(val));
}

bool IsExcludedClassFast(const wchar_t* cls) {
    if (!cls || cls[0] == L'\0') return true;
    static const wchar_t* kExcluded[] = {
        L"WinVfxOverlayClass",
        L"WinVfxTrayClass",
        L"Shell_TrayWnd",
        L"Shell_SecondaryTrayWnd",
        L"Progman",
        L"WorkerW",
        L"NotifyIconOverflowWindow",
        L"TopLevelWindowForOverflowXamlIsland",
        L"TaskListThumbnailWnd",
        L"Xaml_WindowedPopupClass",
        L"Windows.UI.Core.CoreWindow",
        L"ForegroundStaging",
        L"MultitaskingViewFrame",
        L"TaskSwitcherWnd",
        L"TaskSwitcherOverlayWnd",
        L"tooltips_class32",
        L"#32768",
        L"SysShadow",
        L"IME",
        L"MSCTFIME UI",
        L"EdgeUiInputTopWndClass",
        L"Shell_InputSwitchTopLevelWindow",
        L"NarratorHelperWindow",
        L"SystemUserAdapterWindowClass",
        L"DcppUserAdapterWindowClass",
        L"XCPTimerClass",
        L"XAMLMessageWindowClass",
        L"Perfdisk PNP Window",
        L"ConsoleWindowClass",
        L"NotepadTextBox",
        L"Chrome_WidgetWin_0"
    };
    for (const wchar_t* ex : kExcluded) {
        if (wcscmp(cls, ex) == 0) return true;
    }
    return false;
}

bool IsExcludedCurrentProcess() {
    static int s_cached = -1;
    if (s_cached >= 0) return s_cached != 0;

    wchar_t path[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0) { s_cached = 0; return false; }

    const wchar_t* base = path;
    for (const wchar_t* p = path; *p; ++p) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    bool excluded = (_wcsicmp(base, L"msedgewebview2.exe") == 0) ||
                    (_wcsicmp(base, L"SearchHost.exe") == 0) ||
                    (_wcsicmp(base, L"StartMenuExperienceHost.exe") == 0) ||
                    (_wcsicmp(base, L"ShellExperienceHost.exe") == 0) ||
                    (_wcsicmp(base, L"TextInputHost.exe") == 0);
    s_cached = excluded ? 1 : 0;
    return excluded;
}

bool IsKnownAppClassFast(const wchar_t* cls) {
    if (!cls || cls[0] == L'\0') return false;
    return wcscmp(cls, L"ApplicationFrameWindow") == 0 ||
           wcscmp(cls, L"Chrome_WidgetWin_1") == 0 ||
           wcscmp(cls, L"MozillaWindowClass") == 0 ||
           wcscmp(cls, L"CASCADIA_HOSTING_WINDOW_CLASS") == 0 ||
           wcscmp(cls, L"XamlWindow") == 0;
}

bool IsEligibleTopLevelWindow(HWND hwnd) {
    if (!hwnd || GetAncestor(hwnd, GA_ROOT) != hwnd) return false;

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (style & WS_CHILD) return false;
    if (exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
    if (GetWindow(hwnd, GW_OWNER) != nullptr && !(exStyle & WS_EX_APPWINDOW)) return false;

    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, 128) <= 0) return false;
    if (IsExcludedClassFast(cls)) return false;

    bool hasCaptionMenu = ((style & (WS_CAPTION | WS_SYSMENU)) == (WS_CAPTION | WS_SYSMENU));
    return hasCaptionMenu || IsKnownAppClassFast(cls);
}

LRESULT CALLBACK CallWndProcHook(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HC_ACTION && lp != 0 && GetCurrentProcessId() != g_shared.hostPid && !IsExcludedCurrentProcess()) {
        const auto* cwp = reinterpret_cast<const CWPSTRUCT*>(lp);
        HWND hwnd = cwp->hwnd;

        // 1. Always handle explicit cloak/uncloak commands from WinVfx.exe
        //    CRITICAL: On uncloak (wantCloak == false), ONLY uncloak windows that WinVfx itself
        //    cloaked (kPropCloaked != nullptr) so HWND_BROADCAST NEVER uncloaks an app's own
        //    intentionally-cloaked background/preload windows (e.g. WhatsApp.Root / WebView2)!
        if (g_shared.wmSetCloak != 0 && cwp->message == g_shared.wmSetCloak) {
            bool wantCloak = (cwp->wParam != 0);
            if (wantCloak) {
                if (SetCloakInProcess(hwnd, true)) {
                    SetPropW(hwnd, kPropCloaked, reinterpret_cast<HANDLE>(1));
                }
            } else if (GetPropW(hwnd, kPropCloaked) != nullptr) {
                SetCloakInProcess(hwnd, false);
                RemovePropW(hwnd, kPropCloaked);
            }
            return CallNextHookEx(nullptr, nCode, wp, lp);
        }

        // 2. Self-healing safety guard: if WinVfx.exe paused/exited/crashed, immediately uncloak!
        bool hostAlive = (g_shared.enabled != 0) && (g_shared.hostHwnd != nullptr) && IsWindow(g_shared.hostHwnd);
        if (!hostAlive) {
            if (GetPropW(hwnd, kPropCloaked) != nullptr) {
                SetCloakInProcess(hwnd, false);
                RemovePropW(hwnd, kPropCloaked);
            }
            return CallNextHookEx(nullptr, nCode, wp, lp);
        }

        // Helper lambda to synchronously cloak a restoring window before DWM draws frame 0
        auto tryCloakOnRestore = [&](HWND target) {
            RemovePropW(target, kPropWasMinimized);
            if (GetPropW(target, kPropCloaked) == nullptr && IsEligibleTopLevelWindow(target)) {
                SuppressTransitionsInProcess(target);
                if (SetCloakInProcess(target, true)) {
                    SetPropW(target, kPropCloaked, reinterpret_cast<HANDLE>(1));
                    PostMessageW(g_shared.hostHwnd, g_shared.wmHookShow, reinterpret_cast<WPARAM>(target), 2);
                }
            }
        };

        // Helper lambda to synchronously notify WinVfx right BEFORE a window moves off-screen
        // on Minimize so frame 0 of Genie is committed & DwmFlush()'d on top BEFORE DWM hides the real window!
        // Note: Do NOT check IsIconic(target) here — on taskbar-click minimize (ShowWindowAsync(SW_MINIMIZE)),
        // win32k sets WS_MINIMIZE *before* dispatching WM_WINDOWPOSCHANGING! kPropWasMinimized deduplicates.
        auto notifyPreMinimize = [&](HWND target) {
            if (GetPropW(target, kPropWasMinimized) != nullptr) return;
            if (!IsEligibleTopLevelWindow(target)) return;
            SetPropW(target, kPropWasMinimized, reinterpret_cast<HANDLE>(1));
            DWORD_PTR res = 0;
            SendMessageTimeoutW(g_shared.hostHwnd, g_shared.wmHookShow,
                                reinterpret_cast<WPARAM>(target), 3,
                                SMTO_ABORTIFHUNG | SMTO_NORMAL, 45, &res);
        };

        // 3. Track minimize state via harmless metadata prop (NEVER leaves window masked/cloaked while minimized!)
        //    Only cloak on genuine Restore transitions (SC_RESTORE or leaving iconic coordinates -32000,-32000),
        //    NEVER on broad events like WM_ACTIVATE or SWP_NOMOVE!
        if (cwp->message == WM_SIZE) {
            if (cwp->wParam == SIZE_MINIMIZED && IsEligibleTopLevelWindow(hwnd)) {
                SetPropW(hwnd, kPropWasMinimized, reinterpret_cast<HANDLE>(1));
            } else if ((cwp->wParam == SIZE_RESTORED || cwp->wParam == SIZE_MAXIMIZED) &&
                       GetPropW(hwnd, kPropWasMinimized) != nullptr) {
                RemovePropW(hwnd, kPropWasMinimized);
            }
        } else if (cwp->message == WM_SYSCOMMAND) {
            UINT cmd = static_cast<UINT>(cwp->wParam) & 0xFFF0u;
            if (cmd == SC_MINIMIZE) {
                notifyPreMinimize(hwnd);
            } else if (cmd == SC_RESTORE && (IsIconic(hwnd) || GetPropW(hwnd, kPropWasMinimized) != nullptr)) {
                tryCloakOnRestore(hwnd);
            }
        } else if (cwp->message == WM_SHOWWINDOW) {
            if (cwp->wParam == TRUE && cwp->lParam == 0) {
                if (GetPropW(hwnd, kPropWasMinimized) != nullptr) {
                    tryCloakOnRestore(hwnd);
                } else if (GetPropW(hwnd, kPropOpenedOnce) == nullptr && IsEligibleTopLevelWindow(hwnd)) {
                    SuppressTransitionsInProcess(hwnd);
                    if (SetCloakInProcess(hwnd, true)) {
                        SetPropW(hwnd, kPropCloaked, reinterpret_cast<HANDLE>(1));
                        SetPropW(hwnd, kPropOpenedOnce, reinterpret_cast<HANDLE>(1));
                        PostMessageW(g_shared.hostHwnd, g_shared.wmHookShow, reinterpret_cast<WPARAM>(hwnd), 1);
                    }
                }
            } else if (cwp->wParam == FALSE && cwp->lParam == 0) {
                RemovePropW(hwnd, kPropWasMinimized);
                if (GetPropW(hwnd, kPropOpenedOnce) != nullptr) {
                    RemovePropW(hwnd, kPropOpenedOnce);
                }
            }
        } else if (cwp->message == WM_WINDOWPOSCHANGING && cwp->lParam != 0) {
            const auto* pos = reinterpret_cast<const WINDOWPOS*>(cwp->lParam);
            if (!(pos->flags & SWP_NOMOVE) && pos->x <= -10000 && pos->y <= -10000) {
                // Window about to move to iconic minimized coordinates (-32000, -32000)
                // (fires on taskbar-click minimize, Win+Down, ShowWindowAsync(SW_MINIMIZE), etc.!)
                notifyPreMinimize(hwnd);
            } else if ((pos->flags & SWP_SHOWWINDOW) && !IsWindowVisible(hwnd)) {
                if (GetPropW(hwnd, kPropOpenedOnce) == nullptr && IsEligibleTopLevelWindow(hwnd)) {
                    SuppressTransitionsInProcess(hwnd);
                    if (SetCloakInProcess(hwnd, true)) {
                        SetPropW(hwnd, kPropCloaked, reinterpret_cast<HANDLE>(1));
                        SetPropW(hwnd, kPropOpenedOnce, reinterpret_cast<HANDLE>(1));
                        PostMessageW(g_shared.hostHwnd, g_shared.wmHookShow, reinterpret_cast<WPARAM>(hwnd), 1);
                    }
                }
            } else if ((GetPropW(hwnd, kPropWasMinimized) != nullptr || IsIconic(hwnd)) &&
                       !(pos->flags & SWP_HIDEWINDOW) &&
                       !(pos->flags & SWP_NOMOVE) && pos->x > -10000 && pos->y > -10000) {
                // Minimized window genuinely moving from iconic coords back onto desktop -> cloak before frame 0!
                tryCloakOnRestore(hwnd);
            }
        } else if (cwp->message == WM_NCDESTROY) {
            RemovePropW(hwnd, kPropCloaked);
            RemovePropW(hwnd, kPropOpenedOnce);
            RemovePropW(hwnd, kPropWasMinimized);
        }
    }

    return CallNextHookEx(nullptr, nCode, wp, lp);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}

WINVFX_HOOK_API BOOL WINAPI WinVfxHook_Install(HWND hostHwnd, UINT wmHookShow, UINT wmSetCloak) {
    if (g_shared.callWndHook) return TRUE;
    if (!hostHwnd || !IsWindow(hostHwnd) || !g_hModule) return FALSE;

    g_shared.hostHwnd = hostHwnd;
    g_shared.hostPid = GetCurrentProcessId();
    g_shared.wmHookShow = wmHookShow;
    g_shared.wmSetCloak = wmSetCloak;
    InterlockedExchange(&g_shared.enabled, 1);

    g_shared.callWndHook = SetWindowsHookExW(WH_CALLWNDPROC, CallWndProcHook, g_hModule, 0);
    if (!g_shared.callWndHook) {
        InterlockedExchange(&g_shared.enabled, 0);
        g_shared.hostHwnd = nullptr;
        return FALSE;
    }
    return TRUE;
}

WINVFX_HOOK_API void WINAPI WinVfxHook_Uninstall() {
    InterlockedExchange(&g_shared.enabled, 0);
    if (g_shared.callWndHook) {
        // FIRST broadcast uncloak WHILE the hook is still attached so every cloaked window uncloaks!
        if (g_shared.wmSetCloak != 0) {
            DWORD_PTR res = 0;
            SendMessageTimeoutW(HWND_BROADCAST, g_shared.wmSetCloak, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &res);
        }
        UnhookWindowsHookEx(g_shared.callWndHook);
        g_shared.callWndHook = nullptr;
        // THEN nudge desktop windows with a no-op message so they unload the DLL promptly
        SendNotifyMessageW(HWND_BROADCAST, WM_NULL, 0, 0);
    }
    g_shared.hostHwnd = nullptr;
    g_shared.hostPid = 0;
}

WINVFX_HOOK_API void WINAPI WinVfxHook_SetEnabled(BOOL enabled) {
    InterlockedExchange(&g_shared.enabled, enabled ? 1 : 0);
    if (!enabled && g_shared.wmSetCloak != 0) {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(HWND_BROADCAST, g_shared.wmSetCloak, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &res);
    }
}
