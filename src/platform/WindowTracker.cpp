#include "platform/WindowTracker.h"
#include "platform/WindowFilter.h"

#include <algorithm>
#include <cmath>

namespace winvfx {

WindowTracker* WindowTracker::s_instance_ = nullptr;

WindowTracker::~WindowTracker() {
    Stop();
}

bool WindowTracker::Start(WindowEventCallbacks callbacks) {
    Stop();
    cb_ = std::move(callbacks);
    s_instance_ = this;
    startupTime_ = std::chrono::steady_clock::now();

    RegisterExistingWindows();

    const DWORD events[] = {
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_MINIMIZESTART,
        EVENT_SYSTEM_MINIMIZEEND,
        EVENT_OBJECT_CREATE,
        EVENT_OBJECT_SHOW,
        EVENT_OBJECT_HIDE,
        EVENT_OBJECT_DESTROY,
        EVENT_OBJECT_LOCATIONCHANGE,
        EVENT_OBJECT_UNCLOAKED
    };

    for (DWORD ev : events) {
        HWINEVENTHOOK h = SetWinEventHook(
            ev, ev, nullptr, &WindowTracker::WinEventProc,
            0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (h) {
            hooks_.push_back(h);
        }
    }

    mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, &WindowTracker::LowLevelMouseProc, GetModuleHandleW(nullptr), 0);
    return !hooks_.empty();
}

void WindowTracker::Stop() {
    if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
    }
    for (HWINEVENTHOOK h : hooks_) {
        UnhookWinEvent(h);
    }
    hooks_.clear();
    tracked_.clear();
    seenEver_.clear();
    if (s_instance_ == this) {
        s_instance_ = nullptr;
    }
}

void WindowTracker::RegisterExistingWindows() {
    // EnumWindows walks top-to-bottom in Z-order; register in reverse order so the
    // most recently used / topmost windows stay hot in FrameCache's LRU pool!
    std::vector<HWND> initial;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<HWND>*>(lp);
        if (WindowFilter::IsTrackableAppWindow(hwnd)) {
            list->push_back(hwnd);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&initial));

    for (auto it = initial.rbegin(); it != initial.rend(); ++it) {
        TrackWindow(*it, false);
    }
}

bool WindowTracker::GetCachedWindowInfo(HWND hwnd, RECT& outBounds, std::wstring& outTitle, std::wstring& outProc) const {
    auto it = tracked_.find(hwnd);
    if (it == tracked_.end()) return false;
    outBounds = it->second.lastBounds;
    outTitle = it->second.title;
    outProc = it->second.procName;
    return outBounds.right > outBounds.left && outBounds.bottom > outBounds.top;
}

void WindowTracker::OnHookWindowShown(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    auto it = tracked_.find(hwnd);
    if (it != tracked_.end()) {
        // Re-opening a hidden-to-tray window (e.g. Steam)
        it->second.closeEmitted = false;
        it->second.isMinimized = false;
        GetDwmBounds(hwnd, it->second.lastBounds);
        it->second.title = WindowFilter::GetWindowTitle(hwnd);
        if (cb_.onOpen) {
            cb_.onOpen(hwnd, it->second.lastBounds, it->second.title, it->second.procName);
        }
        return;
    }
    TrackWindow(hwnd, true);
}

void WindowTracker::OnShellWindowCreated(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (tracked_.find(hwnd) != tracked_.end()) return;
    if (seenEver_.find(hwnd) != seenEver_.end()) return;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return;

    std::wstring cls = WindowFilter::GetWindowClassName(hwnd);
    if (cls.empty() || WindowFilter::IsExcludedClassName(cls)) return;

    std::wstring proc = WindowFilter::GetWindowProcessName(hwnd);
    if (!proc.empty() && WindowFilter::IsExcludedProcessName(proc)) return;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return;

    // Even if momentarily cloaked or still sizing on HSHELL_WINDOWCREATED, track & emit Open —
    // TransitionOrchestrator's non-blocking pending-open queue will wait for its first valid DWM frame!
    TrackWindow(hwnd, true);
}

