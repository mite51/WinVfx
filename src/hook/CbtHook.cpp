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
    HHOOK cbtHook;
    HHOOK getMsgHook;
    HWND  hostHwnd;
    DWORD hostPid;
    LONG  enabled;
    UINT  wmHookShow;
    UINT  wmSetCloak;
};

#pragma data_seg(".shared")
SharedHookState g_shared = { 0x56465834u, nullptr, nullptr, nullptr, nullptr, 0, 0, 0, 0 };
#pragma data_seg()
#pragma comment(linker, "/SECTION:.shared,RWS")

static HMODULE g_hModule = nullptr;
static constexpr wchar_t kPropCloaked[] = L"WinVfx_CloakedByHook";
static constexpr wchar_t kPropOpenedOnce[] = L"WinVfx_OpenedOnce";
static constexpr wchar_t kPropWasMinimized[] = L"WinVfx_WasMinimized";
static constexpr wchar_t kPropPreCloseSent[] = L"WinVfx_PreCloseSent";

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
                    (_wcsicmp(base, L"TextInputHost.exe") == 0) ||
                    (_wcsicmp(base, L"LockApp.exe") == 0);
    s_cached = excluded ? 1 : 0;
    return excluded;
}

bool IsKnownAppClassFast(const wchar_t* cls) {
    if (!cls || cls[0] == L'\0') return false;
    return wcscmp(cls, L"ApplicationFrameWindow") == 0 ||
           wcscmp(cls, L"Chrome_WidgetWin_1") == 0 ||
           wcscmp(cls, L"MozillaWindowClass") == 0 ||
           wcscmp(cls, L"CASCADIA_HOSTING_WINDOW_CLASS") == 0 ||
           wcscmp(cls, L"XamlWindow") == 0 ||
           wcscmp(cls, L"SDL_app") == 0;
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

    // Accept standard caption+sysmenu windows, known modern app classes (including SDL_app),
    // AND borderless custom-chrome app windows (Steam, Discord, Spotify, frameless Electron/Qt)
    // that carry WS_MINIMIZEBOX / WS_MAXIMIZEBOX or explicit WS_EX_APPWINDOW!
    bool hasCaptionMenu = ((style & (WS_CAPTION | WS_SYSMENU)) == (WS_CAPTION | WS_SYSMENU));
    bool hasAppChromeFlags = ((style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) != 0) ||
                             ((exStyle & WS_EX_APPWINDOW) != 0);
    return hasCaptionMenu || hasAppChromeFlags || IsKnownAppClassFast(cls);
}

bool IsHostAlive() {
    return (g_shared.enabled != 0) && (g_shared.hostHwnd != nullptr) && IsWindow(g_shared.hostHwnd);
}

// Synchronously cloak a restoring window before DWM draws frame 0 (border/shadow or black CEF rect)
void TryCloakOnRestore(HWND target) {
    RemovePropW(target, kPropWasMinimized);
    RemovePropW(target, kPropPreCloseSent);
    if (GetPropW(target, kPropCloaked) == nullptr && IsEligibleTopLevelWindow(target)) {
        SuppressTransitionsInProcess(target);
        if (SetCloakInProcess(target, true)) {
            SetPropW(target, kPropCloaked, reinterpret_cast<HANDLE>(1));
            PostMessageW(g_shared.hostHwnd, g_shared.wmHookShow, reinterpret_cast<WPARAM>(target), 2);
        }
    }
}

// Synchronously notify WinVfx right BEFORE a window moves off-screen on Minimize so frame 0 of Genie
// is committed, GPU-flushed, and DwmFlush()'d on top BEFORE DWM hides the real window!
void NotifyPreMinimize(HWND target) {
    if (GetPropW(target, kPropWasMinimized) != nullptr) return;
    if (!IsEligibleTopLevelWindow(target)) return;
    SetPropW(target, kPropWasMinimized, reinterpret_cast<HANDLE>(1));
    DWORD_PTR res = 0;
    SendMessageTimeoutW(g_shared.hostHwnd, g_shared.wmHookShow,
                        reinterpret_cast<WPARAM>(target), 3,
                        SMTO_ABORTIFHUNG | SMTO_NORMAL, 65, &res);
}

bool IsApplicationFrameWindowFast(HWND hwnd) {
    wchar_t cls[64]{};
    return GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, L"ApplicationFrameWindow") == 0;
}

