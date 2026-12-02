#include "platform/WindowFilter.h"
#include "common/Types.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <cwctype>
#include <filesystem>

namespace winvfx {

std::wstring WindowFilter::ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return s;
}

std::wstring WindowFilter::GetWindowTitle(HWND hwnd) {
    if (!IsWindow(hwnd)) return {};
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0 || len > 512) return {};
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(static_cast<size_t>(std::max(0, copied)));
    return buf;
}

std::wstring WindowFilter::GetWindowClassName(HWND hwnd) {
    if (!IsWindow(hwnd)) return {};
    wchar_t buf[256]{};
    int copied = GetClassNameW(hwnd, buf, static_cast<int>(_countof(buf)));
    return std::wstring(buf, static_cast<size_t>(std::max(0, copied)));
}

std::wstring WindowFilter::GetWindowProcessName(HWND hwnd) {
    if (!IsWindow(hwnd)) return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return {};

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};

    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    std::wstring result;
    if (QueryFullProcessImageNameW(proc, 0, path, &size)) {
        result = ToLower(std::filesystem::path(path).filename().wstring());
    }
    CloseHandle(proc);
    return result;
}

bool WindowFilter::IsExcludedClassName(const std::wstring& cls) {
    static const wchar_t* kExcluded[] = {
        L"WinVfxOverlayClass",
        L"WinVfxTrayClass",
        L"WinVfxSettingsClass",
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
        L"Chrome_WidgetWin_0"
    };
    for (const wchar_t* ex : kExcluded) {
        if (cls == ex) return true;
    }
    return false;
}

bool WindowFilter::IsExcludedProcessName(const std::wstring& procNameLower) {
    return procNameLower == L"msedgewebview2.exe" ||
           procNameLower == L"searchhost.exe" ||
           procNameLower == L"startmenuexperiencehost.exe" ||
           procNameLower == L"shellexperiencehost.exe" ||
           procNameLower == L"textinputhost.exe" ||
           procNameLower == L"lockapp.exe";
}

bool WindowFilter::IsTrackableAppWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return false;

    if (!IsWindowVisible(hwnd)) return false;
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return false;

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);

    if (style & WS_CHILD) return false;
    if (exStyle & WS_EX_TOOLWINDOW) return false;
    if (exStyle & WS_EX_NOACTIVATE) return false;

    // Owned popups/dialogs aren't primary taskbar windows unless explicitly marked WS_EX_APPWINDOW
    if (GetWindow(hwnd, GW_OWNER) != nullptr && !(exStyle & WS_EX_APPWINDOW)) {
        return false;
    }

    // Skip cloaked windows (UWP suspended background apps, other virtual desktops)
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    std::wstring cls = GetWindowClassName(hwnd);
    if (cls.empty() || IsExcludedClassName(cls)) return false;

    std::wstring proc = GetWindowProcessName(hwnd);
    if (!proc.empty() && IsExcludedProcessName(proc)) return false;

    // Skip tiny invisible helper windows (when not iconic)
    if (!IsIconic(hwnd)) {
        RECT r{};
        if (!GetDwmBounds(hwnd, r)) return false;
        if ((r.right - r.left) < 120 || (r.bottom - r.top) < 80) return false;
    }

    return true;
}

bool WindowFilter::IsFullscreenAppActive() {
    // Only check true D3D exclusive fullscreen (NOT QUNS_BUSY, which our own topmost overlay can trigger!)
    QUERY_USER_NOTIFICATION_STATE state{};
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        if (state == QUNS_RUNNING_D3D_FULL_SCREEN) {
            return true;
        }
    }

    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindow(fg)) return false;

    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid == GetCurrentProcessId()) return false;

    std::wstring cls = GetWindowClassName(fg);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd") {
        return false;
    }

    LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
    // Borderless fullscreen check: covers entire monitor AND has no standard titlebar/thickframe
    if ((style & WS_CAPTION) == 0 && (style & WS_THICKFRAME) == 0) {
        RECT wr{};
        if (GetWindowRect(fg, &wr)) {
            HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{ sizeof(mi) };
            if (GetMonitorInfoW(mon, &mi)) {
                if (wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
                    wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace winvfx
