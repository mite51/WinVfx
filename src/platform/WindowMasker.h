#pragma once

#include <windows.h>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace winvfx {

class WindowMasker {
public:
    WindowMasker() = default;
    ~WindowMasker();

    WindowMasker(const WindowMasker&) = delete;
    WindowMasker& operator=(const WindowMasker&) = delete;

    // Configure registered message used to cloak/uncloak windows in-process via WinVfxHook64.dll.
    void SetCloakMessage(UINT wmSetCloak) { wmSetCloak_ = wmSetCloak; }

    // Record a window that WinVfxHook64.dll already cloaked synchronously via DWMWA_CLOAK=TRUE.
    void RegisterHookCloaked(HWND hwnd);
    bool IsHookCloaked(HWND hwnd) const;

    // Mask window visually via WS_EX_LAYERED + LWA_ALPHA (0 = invisible).
    // Returns false if window is elevated (UIPI) or invalid.
    bool MaskWindow(HWND hwnd, BYTE alpha = 0);

    // Defensive check during active animations: if a stubborn app (e.g. WinUI/WPF startup)
    // strips WS_EX_LAYERED or resets alpha != 0 mid-transition, immediately re-clamp to 0!
    bool EnforceMaskZero(HWND hwnd);

    // Restore original extended style and layered opacity cleanly.
    void UnmaskWindow(HWND hwnd);

    // Thread-safe check so FrameCache never overwrites a crisp snapshot while masked.
    bool IsMasked(HWND hwnd) const;

    // Suppress Windows built-in DWM open/close/minimize/maximize animations per HWND.
    bool SuppressNativeTransitions(HWND hwnd);
    void RestoreNativeTransitions(HWND hwnd);

    // Temporarily disable global Windows window animations (SPI_SETANIMATION iMinAnimate=0)
    // so brand-new windows don't play DWM's built-in 250ms open fade before our hook fires.
    // Always restored faithfully on RestoreAll() / pause / exit / crash!
    void SetGlobalWindowAnimationsSuppressed(bool suppress);

    // Watchdog: force-unmask any window stuck masked longer than maxAge.
    void CheckWatchdog(std::chrono::milliseconds maxAge = std::chrono::milliseconds(1600));

    // Failsafe panic restore: unmask all windows & restore all DWM transition flags.
    void RestoreAll();

    // Remove dead HWNDs from bookkeeping.
    void ForgetWindow(HWND hwnd);

private:
    struct MaskState {
        LONG_PTR originalExStyle = 0;
        BYTE originalAlpha = 255;
        COLORREF originalKey = 0;
        DWORD originalFlags = 0;
        bool hadLayeredAttrs = false;
        std::chrono::steady_clock::time_point maskedAt{};
    };

    void ApplyRestoreUnlocked(HWND hwnd, const MaskState& state);

    mutable std::mutex mtx_;
    std::unordered_map<HWND, MaskState> masked_;
    std::unordered_map<HWND, std::chrono::steady_clock::time_point> hookCloaked_;
    std::unordered_set<HWND> suppressedDwm_;
    UINT wmSetCloak_ = 0;
    bool globalAnimModified_ = false;
    int originalMinAnimate_ = 1;
};

} // namespace winvfx
