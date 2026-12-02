#include "app/SettingsDialog.h"

#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace winvfx {

namespace {

constexpr wchar_t kSettingsClassName[] = L"WinVfxSettingsClass";

constexpr int kClientW = 740;
constexpr int kClientH = 556;
constexpr int kSidebarW = 216;

constexpr COLORREF kColBg = RGB(255, 255, 255);
constexpr COLORREF kColSidebar = RGB(244, 245, 248);
constexpr COLORREF kColDivider = RGB(224, 227, 234);
constexpr COLORREF kColAccent = RGB(0, 120, 212);
constexpr COLORREF kColSelFill = RGB(228, 240, 252);
constexpr COLORREF kColText = RGB(28, 32, 38);
constexpr COLORREF kColMuted = RGB(104, 112, 124);
constexpr COLORREF kColCheckBorder = RGB(136, 144, 158);
constexpr UINT_PTR kNavSubclassId = 1;

enum ControlId : int {
    IDC_NAV_LIST = 2001,

    // All Settings
    IDC_SLIDER_SPEED = 2101,
    IDC_CHK_ENABLED,
    IDC_CHK_GENIE_MIN_RESTORE,
    IDC_CHK_PAUSE_FULLSCREEN,
    IDC_CHK_ANIM_OPEN,
    IDC_CHK_ANIM_CLOSE,
    IDC_CHK_ANIM_MINIMIZE,
    IDC_CHK_ANIM_RESTORE,
    IDC_CHK_ANIM_MAXIMIZE,
    IDC_BTN_RELOAD_SHADERS,
    IDC_BTN_RESTORE_ALL,
    IDC_BTN_RESET_DEFAULTS,

    // Mac / Genie
    IDC_SLIDER_GENIE_PINCH = 2210,
    IDC_SLIDER_GENIE_SHEEN,

    // Glass Shatter
    IDC_SLIDER_SHATTER_COUNT = 2220,
    IDC_SLIDER_SHATTER_SPREAD,

    // Portal / Wormhole
    IDC_SLIDER_PORTAL_TWIST = 2230,
    IDC_SLIDER_PORTAL_GLOW,

    // Fire / Ember Burn
    IDC_CHK_FIRE_TOP_DOWN = 2240,
    IDC_CMB_FIRE_EMBER_MOTION,
    IDC_SLIDER_FIRE_AREA,
    IDC_SLIDER_FIRE_WIDTH,
    IDC_SLIDER_FIRE_EMBERS,
    IDC_SLIDER_FIRE_SHIMMER,

    // Elastic Morph
    IDC_SLIDER_MORPH_SCALE = 2250,
    IDC_SLIDER_MORPH_OVERSHOOT,

    // Accent/muted static IDs for custom coloring
    IDC_STATIC_MUTED_BASE = 2500,
    IDC_STATIC_MUTED_MAX = 2599,
    IDC_STATIC_VALUE_BASE = 2600,
    IDC_STATIC_VALUE_MAX = 2699
};

void FormatSpeedText(float sec, wchar_t* buf, size_t count) {
    int ms = static_cast<int>(std::round(sec * 1000.0f));
    swprintf_s(buf, count, L"%d ms  (%.2f s)", ms, sec);
}

void FormatBurnAreaText(float area, wchar_t* buf, size_t count) {
    const wchar_t* tag = L"Normal";
    if (area < 0.70f) tag = L"Short";
    else if (area > 1.35f) tag = L"Tall";
    swprintf_s(buf, count, L"%ls  (%.2fx)", tag, area);
}

} // namespace

SettingsDialog::SettingsDialog(AppConfig& config, SettingsCallbacks callbacks)
    : config_(config), cb_(std::move(callbacks)) {}

SettingsDialog::~SettingsDialog() {
    Close();
}

int SettingsDialog::S(int px) const {
    return MulDiv(px, static_cast<int>(dpi_), 96);
}