void WindowTracker::TrackWindow(HWND hwnd, bool emitOpen) {
    bool firstTimeSeen = seenEver_.insert(hwnd).second;

    TrackedInfo info{};
    info.isMinimized = IsIconic(hwnd) != 0;
    info.isMaximized = IsZoomed(hwnd) != 0;
    if (!info.isMinimized) {
        GetDwmBounds(hwnd, info.lastBounds);
    }
    info.title = WindowFilter::GetWindowTitle(hwnd);
    info.procName = WindowFilter::GetWindowProcessName(hwnd);
    info.lastEventTime = std::chrono::steady_clock::now();

    tracked_[hwnd] = info;

    if (cb_.onTracked) {
        cb_.onTracked(hwnd);
    }
    if (emitOpen && firstTimeSeen && !info.isMinimized && cb_.onOpen) {
        cb_.onOpen(hwnd, info.lastBounds, info.title, info.procName);
    }
}

void CALLBACK WindowTracker::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
                                          LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!s_instance_ || !hwnd) return;
    const bool isSystemWindowEvent =
        (event == EVENT_SYSTEM_FOREGROUND ||
         event == EVENT_SYSTEM_MINIMIZESTART ||
         event == EVENT_SYSTEM_MINIMIZEEND);
    if (!isSystemWindowEvent && (idObject != OBJID_WINDOW || idChild != CHILDID_SELF)) return;
    s_instance_->HandleEvent(event, hwnd);
}

LRESULT CALLBACK WindowTracker::LowLevelMouseProc(int nCode, WPARAM wp, LPARAM lp) {
    // Fast-path: ignore mouse moves & everything except left button down/up (zero cursor latency!)
    if (nCode == HC_ACTION && s_instance_ && (wp == WM_LBUTTONUP || wp == WM_LBUTTONDOWN)) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
        if (ms && !(ms->flags & LLMHF_INJECTED)) {
            s_instance_->HandleMouseClick(wp, ms->pt);
        }
    }
    return CallNextHookEx(nullptr, nCode, wp, lp);
}

