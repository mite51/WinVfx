#include "platform/WindowMasker.h"

#include <dwmapi.h>
#include <vector>

namespace winvfx {

WindowMasker::~WindowMasker() {
    RestoreAll();
}

bool WindowMasker::MaskWindow(HWND hwnd, BYTE alpha) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    std::lock_guard lock(mtx_);
    auto it = masked_.find(hwnd);
    if (it == masked_.end()) {
        MaskState st{};
        st.originalExStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        st.maskedAt = std::chrono::steady_clock::now();

        if (st.originalExStyle & WS_EX_LAYERED) {
            st.hadLayeredAttrs = GetLayeredWindowAttributes(
                hwnd, &st.originalKey, &st.originalAlpha, &st.originalFlags) != 0;
            // If WinVfxHook64.dll pre-masked this window before our posted message arrived,
            // its alpha is already 0 — record original non-layered style & alpha=255!
            if (st.hadLayeredAttrs && st.originalAlpha == 0) {
                st.originalExStyle &= ~WS_EX_LAYERED;
                st.originalAlpha = 255;
                st.hadLayeredAttrs = false;
            } else if (!st.hadLayeredAttrs) {
                // Window uses UpdateLayeredWindow (per-pixel alpha) without LWA_ALPHA — skip masking!
                return false;
            }
        } else {
            SetLastError(0);
            LONG_PTR prev = SetWindowLongPtrW(hwnd, GWL_EXSTYLE, st.originalExStyle | WS_EX_LAYERED);
            if (prev == 0 && GetLastError() != 0) {
                return false; // Likely UIPI (elevated window)
            }
        }

        if (!SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA)) {
            if (!(st.originalExStyle & WS_EX_LAYERED)) {
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, st.originalExStyle);
            }
            return false;
        }
        masked_.emplace(hwnd, st);
        return true;
    } else {
        it->second.maskedAt = std::chrono::steady_clock::now();
        LONG_PTR curEx = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (!(curEx & WS_EX_LAYERED)) {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, curEx | WS_EX_LAYERED);
        }
        return SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA) != 0;
    }
}

bool WindowMasker::EnforceMaskZero(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    LONG_PTR curEx = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    BYTE curAlpha = 255;
    DWORD curFlags = 0;
    bool layeredOk = (curEx & WS_EX_LAYERED) != 0 &&
                     GetLayeredWindowAttributes(hwnd, nullptr, &curAlpha, &curFlags) &&
                     curAlpha == 0;
    if (layeredOk) return false; // Already cleanly masked at 0

    if (!(curEx & WS_EX_LAYERED)) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, curEx | WS_EX_LAYERED);
    }
    SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
    return true; // Had to re-clamp!
}

