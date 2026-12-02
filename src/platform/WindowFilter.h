#pragma once

#include <windows.h>
#include <string>

namespace winvfx {

class WindowFilter {
public:
    static bool IsTrackableAppWindow(HWND hwnd);
    static bool IsExcludedClassName(const std::wstring& className);
    static bool IsExcludedProcessName(const std::wstring& procNameLower);
    static bool IsFullscreenAppActive();
    static std::wstring GetWindowTitle(HWND hwnd);
    static std::wstring GetWindowClassName(HWND hwnd);
    static std::wstring GetWindowProcessName(HWND hwnd);
    static std::wstring ToLower(std::wstring s);
};

} // namespace winvfx