void SettingsDialog::CreateFontsAndBrushes() {
    DestroyFontsAndBrushes();

    auto makeFont = [&](int pt, int weight) {
        return CreateFontW(
            -MulDiv(pt, static_cast<int>(dpi_), 72),
            0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    };

    fontTitle_ = makeFont(14, FW_SEMIBOLD);
    fontSection_ = makeFont(10, FW_SEMIBOLD);
    fontBody_ = makeFont(10, FW_NORMAL);
    fontBodyBold_ = makeFont(10, FW_SEMIBOLD);
    fontMuted_ = makeFont(9, FW_NORMAL);

    brushBg_ = CreateSolidBrush(kColBg);
    brushSidebar_ = CreateSolidBrush(kColSidebar);
}

void SettingsDialog::DestroyFontsAndBrushes() {
    auto del = [](auto& handle) {
        if (handle) {
            DeleteObject(handle);
            handle = nullptr;
        }
    };
    del(fontTitle_);
    del(fontSection_);
    del(fontBody_);
    del(fontBodyBold_);
    del(fontMuted_);
    del(brushBg_);
    del(brushSidebar_);
}

void SettingsDialog::Show(HICON appIcon) {
    if (appIcon) {
        appIcon_ = appIcon;
    }

    if (hwnd_ && IsWindow(hwnd_)) {
        RefreshFromConfig();
        ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
        return;
    }

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = &SettingsDialog::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = appIcon_;
    wc.hIconSm = appIcon_;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kSettingsClassName;
    RegisterClassExW(&wc);

    // Determine target monitor & DPI under the cursor
    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);

    dpi_ = 96;
    if (HWND desktop = GetDesktopWindow()) {
        UINT sysDpi = GetDpiForWindow(desktop);
        if (sysDpi >= 96) dpi_ = sysDpi;
    }

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT rc{ 0, 0, S(kClientW), S(kClientH) };
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi_);
    int winW = rc.right - rc.left;
    int winH = rc.bottom - rc.top;
    int posX = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
    int posY = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2;

    hwnd_ = CreateWindowExW(
        0, kSettingsClassName, L"WinVfx Settings",
        style, posX, posY, winW, winH,
        nullptr, nullptr, hInst, this);
    if (!hwnd_) return;

    UINT actualDpi = GetDpiForWindow(hwnd_);
    if (actualDpi >= 96 && actualDpi != dpi_) {
        dpi_ = actualDpi;
        CreateFontsAndBrushes();
        RECT rc2{ 0, 0, S(kClientW), S(kClientH) };
        AdjustWindowRectExForDpi(&rc2, style, FALSE, 0, dpi_);
        int w2 = rc2.right - rc2.left;
        int h2 = rc2.bottom - rc2.top;
        int x2 = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w2) / 2;
        int y2 = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h2) / 2;
        SetWindowPos(hwnd_, nullptr, x2, y2, w2, h2, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    if (appIcon_) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIcon_));
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIcon_));
    }

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    SetForegroundWindow(hwnd_);
}

void SettingsDialog::Close() {
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    navList_ = nullptr;
    pageControls_.clear();
    sliders_.clear();
    DestroyFontsAndBrushes();
}

void SettingsDialog::RefreshFromConfig() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (navList_) {
        InvalidateRect(navList_, nullptr, TRUE);
    }
    BuildRightPanel(currentPage_);
}