// Synchronously notify WinVfx right BEFORE a visible window closes or hides-to-tray so frame 0
// of Voxel Teleport is committed, GPU-flushed, and DwmFlush()'d on top BEFORE DWM removes the window!
// (Fires on WM_SHOWWINDOW(FALSE) / SWP_HIDEWINDOW — AFTER any "Save changes?" WM_CLOSE dialog.)
void NotifyPreClose(HWND target) {
    if (GetPropW(target, kPropPreCloseSent) != nullptr) return;
    if (GetPropW(target, kPropWasMinimized) != nullptr) return;
    if (GetPropW(target, kPropCloaked) != nullptr) return;
    if (!IsWindowVisible(target) || IsIconic(target)) return;
    if (!IsEligibleTopLevelWindow(target)) return;
    SetPropW(target, kPropPreCloseSent, reinterpret_cast<HANDLE>(1));
    DWORD_PTR res = 0;
    SendMessageTimeoutW(g_shared.hostHwnd, g_shared.wmHookShow,
                        reinterpret_cast<WPARAM>(target), 4,
                        SMTO_ABORTIFHUNG | SMTO_NORMAL, 65, &res);
}

// Synchronously cloak a newly opening or un-hiding (from tray) window before DWM draws frame 0
void TryCloakOnOpen(HWND target) {
    RemovePropW(target, kPropPreCloseSent);
    if (GetPropW(target, kPropOpenedOnce) != nullptr) return;
    if (!IsEligibleTopLevelWindow(target)) return;
    SuppressTransitionsInProcess(target);
    if (SetCloakInProcess(target, true)) {
        SetPropW(target, kPropCloaked, reinterpret_cast<HANDLE>(1));
        SetPropW(target, kPropOpenedOnce, reinterpret_cast<HANDLE>(1));
        PostMessageW(g_shared.hostHwnd, g_shared.wmHookShow, reinterpret_cast<WPARAM>(target), 1);
    }
}