void WindowTracker::HandleMouseClick(WPARAM wp, POINT pt) {
    if (!cb_.onPreMaximizeIntent && !cb_.onPreCloseIntent) return;

    HWND hit = WindowFromPoint(pt);
    if (!hit) {
        if (wp == WM_LBUTTONUP) lastUwpCloseDownHwnd_ = nullptr;
        return;
    }
    HWND root = GetAncestor(hit, GA_ROOT);
    if (!root || IsIconic(root)) {
        if (wp == WM_LBUTTONUP) lastUwpCloseDownHwnd_ = nullptr;
        return;
    }

    auto it = tracked_.find(root);
    if (it == tracked_.end()) {
        if (wp == WM_LBUTTONUP) lastUwpCloseDownHwnd_ = nullptr;
        return;
    }

    RECT r{};
    if (!GetDwmBounds(root, r)) {
        if (wp == WM_LBUTTONUP) lastUwpCloseDownHwnd_ = nullptr;
        return;
    }

    UINT dpi = GetDpiForWindow(root);
    float s = dpi > 0 ? std::clamp(static_cast<float>(dpi) / 96.0f, 1.0f, 3.0f) : 1.0f;

    int topBand = r.top + static_cast<int>(44.0f * s);
    if (pt.y < r.top || pt.y > topBand) {
        if (wp == WM_LBUTTONUP) lastUwpCloseDownHwnd_ = nullptr;
        return;
    }

    // UWP ApplicationFrameWindow caption 'X' Close button: ApplicationFrameTitleBarWindow handles
    // the X click directly and cloaks the window BEFORE posting WM_CLOSE. Commit Voxel Teleport
    // frame 0 right on WM_LBUTTONUP (verified paired with WM_LBUTTONDOWN on the same X button)
    // BEFORE the click reaches ApplicationFrameHost.exe!
    if (cb_.onPreCloseIntent) {
        int closeLeft = r.right - static_cast<int>(46.0f * s);
        int closeBottom = r.top + static_cast<int>(40.0f * s);
        bool inCloseBtn = (pt.x >= closeLeft && pt.x <= r.right && pt.y <= closeBottom);
        if (wp == WM_LBUTTONDOWN) {
            if (inCloseBtn && WindowFilter::GetWindowClassName(root) == L"ApplicationFrameWindow") {
                lastUwpCloseDownHwnd_ = root;
            } else {
                lastUwpCloseDownHwnd_ = nullptr;
            }
        } else if (wp == WM_LBUTTONUP) {
            bool matched = (lastUwpCloseDownHwnd_ == root && inCloseBtn);
            lastUwpCloseDownHwnd_ = nullptr;
            if (matched) {
                cb_.onPreCloseIntent(root, r, it->second.title, it->second.procName);
                return;
            }
        }
    }

    if (!cb_.onPreMaximizeIntent) return;

    // Only windows with WS_MAXIMIZEBOX (or already zoomed) can maximize/unmaximize
    LONG_PTR style = GetWindowLongPtrW(root, GWL_STYLE);
    if (!(style & WS_MAXIMIZEBOX) && !IsZoomed(root)) return;

    if (wp == WM_LBUTTONUP) {
        // Standard Windows 11 Maximize / Restore caption button zone (between Minimize and Close)
        int maxLeft = r.right - static_cast<int>(98.0f * s);
        int maxRight = r.right - static_cast<int>(46.0f * s);
        if (pt.x >= maxLeft && pt.x <= maxRight) {
            cb_.onPreMaximizeIntent(root);
        }
    } else if (wp == WM_LBUTTONDOWN) {
        // Titlebar double-click zone (left of caption buttons)
        int capLeft = r.left + static_cast<int>(40.0f * s);
        int capRight = r.right - static_cast<int>(145.0f * s);
        int capBottom = r.top + static_cast<int>(36.0f * s);
        if (pt.x >= capLeft && pt.x <= capRight && pt.y <= capBottom) {
            DWORD nowTick = GetTickCount();
            bool sameWin = (root == lastCaptionClickHwnd_);
            bool withinTime = (nowTick - lastCaptionClickTick_) <= GetDoubleClickTime();
            bool withinDist = (std::abs(pt.x - lastCaptionClickPt_.x) <= 6 &&
                               std::abs(pt.y - lastCaptionClickPt_.y) <= 6);
            if (sameWin && withinTime && withinDist) {
                lastCaptionClickHwnd_ = nullptr;
                cb_.onPreMaximizeIntent(root);
            } else {
                lastCaptionClickHwnd_ = root;
                lastCaptionClickPt_ = pt;
                lastCaptionClickTick_ = nowTick;
            }
        }
    }
}

