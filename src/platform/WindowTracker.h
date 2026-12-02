#pragma once

#include "common/Types.h"
#include <windows.h>
#include <chrono>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace winvfx {

struct WindowEventCallbacks {
    std::function<void(HWND)> onTracked;
    std::function<void(HWND)> onForeground;
    std::function<void(HWND, const RECT&, const std::wstring&, const std::wstring&)> onOpen;
    std::function<void(HWND, const RECT&, const std::wstring&, const std::wstring&)> onClose;
    std::function<void(HWND, const RECT&, const std::wstring&, const std::wstring&)> onMinimize;
    std::function<void(HWND, const RECT&, const std::wstring&, const std::wstring&)> onRestore;
    std::function<void(HWND, const RECT&, const RECT&, bool, const std::wstring&, const std::wstring&)> onMaximizeToggle;
    std::function<void(HWND)> onPreMaximizeIntent;
    std::function<void(HWND, const RECT&, const std::wstring&, const std::wstring&)> onPreCloseIntent;
    std::function<void(HWND)> onWindowCreatedPreMask;
};

class WindowTracker {
public:
    WindowTracker() = default;
    ~WindowTracker();

    bool Start(WindowEventCallbacks callbacks);
    void Stop();

    // Called from TrayApp when Windows shell fires HSHELL_WINDOWCREATED
    void OnShellWindowCreated(HWND hwnd);

    // Called from TrayApp when WinVfxHook64.dll synchronously cloaks a newly showing app window
    void OnHookWindowShown(HWND hwnd);

    // Pure in-memory lookup (safe to call during synchronous SendMessageTimeout from target process)
    bool GetCachedWindowInfo(HWND hwnd, RECT& outBounds, std::wstring& outTitle, std::wstring& outProc) const;

    // Periodic housekeeping (prune dead windows, refresh titles/bounds)
    void Tick();

private:
    struct TrackedInfo {
        RECT lastBounds{};
        bool isMinimized = false;
        bool isMaximized = false;
        bool closeEmitted = false;
        std::wstring title;
        std::wstring procName;
        std::chrono::steady_clock::time_point lastEventTime{};
    };

    static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                      LONG idObject, LONG idChild, DWORD dwEventThread, DWORD dwmsEventTime);
    static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wp, LPARAM lp);

    void HandleEvent(DWORD event, HWND hwnd);
    void HandleMouseClick(WPARAM wp, POINT pt);
    void RegisterExistingWindows();
    void TrackWindow(HWND hwnd, bool emitOpen);

    static WindowTracker* s_instance_;
    WindowEventCallbacks cb_{};
    std::vector<HWINEVENTHOOK> hooks_;
    HHOOK mouseHook_ = nullptr;
    HWND lastCaptionClickHwnd_ = nullptr;
    POINT lastCaptionClickPt_{};
    DWORD lastCaptionClickTick_ = 0;
    HWND lastUwpCloseDownHwnd_ = nullptr;
    std::unordered_map<HWND, TrackedInfo> tracked_;
    std::unordered_set<HWND> seenEver_;
    std::chrono::steady_clock::time_point startupTime_{};
    std::chrono::steady_clock::time_point lastUncloakBurstWindow_{};
    int uncloaksInBurst_ = 0;
};

} // namespace winvfx