// WH_GETMESSAGE hook: catches POSTED WM_CLOSE / WM_SYSCOMMAND(SC_CLOSE) on UWP
// ApplicationFrameWindow BEFORE ApplicationFrameHost.exe dispatches WM_CLOSE and cloaks it!
LRESULT CALLBACK GetMsgHookProc(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HC_ACTION && wp == PM_REMOVE && lp != 0 &&
        GetCurrentProcessId() != g_shared.hostPid && !IsExcludedCurrentProcess()) {
        const auto* msg = reinterpret_cast<const MSG*>(lp);
        if (msg->hwnd != nullptr &&
            (msg->message == WM_CLOSE ||
             (msg->message == WM_SYSCOMMAND && (static_cast<UINT>(msg->wParam) & 0xFFF0u) == SC_CLOSE))) {
            if (IsHostAlive() && IsApplicationFrameWindowFast(msg->hwnd)) {
                NotifyPreClose(msg->hwnd);
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wp, lp);
}

// WH_CBT hook: ONLY handles HCBT_MINMAX, which fires synchronously in-process BEFORE win32k
// toggles WS_MINIMIZE, BEFORE WM_NCACTIVATE/WM_NCPAINT, and BEFORE WM_WINDOWPOSCHANGING!
// (Never touches HCBT_CREATEWND, avoiding Pitfall #7.)
LRESULT CALLBACK CbtHookProc(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HCBT_MINMAX && wp != 0 && GetCurrentProcessId() != g_shared.hostPid && !IsExcludedCurrentProcess()) {
        HWND hwnd = reinterpret_cast<HWND>(wp);
        if (IsHostAlive()) {
            UINT sw = LOWORD(lp);
            if (sw == SW_MINIMIZE || sw == SW_SHOWMINIMIZED || sw == SW_FORCEMINIMIZE || sw == SW_SHOWMINNOACTIVE) {
                NotifyPreMinimize(hwnd);
            } else if ((sw == SW_RESTORE || sw == SW_SHOWNORMAL || sw == SW_SHOWMAXIMIZED || sw == SW_SHOWDEFAULT) &&
                       (IsIconic(hwnd) || GetPropW(hwnd, kPropWasMinimized) != nullptr)) {
                TryCloakOnRestore(hwnd);
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wp, lp);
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
        if (!IsHostAlive()) {
            if (GetPropW(hwnd, kPropCloaked) != nullptr) {
                SetCloakInProcess(hwnd, false);
                RemovePropW(hwnd, kPropCloaked);
            }
            return CallNextHookEx(nullptr, nCode, wp, lp);
        }

        // 3. Track minimize state via harmless metadata prop (NEVER leaves window masked/cloaked while minimized!)
        if (cwp->message == WM_SIZE) {
            if (cwp->wParam == SIZE_MINIMIZED && IsEligibleTopLevelWindow(hwnd)) {
                SetPropW(hwnd, kPropWasMinimized, reinterpret_cast<HANDLE>(1));
            } else if ((cwp->wParam == SIZE_RESTORED || cwp->wParam == SIZE_MAXIMIZED) &&
                       GetPropW(hwnd, kPropWasMinimized) != nullptr) {
                RemovePropW(hwnd, kPropWasMinimized);
            }
        } else if (cwp->message == WM_QUERYOPEN) {
            // Fires BEFORE win32k clears WS_MINIMIZE and BEFORE WM_WINDOWPOSCHANGING on taskbar restore!
            if (IsIconic(hwnd) || GetPropW(hwnd, kPropWasMinimized) != nullptr) {
                TryCloakOnRestore(hwnd);
            }
        } else if (cwp->message == WM_SYSCOMMAND) {
            UINT cmd = static_cast<UINT>(cwp->wParam) & 0xFFF0u;
            if (cmd == SC_MINIMIZE) {
                NotifyPreMinimize(hwnd);
            } else if (cmd == SC_RESTORE && (IsIconic(hwnd) || GetPropW(hwnd, kPropWasMinimized) != nullptr)) {
                TryCloakOnRestore(hwnd);
            } else if (cmd == SC_CLOSE && IsApplicationFrameWindowFast(hwnd)) {
                // UWP ApplicationFrameHost cloaks the window INSIDE WM_CLOSE before SW_HIDE!
                NotifyPreClose(hwnd);
            }
        } else if (cwp->message == WM_CLOSE) {
            if (IsApplicationFrameWindowFast(hwnd)) {
                NotifyPreClose(hwnd);
            }
        } else if (cwp->message == WM_SHOWWINDOW) {
            if (cwp->wParam == TRUE && cwp->lParam == 0) {
                if (GetPropW(hwnd, kPropWasMinimized) != nullptr || IsIconic(hwnd)) {
                    TryCloakOnRestore(hwnd);
                } else {
                    TryCloakOnOpen(hwnd);
                }
            } else if (cwp->wParam == FALSE && cwp->lParam == 0) {
                NotifyPreClose(hwnd);
                RemovePropW(hwnd, kPropWasMinimized);
                if (GetPropW(hwnd, kPropOpenedOnce) != nullptr) {
                    RemovePropW(hwnd, kPropOpenedOnce);
                }
            }
        } else if (cwp->message == WM_WINDOWPOSCHANGING && cwp->lParam != 0) {
            const auto* pos = reinterpret_cast<const WINDOWPOS*>(cwp->lParam);
            if (!(pos->flags & SWP_NOMOVE) && pos->x <= -10000 && pos->y <= -10000) {
                // Window about to move to iconic minimized coordinates (-32000, -32000)
                NotifyPreMinimize(hwnd);
            } else if (pos->flags & SWP_HIDEWINDOW) {
                // Window about to hide (DestroyWindow or hide-to-tray) -> sync frame 0 BEFORE DWM removes it!
                NotifyPreClose(hwnd);
                RemovePropW(hwnd, kPropWasMinimized);
                if (GetPropW(hwnd, kPropOpenedOnce) != nullptr) {
                    RemovePropW(hwnd, kPropOpenedOnce);
                }
            } else if ((pos->flags & SWP_SHOWWINDOW) && GetPropW(hwnd, kPropOpenedOnce) == nullptr) {
                // Catches both ShowWindow(SW_SHOW) and CreateWindowExW(..., WS_VISIBLE, ...)
                TryCloakOnOpen(hwnd);
            } else if (!IsIconic(hwnd) &&
                       !(pos->flags & SWP_HIDEWINDOW) &&
                       !(pos->flags & SWP_NOMOVE) && pos->x > -10000 && pos->y > -10000) {
                // Genuine Restore: WS_MINIMIZE is already cleared (!IsIconic), so this can NEVER
                // false-trigger during Minimize! Also check current GetWindowRect <= -10000 so even
                // windows that were ALREADY minimized before WinVfx started get cloaked on 1st restore!
                bool wasIconic = (GetPropW(hwnd, kPropWasMinimized) != nullptr);
                if (!wasIconic) {
                    RECT curRect{};
                    if (GetWindowRect(hwnd, &curRect) && curRect.left <= -10000 && curRect.top <= -10000) {
                        wasIconic = true;
                    }
                }
                if (wasIconic) {
                    TryCloakOnRestore(hwnd);
                }
            }
        } else if (cwp->message == WM_DESTROY) {
            NotifyPreClose(hwnd);
        } else if (cwp->message == WM_NCDESTROY) {
            RemovePropW(hwnd, kPropCloaked);
            RemovePropW(hwnd, kPropOpenedOnce);
            RemovePropW(hwnd, kPropWasMinimized);
            RemovePropW(hwnd, kPropPreCloseSent);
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
    if (!hostHwnd || !IsWindow(hostHwnd) || !g_hModule) return FALSE;

    // CRITICAL: Never short-circuit on a stale g_shared.callWndHook left behind if a previous
    // WinVfx.exe was force-killed (Stop-Process / taskkill / crash) while desktop processes kept
    // WinVfxHook64.dll's .shared section alive in RAM! Only skip if THIS live process + hostHwnd
    // already owns the installed hooks.
    DWORD curPid = GetCurrentProcessId();
    if (g_shared.callWndHook && g_shared.hostPid == curPid && g_shared.hostHwnd == hostHwnd) {
        return TRUE;
    }

    // Clear any stale hook handles from a previous terminated host before installing fresh hooks
    if (g_shared.getMsgHook) {
        UnhookWindowsHookEx(g_shared.getMsgHook);
        g_shared.getMsgHook = nullptr;
    }
    if (g_shared.cbtHook) {
        UnhookWindowsHookEx(g_shared.cbtHook);
        g_shared.cbtHook = nullptr;
    }
    if (g_shared.callWndHook) {
        UnhookWindowsHookEx(g_shared.callWndHook);
        g_shared.callWndHook = nullptr;
    }

    g_shared.hostHwnd = hostHwnd;
    g_shared.hostPid = curPid;
    g_shared.wmHookShow = wmHookShow;
    g_shared.wmSetCloak = wmSetCloak;
    InterlockedExchange(&g_shared.enabled, 1);

    g_shared.callWndHook = SetWindowsHookExW(WH_CALLWNDPROC, CallWndProcHook, g_hModule, 0);
    if (!g_shared.callWndHook) {
        InterlockedExchange(&g_shared.enabled, 0);
        g_shared.hostHwnd = nullptr;
        g_shared.hostPid = 0;
        return FALSE;
    }

    // Companion WH_CBT hook (HCBT_MINMAX) + WH_GETMESSAGE hook (posted UWP WM_CLOSE)
    g_shared.cbtHook = SetWindowsHookExW(WH_CBT, CbtHookProc, g_hModule, 0);
    g_shared.getMsgHook = SetWindowsHookExW(WH_GETMESSAGE, GetMsgHookProc, g_hModule, 0);
    return TRUE;
}

WINVFX_HOOK_API void WINAPI WinVfxHook_Uninstall() {
    InterlockedExchange(&g_shared.enabled, 0);
    if (g_shared.callWndHook || g_shared.cbtHook || g_shared.getMsgHook) {
        // FIRST broadcast uncloak WHILE the hooks are still attached so every cloaked window uncloaks!
        if (g_shared.wmSetCloak != 0) {
            DWORD_PTR res = 0;
            SendMessageTimeoutW(HWND_BROADCAST, g_shared.wmSetCloak, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &res);
        }
        if (g_shared.getMsgHook) {
            UnhookWindowsHookEx(g_shared.getMsgHook);
            g_shared.getMsgHook = nullptr;
        }
        if (g_shared.cbtHook) {
            UnhookWindowsHookEx(g_shared.cbtHook);
            g_shared.cbtHook = nullptr;
        }
        if (g_shared.callWndHook) {
            UnhookWindowsHookEx(g_shared.callWndHook);
            g_shared.callWndHook = nullptr;
        }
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