void WindowTracker::HandleEvent(DWORD event, HWND hwnd) {
    auto now = std::chrono::steady_clock::now();
    auto it = tracked_.find(hwnd);

    switch (event) {
    case EVENT_OBJECT_CREATE: {
        // Pre-mask genuine newly created top-level app windows BEFORE ShowWindow() makes them visible!
        if (!cb_.onWindowCreatedPreMask) break;
        if (it != tracked_.end() || seenEver_.find(hwnd) != seenEver_.end()) break;
        if ((now - startupTime_) <= std::chrono::milliseconds(600)) break;

        if (!IsWindow(hwnd) || IsIconic(hwnd)) break;
        if (GetAncestor(hwnd, GA_ROOT) != hwnd) break;

        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (style & WS_CHILD) break;
        // Never pre-mask toolwindows, popups, noactivate windows, or apps already using WS_EX_LAYERED
        if (exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED)) break;
        if (GetWindow(hwnd, GW_OWNER) != nullptr && !(exStyle & WS_EX_APPWINDOW)) break;

        std::wstring cls = WindowFilter::GetWindowClassName(hwnd);
        if (cls.empty() || WindowFilter::IsExcludedClassName(cls)) break;

        std::wstring proc = WindowFilter::GetWindowProcessName(hwnd);
        if (!proc.empty() && WindowFilter::IsExcludedProcessName(proc)) break;

        bool isAppLike = ((style & (WS_CAPTION | WS_SYSMENU)) == (WS_CAPTION | WS_SYSMENU)) ||
                         ((style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) != 0) ||
                         ((exStyle & WS_EX_APPWINDOW) != 0) ||
                         cls == L"ApplicationFrameWindow" ||
                         cls == L"Chrome_WidgetWin_1" ||
                         cls == L"MozillaWindowClass" ||
                         cls == L"CASCADIA_HOSTING_WINDOW_CLASS" ||
                         cls == L"SDL_app";
        if (isAppLike) {
            cb_.onWindowCreatedPreMask(hwnd);
        }
        break;
    }

    case EVENT_SYSTEM_FOREGROUND: {
        bool pastStartupGrace = (now - startupTime_) > std::chrono::milliseconds(600);
        if (it == tracked_.end()) {
            if (WindowFilter::IsTrackableAppWindow(hwnd)) {
                // Brand-new Win11 / Electron / WinUI windows often skip initial SHOW (while cloaked or 0x0)
                // and first become trackable right when they take foreground!
                bool neverSeen = (seenEver_.find(hwnd) == seenEver_.end());
                TrackWindow(hwnd, pastStartupGrace && neverSeen);
                it = tracked_.find(hwnd);
            }
        }
        if (it != tracked_.end()) {
            it->second.closeEmitted = false;
            it->second.title = WindowFilter::GetWindowTitle(hwnd);
            if (!IsIconic(hwnd)) {
                GetDwmBounds(hwnd, it->second.lastBounds);
                it->second.isMinimized = false;
                it->second.isMaximized = IsZoomed(hwnd) != 0;
            }
            if (cb_.onForeground) cb_.onForeground(hwnd);
        }
        break;
    }

    case EVENT_OBJECT_UNCLOAKED: {
        bool pastStartupGrace = (now - startupTime_) > std::chrono::milliseconds(600);
        if (it == tracked_.end()) {
            if (WindowFilter::IsTrackableAppWindow(hwnd)) {
                // Only count REAL trackable top-level app windows toward virtual-desktop-switch burst detection
                // (so UWP launches like Calculator whose XAML/CoreWindow children uncloak don't false-trigger!)
                if ((now - lastUncloakBurstWindow_) > std::chrono::milliseconds(100)) {
                    lastUncloakBurstWindow_ = now;
                    uncloaksInBurst_ = 1;
                } else {
                    uncloaksInBurst_++;
                }
                bool isDesktopSwitchBurst = (uncloaksInBurst_ >= 4);
                bool neverSeen = (seenEver_.find(hwnd) == seenEver_.end());
                TrackWindow(hwnd, pastStartupGrace && neverSeen && !isDesktopSwitchBurst);
            }
        }
        break;
    }

    case EVENT_OBJECT_SHOW: {
        if (it == tracked_.end()) {
            if (WindowFilter::IsTrackableAppWindow(hwnd)) {
                TrackWindow(hwnd, true);
            }
        } else {
            bool wasHiddenToTray = it->second.closeEmitted;
            it->second.closeEmitted = false;
            if (!IsIconic(hwnd)) {
                GetDwmBounds(hwnd, it->second.lastBounds);
                it->second.isMinimized = false;
                it->second.isMaximized = IsZoomed(hwnd) != 0;
                it->second.title = WindowFilter::GetWindowTitle(hwnd);
                if (wasHiddenToTray && cb_.onOpen) {
                    cb_.onOpen(hwnd, it->second.lastBounds, it->second.title, it->second.procName);
                }
            }
        }
        break;
    }

    case EVENT_SYSTEM_MINIMIZESTART: {
        if (it == tracked_.end()) {
            if (WindowFilter::IsTrackableAppWindow(hwnd)) {
                TrackWindow(hwnd, false);
                it = tracked_.find(hwnd);
            }
        }
        if (it != tracked_.end() && !it->second.isMinimized) {
            it->second.isMinimized = true;
            it->second.lastEventTime = now;
            if (it->second.lastBounds.right > it->second.lastBounds.left && cb_.onMinimize) {
                cb_.onMinimize(hwnd, it->second.lastBounds, it->second.title, it->second.procName);
            }
        }
        break;
    }

    case EVENT_SYSTEM_MINIMIZEEND: {
        if (it != tracked_.end()) {
            it->second.isMinimized = false;
            it->second.lastEventTime = now;
            RECT targetRect = it->second.lastBounds;
            if (GetDwmBounds(hwnd, targetRect)) {
                it->second.lastBounds = targetRect;
            }
            it->second.isMaximized = IsZoomed(hwnd) != 0;
            it->second.title = WindowFilter::GetWindowTitle(hwnd);
            if (targetRect.right > targetRect.left && cb_.onRestore) {
                cb_.onRestore(hwnd, targetRect, it->second.title, it->second.procName);
            }
        }
        break;
    }

    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_DESTROY: {
        if (it != tracked_.end()) {
            // Do not treat minimize as a Close event
            bool isMinimizing = it->second.isMinimized || (IsWindow(hwnd) && IsIconic(hwnd));
            if (!isMinimizing && !it->second.closeEmitted) {
                it->second.closeEmitted = true;
                if (it->second.lastBounds.right > it->second.lastBounds.left && cb_.onClose) {
                    cb_.onClose(hwnd, it->second.lastBounds, it->second.title, it->second.procName);
                }
            }
            if (event == EVENT_OBJECT_DESTROY || !IsWindow(hwnd)) {
                tracked_.erase(it);
                seenEver_.erase(hwnd);
            }
        }
        break;
    }

    case EVENT_OBJECT_LOCATIONCHANGE: {
        if (it == tracked_.end()) return;
        if (it->second.isMinimized || IsIconic(hwnd)) return;

        RECT newRect{};
        if (!GetDwmBounds(hwnd, newRect)) return;
        int newW = newRect.right - newRect.left;
        int newH = newRect.bottom - newRect.top;
        if (newW < 120 || newH < 80) return;

        bool newMax = IsZoomed(hwnd) != 0;
        if (newMax != it->second.isMaximized) {
            RECT oldRect = it->second.lastBounds;
            it->second.isMaximized = newMax;
            it->second.lastBounds = newRect;

            int dw = std::abs((newRect.right - newRect.left) - (oldRect.right - oldRect.left));
            int dh = std::abs((newRect.bottom - newRect.top) - (oldRect.bottom - oldRect.top));
            if (oldRect.right > oldRect.left && (dw > 32 || dh > 32) && cb_.onMaximizeToggle) {
                cb_.onMaximizeToggle(hwnd, oldRect, newRect, newMax, it->second.title, it->second.procName);
            }
        } else {
            it->second.lastBounds = newRect;
        }
        break;
    }

    default:
        break;
    }
}

void WindowTracker::Tick() {
    for (auto it = tracked_.begin(); it != tracked_.end(); ) {
        if (!IsWindow(it->first)) {
            seenEver_.erase(it->first);
            it = tracked_.erase(it);
        } else {
            if (!it->second.isMinimized && IsWindowVisible(it->first) && !IsIconic(it->first)) {
                it->second.title = WindowFilter::GetWindowTitle(it->first);
            }
            ++it;
        }
    }
    for (auto it = seenEver_.begin(); it != seenEver_.end(); ) {
        if (!IsWindow(*it)) it = seenEver_.erase(it);
        else ++it;
    }
}

} // namespace winvfx