void WindowMasker::ApplyRestoreUnlocked(HWND hwnd, const MaskState& st) {
    if (!IsWindow(hwnd)) return;

    if (st.originalExStyle & WS_EX_LAYERED) {
        if (st.hadLayeredAttrs) {
            SetLayeredWindowAttributes(hwnd, st.originalKey, st.originalAlpha, st.originalFlags);
        } else {
            SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        }
    } else {
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, st.originalExStyle);
        if (IsWindowVisible(hwnd)) {
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
    if (IsWindowVisible(hwnd)) {
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
    }
}

void WindowMasker::RegisterHookCloaked(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    std::lock_guard lock(mtx_);
    hookCloaked_[hwnd] = std::chrono::steady_clock::now();
}

bool WindowMasker::IsHookCloaked(HWND hwnd) const {
    std::lock_guard lock(mtx_);
    return hookCloaked_.find(hwnd) != hookCloaked_.end();
}

void WindowMasker::UnmaskWindow(HWND hwnd) {
    MaskState st{};
    bool foundMask = false;
    bool foundCloak = false;
    {
        std::lock_guard lock(mtx_);
        auto it = masked_.find(hwnd);
        if (it != masked_.end()) {
            st = it->second;
            masked_.erase(it);
            foundMask = true;
        }
        auto cit = hookCloaked_.find(hwnd);
        if (cit != hookCloaked_.end()) {
            hookCloaked_.erase(cit);
            foundCloak = true;
        }
    }
    if (foundMask) {
        ApplyRestoreUnlocked(hwnd, st);
    }
    if (foundCloak && wmSetCloak_ != 0 && IsWindow(hwnd)) {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(hwnd, wmSetCloak_, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &res);
    }
}

bool WindowMasker::IsMasked(HWND hwnd) const {
    std::lock_guard lock(mtx_);
    return masked_.find(hwnd) != masked_.end() || hookCloaked_.find(hwnd) != hookCloaked_.end();
}

bool WindowMasker::SuppressNativeTransitions(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    {
        std::lock_guard lock(mtx_);
        if (suppressedDwm_.count(hwnd) > 0) return true;
    }
    BOOL disable = TRUE;
    HRESULT hr = DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
    if (SUCCEEDED(hr)) {
        std::lock_guard lock(mtx_);
        suppressedDwm_.insert(hwnd);
        return true;
    }
    return false;
}

void WindowMasker::RestoreNativeTransitions(HWND hwnd) {
    bool had = false;
    {
        std::lock_guard lock(mtx_);
        had = suppressedDwm_.erase(hwnd) > 0;
    }
    if (had && IsWindow(hwnd)) {
        BOOL disable = FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
    }
}

void WindowMasker::CheckWatchdog(std::chrono::milliseconds maxAge) {
    std::vector<std::pair<HWND, MaskState>> expired;
    std::vector<HWND> expiredCloaks;
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard lock(mtx_);
        for (auto it = masked_.begin(); it != masked_.end(); ) {
            if (!IsWindow(it->first)) {
                it = masked_.erase(it);
            } else if (IsIconic(it->first) || !IsWindowVisible(it->first)) {
                // Pre-masked minimized or hidden-to-tray window (e.g. Steam): keep timestamp fresh
                // so the 1.6s safety watchdog starts counting the instant it actually shows!
                it->second.maskedAt = now;
                ++it;
            } else if ((now - it->second.maskedAt) > maxAge) {
                expired.emplace_back(it->first, it->second);
                it = masked_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = hookCloaked_.begin(); it != hookCloaked_.end(); ) {
            if (!IsWindow(it->first)) {
                it = hookCloaked_.erase(it);
            } else if ((now - it->second) > maxAge) {
                expiredCloaks.push_back(it->first);
                it = hookCloaked_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& [hwnd, st] : expired) {
        ApplyRestoreUnlocked(hwnd, st);
    }
    if (wmSetCloak_ != 0) {
        for (HWND hwnd : expiredCloaks) {
            if (IsWindow(hwnd)) {
                DWORD_PTR res = 0;
                SendMessageTimeoutW(hwnd, wmSetCloak_, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &res);
            }
        }
    }
}

void WindowMasker::SetGlobalWindowAnimationsSuppressed(bool suppress) {
    std::lock_guard lock(mtx_);
    if (suppress) {
        if (globalAnimModified_) return;
        ANIMATIONINFO ai{ sizeof(ai) };
        if (SystemParametersInfoW(SPI_GETANIMATION, sizeof(ai), &ai, 0)) {
            originalMinAnimate_ = ai.iMinAnimate;
            if (ai.iMinAnimate != 0) {
                ai.iMinAnimate = 0;
                if (SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, 0)) {
                    globalAnimModified_ = true;
                }
            }
        }
    } else {
        if (!globalAnimModified_) return;
        ANIMATIONINFO ai{ sizeof(ai) };
        ai.iMinAnimate = originalMinAnimate_;
        SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, 0);
        globalAnimModified_ = false;
    }
}

void WindowMasker::RestoreAll() {
    std::unordered_map<HWND, MaskState> toUnmask;
    std::unordered_map<HWND, std::chrono::steady_clock::time_point> toUncloak;
    std::unordered_set<HWND> toRestoreDwm;
    bool restoreGlobalAnim = false;
    int origAnim = 1;
    {
        std::lock_guard lock(mtx_);
        toUnmask.swap(masked_);
        toUncloak.swap(hookCloaked_);
        toRestoreDwm.swap(suppressedDwm_);
        if (globalAnimModified_) {
            restoreGlobalAnim = true;
            origAnim = originalMinAnimate_;
            globalAnimModified_ = false;
        }
    }

    for (auto& [hwnd, st] : toUnmask) {
        ApplyRestoreUnlocked(hwnd, st);
    }
    if (wmSetCloak_ != 0) {
        for (auto& [hwnd, _] : toUncloak) {
            if (IsWindow(hwnd)) {
                DWORD_PTR res = 0;
                SendMessageTimeoutW(hwnd, wmSetCloak_, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &res);
            }
        }
    }
    for (HWND hwnd : toRestoreDwm) {
        if (IsWindow(hwnd)) {
            BOOL disable = FALSE;
            DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
        }
    }
    if (restoreGlobalAnim) {
        ANIMATIONINFO ai{ sizeof(ai) };
        ai.iMinAnimate = origAnim;
        SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, 0);
    }
}

void WindowMasker::ForgetWindow(HWND hwnd) {
    std::lock_guard lock(mtx_);
    masked_.erase(hwnd);
    hookCloaked_.erase(hwnd);
    suppressedDwm_.erase(hwnd);
}

} // namespace winvfx