void SettingsDialog::PopulateNavList() {
    if (!navList_) return;
    SendMessageW(navList_, LB_RESETCONTENT, 0, 0);
    SendMessageW(navList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"All Settings"));
    SendMessageW(navList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Mac / Genie"));
    SendMessageW(navList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Glass Shatter"));
    SendMessageW(navList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Portal / Wormhole"));
    SendMessageW(navList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fire / Ember Burn"));
    SendMessageW(navList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Elastic Morph"));
    SendMessageW(navList_, LB_SETITEMHEIGHT, 0, S(38));
    SendMessageW(navList_, LB_SETCURSEL, static_cast<WPARAM>(currentPage_), 0);
}

void SettingsDialog::SelectPage(Page page) {
    currentPage_ = page;
    if (navList_) {
        SendMessageW(navList_, LB_SETCURSEL, static_cast<WPARAM>(page), 0);
        InvalidateRect(navList_, nullptr, TRUE);
    }
    BuildRightPanel(page);
}

void SettingsDialog::ClearRightPanel() {
    for (HWND ctrl : pageControls_) {
        if (ctrl && IsWindow(ctrl)) {
            DestroyWindow(ctrl);
        }
    }
    pageControls_.clear();
    sliders_.clear();
}

HWND SettingsDialog::AddLabel(const wchar_t* text, int x, int y, int w, int h, HFONT font, DWORD extraStyle, int id) {
    HWND ctrl = CreateWindowExW(
        0, L"STATIC", text,
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX | extraStyle,
        S(x), S(y), S(w), S(h),
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (ctrl) {
        SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        pageControls_.push_back(ctrl);
    }
    return ctrl;
}

HWND SettingsDialog::AddCheckbox(const wchar_t* text, int x, int y, int w, int h, int id, bool checked) {
    HWND ctrl = CreateWindowExW(
        0, L"BUTTON", text,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        S(x), S(y), S(w), S(h),
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (ctrl) {
        SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(fontBody_), FALSE);
        SendMessageW(ctrl, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
        pageControls_.push_back(ctrl);
    }
    return ctrl;
}

HWND SettingsDialog::AddButton(const wchar_t* text, int x, int y, int w, int h, int id) {
    HWND ctrl = CreateWindowExW(
        0, L"BUTTON", text,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        S(x), S(y), S(w), S(h),
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (ctrl) {
        SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(fontBody_), FALSE);
        pageControls_.push_back(ctrl);
    }
    return ctrl;
}

HWND SettingsDialog::AddComboBox(const wchar_t* label, int x, int y, int w, int id,
                                 const std::vector<const wchar_t*>& items, int selectedIndex) {
    int labelW = 156;
    AddLabel(label, x, y + 4, labelW, 22, fontBodyBold_);
    HWND ctrl = CreateWindowExW(
        0, L"COMBOBOX", nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
        S(x + labelW + 8), S(y), S(w - labelW - 8), S(200),
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (ctrl) {
        SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(fontBody_), FALSE);
        for (const wchar_t* item : items) {
            SendMessageW(ctrl, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        }
        int clamped = std::clamp(selectedIndex, 0, static_cast<int>(items.size()) - 1);
        SendMessageW(ctrl, CB_SETCURSEL, static_cast<WPARAM>(clamped), 0);
        pageControls_.push_back(ctrl);
    }
    return ctrl;
}

SettingsDialog::SliderBinding SettingsDialog::AddSliderRow(
    const wchar_t* title, const wchar_t* minHint, const wchar_t* maxHint,
    int x, int y, int w, int sliderId,
    int minVal, int maxVal, int curVal, int tickFreq,
    const wchar_t* initialValueText) {

    int valId = IDC_STATIC_VALUE_BASE + static_cast<int>(sliders_.size());
    int mutedBase = IDC_STATIC_MUTED_BASE + static_cast<int>(sliders_.size()) * 2;

    AddLabel(title, x, y, w - 150, 22, fontBodyBold_);
    HWND valLbl = AddLabel(initialValueText, x + w - 150, y, 150, 22, fontBodyBold_, SS_RIGHT, valId);

    HWND slider = CreateWindowExW(
        0, TRACKBAR_CLASSW, nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ | TBS_AUTOTICKS,
        S(x - 4), S(y + 24), S(w + 8), S(32),
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(sliderId)), GetModuleHandleW(nullptr), nullptr);
    if (slider) {
        SendMessageW(slider, TBM_SETRANGE, TRUE, MAKELPARAM(minVal, maxVal));
        SendMessageW(slider, TBM_SETTICFREQ, tickFreq, 0);
        SendMessageW(slider, TBM_SETPAGESIZE, 0, std::max(1, tickFreq / 2));
        SendMessageW(slider, TBM_SETPOS, TRUE, std::clamp(curVal, minVal, maxVal));
        pageControls_.push_back(slider);
    }

    AddLabel(minHint, x, y + 56, w / 2, 18, fontMuted_, 0, mutedBase);
    AddLabel(maxHint, x + w / 2, y + 56, w / 2, 18, fontMuted_, SS_RIGHT, mutedBase + 1);

    SliderBinding b{ slider, valLbl, sliderId };
    sliders_.push_back(b);
    return b;
}

void SettingsDialog::UpdateValueLabel(int sliderId, const wchar_t* text) {
    for (const auto& b : sliders_) {
        if (b.controlId == sliderId && b.valueLabel) {
            SetWindowTextW(b.valueLabel, text);
            return;
        }
    }
}

void SettingsDialog::BuildRightPanel(Page page) {
    updatingControls_ = true;
    ClearRightPanel();

    const int rx = kSidebarW + 26;
    const int rw = kClientW - kSidebarW - 52;
    wchar_t valBuf[64]{};

    switch (page) {
    case Page::AllSettings: {
        AddLabel(L"All Settings", rx, 20, rw, 28, fontTitle_);
        auto enabledPrimary = config_.EnabledPrimaryEffects();
        wchar_t subBuf[160]{};
        if (enabledPrimary.empty()) {
            swprintf_s(subBuf, L"Check one or more effects in the list on the left to enable transitions.");
        } else if (enabledPrimary.size() == 1) {
            swprintf_s(subBuf, L"1 effect checked in the list — check multiple effects to pick randomly.");
        } else {
            swprintf_s(subBuf, L"%zu effects checked — a random active effect is picked for each transition.",
                       enabledPrimary.size());
        }
        AddLabel(subBuf, rx, 50, rw, 20, fontMuted_, 0, IDC_STATIC_MUTED_BASE + 80);

        // First setting: Speed slider (goes very slow up to 4.00s for close visual inspection!)
        int curMs = std::clamp(static_cast<int>(std::round(config_.durationSec * 1000.0f)), 100, 4000);
        FormatSpeedText(config_.durationSec, valBuf, _countof(valBuf));
        AddSliderRow(
            L"Transition Speed (Duration)",
            L"0.10 s  (Fast)",
            L"4.00 s  (Ultra Slow — Inspect)",
            rx, 86, rw, IDC_SLIDER_SPEED,
            100, 4000, curMs, 500, valBuf);

        AddLabel(L"General", rx, 178, rw, 22, fontSection_);
        AddCheckbox(L"Enable WinVfx Transitions", rx, 204, rw, 24, IDC_CHK_ENABLED, config_.enabled);
        AddCheckbox(L"Keep Mac / Genie for Minimize && Restore (hybrid mode)",
                    rx, 232, rw, 24, IDC_CHK_GENIE_MIN_RESTORE, config_.genieForMinRestore);
        AddCheckbox(L"Auto-Pause in Fullscreen Games",
                    rx, 260, rw, 24, IDC_CHK_PAUSE_FULLSCREEN, config_.pauseOnFullscreen);

        AddLabel(L"Animated Window Events", rx, 300, rw, 22, fontSection_);
        AddCheckbox(L"Open", rx, 326, 180, 24, IDC_CHK_ANIM_OPEN, config_.animateOpen);
        AddCheckbox(L"Close", rx + 210, 326, 180, 24, IDC_CHK_ANIM_CLOSE, config_.animateClose);
        AddCheckbox(L"Minimize", rx, 354, 180, 24, IDC_CHK_ANIM_MINIMIZE, config_.animateMinimize);
        AddCheckbox(L"Restore", rx + 210, 354, 180, 24, IDC_CHK_ANIM_RESTORE, config_.animateRestore);
        AddCheckbox(L"Maximize / Unmaximize (Elastic Morph)", rx, 382, rw, 24, IDC_CHK_ANIM_MAXIMIZE, config_.animateMaximize);

        AddButton(L"Reload HLSL Shaders", rx, 492, 154, 32, IDC_BTN_RELOAD_SHADERS);
        AddButton(L"Restore All Windows", rx + 166, 492, 154, 32, IDC_BTN_RESTORE_ALL);
        AddButton(L"Reset Defaults", rx + rw - 122, 492, 122, 32, IDC_BTN_RESET_DEFAULTS);
        break;
    }

    case Page::MacGenie: {
        AddLabel(L"Mac / Genie", rx, 20, rw, 28, fontTitle_);
        AddLabel(L"Curved S-funnel warp that smoothly slides windows into their taskbar anchor.",
                 rx, 50, rw, 20, fontMuted_, 0, IDC_STATIC_MUTED_BASE + 80);

        int pinchPct = std::clamp(static_cast<int>(std::round(config_.genie.pinchPhase * 100.0f)), 30, 85);
        swprintf_s(valBuf, L"%d%%", pinchPct);
        AddSliderRow(
            L"Funnel Pinch Timing",
            L"30%  (Snappy Pinch)",
            L"85%  (Gradual Funnel)",
            rx, 92, rw, IDC_SLIDER_GENIE_PINCH,
            30, 85, pinchPct, 10, valBuf);

        int sheenPct = std::clamp(static_cast<int>(std::round(config_.genie.sheen * 100.0f)), 0, 35);
        swprintf_s(valBuf, L"%d%%", sheenPct);
        AddSliderRow(
            L"Plastic Fold Sheen",
            L"0%  (Matte)",
            L"35%  (Glossy)",
            rx, 184, rw, IDC_SLIDER_GENIE_SHEEN,
            0, 35, sheenPct, 5, valBuf);
        break;
    }

    case Page::GlassShatter: {
        AddLabel(L"Glass Shatter", rx, 20, rw, 28, fontTitle_);
        AddLabel(L"3D Voronoi crystalline fracture with beveled glints and magnetic reassembly.",
                 rx, 50, rw, 20, fontMuted_, 0, IDC_STATIC_MUTED_BASE + 80);

        int count = std::clamp(static_cast<int>(std::round(config_.shatter.shardCount)), 40, 260);
        swprintf_s(valBuf, L"%d shards", count);
        AddSliderRow(
            L"Shard Density",
            L"40  (Large Panes)",
            L"260  (Fine Crystal)",
            rx, 92, rw, IDC_SLIDER_SHATTER_COUNT,
            40, 260, count, 20, valBuf);

        int spreadPct = std::clamp(static_cast<int>(std::round(config_.shatter.spread * 100.0f)), 40, 200);
        swprintf_s(valBuf, L"%.2fx", config_.shatter.spread);
        AddSliderRow(
            L"Explosion && Gravity Spread",
            L"0.40x  (Gentle)",
            L"2.00x  (Explosive)",
            rx, 184, rw, IDC_SLIDER_SHATTER_SPREAD,
            40, 200, spreadPct, 20, valBuf);
        break;
    }

    case Page::PortalWormhole: {
        AddLabel(L"Portal / Wormhole", rx, 20, rw, 28, fontTitle_);
        AddLabel(L"Gravitational event-horizon swirl with lensing and luminous plasma rim.",
                 rx, 50, rw, 20, fontMuted_, 0, IDC_STATIC_MUTED_BASE + 80);

        int twistPct = std::clamp(static_cast<int>(std::round(config_.portal.twist * 100.0f)), 40, 220);
        swprintf_s(valBuf, L"%.2fx", config_.portal.twist);
        AddSliderRow(
            L"Vortex Twist Strength",
            L"0.40x  (Subtle)",
            L"2.20x  (Deep Spiral)",
            rx, 92, rw, IDC_SLIDER_PORTAL_TWIST,
            40, 220, twistPct, 20, valBuf);

        int glowPct = std::clamp(static_cast<int>(std::round(config_.portal.ringGlow * 100.0f)), 0, 200);
        swprintf_s(valBuf, L"%.2fx", config_.portal.ringGlow);
        AddSliderRow(
            L"Event Horizon Ring Glow",
            L"0.00x  (Off)",
            L"2.00x  (Radiant)",
            rx, 184, rw, IDC_SLIDER_PORTAL_GLOW,
            0, 200, glowPct, 25, valBuf);
        break;
    }

    case Page::FireBurn: {
        AddLabel(L"Fire / Ember Burn", rx, 20, rw, 28, fontTitle_);
        AddLabel(L"In-place flame consumption with charred edge, heat shimmer, and ember motion.",
                 rx, 48, rw, 20, fontMuted_, 0, IDC_STATIC_MUTED_BASE + 80);

        AddCheckbox(L"Burn from Top Down on Close && Minimize",
                    rx, 80, rw, 24, IDC_CHK_FIRE_TOP_DOWN,
                    config_.fire.burnFromTop);

        AddComboBox(
            L"Ember Movement", rx, 114, rw, IDC_CMB_FIRE_EMBER_MOTION,
            {
                L"Rising Updraft (Heat Convection)",
                L"Swirling Wind (Turbulent Gusts)",
                L"Falling Ash (Gravity Drift)",
                L"Pulled to Taskbar (Genie Anchor)",
                L"Glowing Coals (Stationary)"
            },
            static_cast<int>(config_.fire.emberMotion));

        int areaPct = std::clamp(static_cast<int>(std::round(config_.fire.burnArea * 100.0f)), 25, 220);
        FormatBurnAreaText(config_.fire.burnArea, valBuf, _countof(valBuf));
        AddSliderRow(
            L"Burn Area (Short / Tall)",
            L"Short  (Compact Line)",
            L"Tall  (Deep Flames)",
            rx, 158, rw, IDC_SLIDER_FIRE_AREA,
            25, 220, areaPct, 25, valBuf);

        int widthPct = std::clamp(static_cast<int>(std::round(config_.fire.flameWidth * 100.0f)), 40, 180);
        swprintf_s(valBuf, L"%.2fx", config_.fire.flameWidth);
        AddSliderRow(
            L"Flame Band Width",
            L"0.40x  (Tight Cutoff)",
            L"1.80x  (Wide Blaze)",
            rx, 244, rw, IDC_SLIDER_FIRE_WIDTH,
            40, 180, widthPct, 20, valBuf);

        int emberPct = std::clamp(static_cast<int>(std::round(config_.fire.emberDensity * 100.0f)), 0, 200);
        swprintf_s(valBuf, L"%.2fx", config_.fire.emberDensity);
        AddSliderRow(
            L"Ember Spark Density",
            L"0.00x  (None)",
            L"2.00x  (Dense Sparks)",
            rx, 330, rw, IDC_SLIDER_FIRE_EMBERS,
            0, 200, emberPct, 25, valBuf);

        int shimmerPct = std::clamp(static_cast<int>(std::round(config_.fire.heatShimmer * 100.0f)), 0, 200);
        swprintf_s(valBuf, L"%.2fx", config_.fire.heatShimmer);
        AddSliderRow(
            L"Heat Shimmer Ripple",
            L"0.00x  (Still)",
            L"2.00x  (Intense Heat)",
            rx, 416, rw, IDC_SLIDER_FIRE_SHIMMER,
            0, 200, shimmerPct, 25, valBuf);
        break;
    }

    case Page::ElasticMorph: {
        AddLabel(L"Elastic Morph", rx, 20, rw, 28, fontTitle_);
        AddLabel(L"9-slice chrome-preserving spring morph used for Maximize && Unmaximize.",
                 rx, 50, rw, 20, fontMuted_, 0, IDC_STATIC_MUTED_BASE + 80);

        int scalePct = std::clamp(static_cast<int>(std::round(config_.morph.durationScale * 100.0f)), 35, 150);
        swprintf_s(valBuf, L"%.2fx  (%d ms)", config_.morph.durationScale,
                   static_cast<int>(std::round(config_.durationSec * config_.morph.durationScale * 1000.0f)));
        AddSliderRow(
            L"Relative Duration Scale",
            L"0.35x  (Snappier)",
            L"1.50x  (Slower)",
            rx, 92, rw, IDC_SLIDER_MORPH_SCALE,
            35, 150, scalePct, 15, valBuf);

        int overTenths = std::clamp(static_cast<int>(std::round(config_.morph.overshoot * 1000.0f)), 0, 45);
        swprintf_s(valBuf, L"%.1f%%", config_.morph.overshoot * 100.0f);
        AddSliderRow(
            L"Spring Settle Overshoot",
            L"0.0%  (Critically Damped)",
            L"4.5%  (Bouncy)",
            rx, 184, rw, IDC_SLIDER_MORPH_OVERSHOOT,
            0, 45, overTenths, 5, valBuf);
        break;
    }

    default:
        break;
    }

    updatingControls_ = false;
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void SettingsDialog::HandleCommand(int id, int notifyCode, HWND ctrl) {
    if (updatingControls_) return;

    if (id == IDC_NAV_LIST && notifyCode == LBN_SELCHANGE) {
        LRESULT sel = SendMessageW(navList_, LB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < static_cast<LRESULT>(Page::Count)) {
            SelectPage(static_cast<Page>(sel));
        }
        return;
    }

    auto isChecked = [ctrl]() {
        return SendMessageW(ctrl, BM_GETCHECK, 0, 0) == BST_CHECKED;
    };

    bool changed = false;
    switch (id) {
    case IDCANCEL:
        ShowWindow(hwnd_, SW_HIDE);
        return;
    case IDC_CHK_ENABLED:
        config_.enabled = isChecked();
        if (!config_.enabled && cb_.onRestoreAll) cb_.onRestoreAll();
        changed = true;
        break;
    case IDC_CHK_GENIE_MIN_RESTORE:
        config_.genieForMinRestore = isChecked();
        changed = true;
        break;
    case IDC_CHK_PAUSE_FULLSCREEN:
        config_.pauseOnFullscreen = isChecked();
        changed = true;
        break;
    case IDC_CHK_ANIM_OPEN:
        config_.animateOpen = isChecked();
        changed = true;
        break;
    case IDC_CHK_ANIM_CLOSE:
        config_.animateClose = isChecked();
        changed = true;
        break;
    case IDC_CHK_ANIM_MINIMIZE:
        config_.animateMinimize = isChecked();
        changed = true;
        break;
    case IDC_CHK_ANIM_RESTORE:
        config_.animateRestore = isChecked();
        changed = true;
        break;
    case IDC_CHK_ANIM_MAXIMIZE:
        config_.animateMaximize = isChecked();
        if (navList_) InvalidateRect(navList_, nullptr, FALSE);
        changed = true;
        break;
    case IDC_CHK_FIRE_TOP_DOWN:
        config_.fire.burnFromTop = isChecked();
        changed = true;
        break;
    case IDC_CMB_FIRE_EMBER_MOTION:
        if (notifyCode == CBN_SELCHANGE) {
            LRESULT sel = SendMessageW(ctrl, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel <= 4) {
                config_.fire.emberMotion = static_cast<EmberMotion>(sel);
                changed = true;
            }
        }
        break;
    case IDC_BTN_RELOAD_SHADERS:
        if (cb_.onReloadShaders) cb_.onReloadShaders();
        break;
    case IDC_BTN_RESTORE_ALL:
        if (cb_.onRestoreAll) cb_.onRestoreAll();
        break;
    case IDC_BTN_RESET_DEFAULTS: {
        AppConfig fresh{};
        config_ = fresh;
        RefreshFromConfig();
        changed = true;
        break;
    }
    default:
        break;
    }

    if (changed && cb_.onConfigChanged) {
        cb_.onConfigChanged();
    }
}

void SettingsDialog::HandleSliderChanged(HWND slider, UINT scrollCode) {
    if (updatingControls_ || !slider) return;
    int id = GetDlgCtrlID(slider);
    int pos = static_cast<int>(SendMessageW(slider, TBM_GETPOS, 0, 0));
    wchar_t buf[64]{};

    bool changed = false;
    switch (id) {
    case IDC_SLIDER_SPEED: {
        // Snap softly to 25ms increments for clean readouts
        int snapped = ((pos + 12) / 25) * 25;
        snapped = std::clamp(snapped, 100, 4000);
        config_.durationSec = static_cast<float>(snapped) / 1000.0f;
        FormatSpeedText(config_.durationSec, buf, _countof(buf));
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    }
    case IDC_SLIDER_GENIE_PINCH:
        config_.genie.pinchPhase = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%d%%", pos);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_GENIE_SHEEN:
        config_.genie.sheen = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%d%%", pos);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_SHATTER_COUNT:
        config_.shatter.shardCount = static_cast<float>(pos);
        swprintf_s(buf, L"%d shards", pos);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_SHATTER_SPREAD:
        config_.shatter.spread = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%.2fx", config_.shatter.spread);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_PORTAL_TWIST:
        config_.portal.twist = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%.2fx", config_.portal.twist);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_PORTAL_GLOW:
        config_.portal.ringGlow = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%.2fx", config_.portal.ringGlow);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_FIRE_AREA:
        config_.fire.burnArea = static_cast<float>(pos) / 100.0f;
        FormatBurnAreaText(config_.fire.burnArea, buf, _countof(buf));
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_FIRE_WIDTH:
        config_.fire.flameWidth = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%.2fx", config_.fire.flameWidth);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_FIRE_EMBERS:
        config_.fire.emberDensity = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%.2fx", config_.fire.emberDensity);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_FIRE_SHIMMER:
        config_.fire.heatShimmer = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%.2fx", config_.fire.heatShimmer);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_MORPH_SCALE:
        config_.morph.durationScale = static_cast<float>(pos) / 100.0f;
        swprintf_s(buf, L"%.2fx  (%d ms)", config_.morph.durationScale,
                   static_cast<int>(std::round(config_.durationSec * config_.morph.durationScale * 1000.0f)));
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    case IDC_SLIDER_MORPH_OVERSHOOT:
        config_.morph.overshoot = static_cast<float>(pos) / 1000.0f;
        swprintf_s(buf, L"%.1f%%", config_.morph.overshoot * 100.0f);
        UpdateValueLabel(id, buf);
        changed = true;
        break;
    default:
        break;
    }

    // Persist on release/step (skip disk writes on every mid-drag pixel)
    if (changed && scrollCode != TB_THUMBTRACK && cb_.onConfigChanged) {
        cb_.onConfigChanged();
    }
}

bool SettingsDialog::IsEffectChecked(int pageIdx) const {
    switch (pageIdx) {
    case 1: return config_.enableGenie;
    case 2: return config_.enableGlassShatter;
    case 3: return config_.enablePortalWormhole;
    case 4: return config_.enableFireBurn;
    case 5: return config_.animateMaximize;
    default: return false;
    }
}

bool SettingsDialog::ToggleEffectChecked(int pageIdx) {
    switch (pageIdx) {
    case 1: config_.enableGenie = !config_.enableGenie; break;
    case 2: config_.enableGlassShatter = !config_.enableGlassShatter; break;
    case 3: config_.enablePortalWormhole = !config_.enablePortalWormhole; break;
    case 4: config_.enableFireBurn = !config_.enableFireBurn; break;
    case 5: config_.animateMaximize = !config_.animateMaximize; break;
    default: return false;
    }
    if (navList_) {
        InvalidateRect(navList_, nullptr, FALSE);
    }
    if (currentPage_ == Page::AllSettings) {
        BuildRightPanel(Page::AllSettings);
    }
    if (cb_.onConfigChanged) {
        cb_.onConfigChanged();
    }
    return true;
}

LRESULT CALLBACK SettingsDialog::NavListSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                                     UINT_PTR subId, DWORD_PTR refData) {
    auto* self = reinterpret_cast<SettingsDialog*>(refData);
    if (self && (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK)) {
        int x = static_cast<short>(LOWORD(lp));
        int y = static_cast<short>(HIWORD(lp));
        LRESULT hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, MAKELPARAM(x, y));
        int idx = static_cast<int>(LOWORD(hit));
        bool outside = HIWORD(hit) != 0;
        if (!outside && idx >= 1 && idx <= 5 && x >= self->S(10) && x <= self->S(38)) {
            self->ToggleEffectChecked(idx);
            return 0;
        }
    } else if (self && msg == WM_KEYDOWN && wp == VK_SPACE) {
        LRESULT sel = SendMessageW(hwnd, LB_GETCURSEL, 0, 0);
        if (sel >= 1 && sel <= 5) {
            self->ToggleEffectChecked(static_cast<int>(sel));
            return 0;
        }
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &SettingsDialog::NavListSubclassProc, subId);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void SettingsDialog::DrawNavItem(const DRAWITEMSTRUCT* dis) {
    if (!dis || dis->itemID == static_cast<UINT>(-1)) return;

    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    bool selected = (dis->itemState & ODS_SELECTED) != 0;
    int idx = static_cast<int>(dis->itemID);
    bool hasCheckbox = (idx >= 1 && idx <= 5);
    bool checked = hasCheckbox && IsEffectChecked(idx);

    // Fill background
    FillRect(hdc, &rc, brushSidebar_);

    if (selected) {
        RECT hi = rc;
        InflateRect(&hi, -S(8), -S(3));
        HBRUSH selBr = CreateSolidBrush(kColSelFill);
        HPEN selPen = CreatePen(PS_SOLID, 1, RGB(194, 222, 248));
        HGDIOBJ oldBr = SelectObject(hdc, selBr);
        HGDIOBJ oldPen = SelectObject(hdc, selPen);
        RoundRect(hdc, hi.left, hi.top, hi.right, hi.bottom, S(6), S(6));
        SelectObject(hdc, oldBr);
        SelectObject(hdc, oldPen);
        DeleteObject(selBr);
        DeleteObject(selPen);

        // Crisp accent left pill
        RECT pill{ hi.left, hi.top + S(7), hi.left + S(3), hi.bottom - S(7) };
        HBRUSH accBr = CreateSolidBrush(kColAccent);
        FillRect(hdc, &pill, accBr);
        DeleteObject(accBr);
    }

    // Crisp Windows 11 rounded checkbox directly inside each effect row
    if (hasCheckbox) {
        int boxSz = S(16);
        int bx = rc.left + S(16);
        int by = rc.top + ((rc.bottom - rc.top) - boxSz) / 2;

        HBRUSH boxBr = CreateSolidBrush(checked ? kColAccent : kColBg);
        HPEN boxPen = CreatePen(PS_SOLID, 1, checked ? kColAccent : kColCheckBorder);
        HGDIOBJ oldBr = SelectObject(hdc, boxBr);
        HGDIOBJ oldPen = SelectObject(hdc, boxPen);
        RoundRect(hdc, bx, by, bx + boxSz, by + boxSz, S(4), S(4));
        SelectObject(hdc, oldBr);
        SelectObject(hdc, oldPen);
        DeleteObject(boxBr);
        DeleteObject(boxPen);

        if (checked) {
            HPEN tickPen = CreatePen(PS_SOLID, std::max(2, S(2)), RGB(255, 255, 255));
            HGDIOBJ oldTick = SelectObject(hdc, tickPen);
            POINT pts[3] = {
                { bx + S(4),  by + S(8)  },
                { bx + S(7),  by + S(11) },
                { bx + S(12), by + S(5)  }
            };
            Polyline(hdc, pts, 3);
            SelectObject(hdc, oldTick);
            DeleteObject(tickPen);
        }
    }

    wchar_t label[128]{};
    SendMessageW(dis->hwndItem, LB_GETTEXT, dis->itemID, reinterpret_cast<LPARAM>(label));

    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(hdc, selected ? fontBodyBold_ : fontBody_);
    COLORREF txtCol = selected ? kColAccent : (hasCheckbox && !checked ? kColMuted : kColText);
    SetTextColor(hdc, txtCol);

    RECT textRc = rc;
    textRc.left += hasCheckbox ? S(40) : S(18);
    textRc.right -= S(12);
    DrawTextW(hdc, label, -1, &textRc, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

    // Subtle divider below "All Settings" separating global settings from effects
    if (idx == 0) {
        HPEN divPen = CreatePen(PS_SOLID, 1, kColDivider);
        HGDIOBJ oldPen = SelectObject(hdc, divPen);
        MoveToEx(hdc, rc.left + S(12), rc.bottom - 1, nullptr);
        LineTo(hdc, rc.right - S(12), rc.bottom - 1);
        SelectObject(hdc, oldPen);
        DeleteObject(divPen);
    }

    SelectObject(hdc, oldFont);
}

LRESULT CALLBACK SettingsDialog::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SettingsDialog* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<SettingsDialog*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<SettingsDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT SettingsDialog::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        UINT d = GetDpiForWindow(hwnd_);
        if (d >= 96) dpi_ = d;
        CreateFontsAndBrushes();

        navList_ = CreateWindowExW(
            0, L"LISTBOX", nullptr,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
            LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
            0, S(10), S(kSidebarW - 1), S(kClientH - 20),
            hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_NAV_LIST)),
            GetModuleHandleW(nullptr), nullptr);
        if (navList_) {
            SetWindowSubclass(navList_, &SettingsDialog::NavListSubclassProc,
                              kNavSubclassId, reinterpret_cast<DWORD_PTR>(this));
        }
        PopulateNavList();
        BuildRightPanel(currentPage_);
        return 0;
    }

    case WM_MEASUREITEM: {
        auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
        if (mis && mis->CtlID == IDC_NAV_LIST) {
            mis->itemHeight = static_cast<UINT>(S(38));
            return TRUE;
        }
        return FALSE;
    }

    case WM_DRAWITEM: {
        auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (dis && dis->CtlID == IDC_NAV_LIST) {
            DrawNavItem(dis);
            return TRUE;
        }
        return FALSE;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        RECT client{};
        GetClientRect(hwnd_, &client);

        RECT leftRect = client;
        leftRect.right = S(kSidebarW - 1);
        FillRect(hdc, &leftRect, brushSidebar_);

        RECT rightRect = client;
        rightRect.left = S(kSidebarW);
        FillRect(hdc, &rightRect, brushBg_);

        RECT divRect{ S(kSidebarW - 1), client.top, S(kSidebarW), client.bottom };
        HBRUSH divBr = CreateSolidBrush(kColDivider);
        FillRect(hdc, &divRect, divBr);
        DeleteObject(divBr);

        EndPaint(hwnd_, &ps);
        return 0;
    }

    case WM_CTLCOLORLISTBOX:
        return reinterpret_cast<LRESULT>(brushSidebar_);

    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        HWND ctrl = reinterpret_cast<HWND>(lp);
        int id = ctrl ? GetDlgCtrlID(ctrl) : 0;
        SetBkColor(hdc, kColBg);
        if (id >= IDC_STATIC_MUTED_BASE && id <= IDC_STATIC_MUTED_MAX) {
            SetTextColor(hdc, kColMuted);
        } else if (id >= IDC_STATIC_VALUE_BASE && id <= IDC_STATIC_VALUE_MAX) {
            SetTextColor(hdc, kColAccent);
        } else {
            SetTextColor(hdc, kColText);
        }
        return reinterpret_cast<LRESULT>(brushBg_);
    }

    case WM_CTLCOLORBTN: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetBkColor(hdc, kColBg);
        SetTextColor(hdc, kColText);
        return reinterpret_cast<LRESULT>(brushBg_);
    }

    case WM_HSCROLL:
        HandleSliderChanged(reinterpret_cast<HWND>(lp), LOWORD(wp));
        return 0;

    case WM_COMMAND:
        HandleCommand(LOWORD(wp), HIWORD(wp), reinterpret_cast<HWND>(lp));
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            if (cb_.onConfigChanged) cb_.onConfigChanged();
            ShowWindow(hwnd_, SW_HIDE);
            return 0;
        }
        break;

    case WM_CLOSE:
        // Hide instead of destroying so reopening remembers scroll & selected page cleanly
        if (cb_.onConfigChanged) cb_.onConfigChanged();
        ShowWindow(hwnd_, SW_HIDE);
        return 0;

    case WM_DESTROY:
        navList_ = nullptr;
        pageControls_.clear();
        sliders_.clear();
        DestroyFontsAndBrushes();
        hwnd_ = nullptr;
        return 0;
    }

    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace winvfx
