#include "app/TrayApp.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace winvfx {

namespace {
constexpr wchar_t kTrayClassName[] = L"WinVfxTrayClass";
constexpr UINT kWmTrayIcon = WM_APP + 10;
constexpr int kHotkeyRestoreId = 1;

enum MenuId : UINT {
    IDM_SETTINGS = 1001,
    IDM_ENABLE,
    IDM_RELOAD_SHADERS,
    IDM_RESTORE_ALL,
    IDM_EXIT
};
} // namespace

TrayApp::TrayApp(AppConfig& config, TrayCallbacks callbacks)
    : config_(config), cb_(std::move(callbacks)) {
    SettingsCallbacks scb{};
    scb.onConfigChanged = [this]() {
        UpdateTooltip();
        if (cb_.onConfigChanged) cb_.onConfigChanged();
    };
    scb.onReloadShaders = [this]() {
        if (cb_.onReloadShaders) cb_.onReloadShaders();
    };
    scb.onRestoreAll = [this]() {
        if (cb_.onRestoreAll) cb_.onRestoreAll();
    };
    settings_ = std::make_unique<SettingsDialog>(config_, std::move(scb));
}

TrayApp::~TrayApp() {
    Shutdown();
}

HICON TrayApp::CreateAppIcon() {
    // Programmatic 32x32 crisp cyan-to-violet crystalline sparkle/prism icon
    constexpr int W = 32, H = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = W;
    bi.bV5Height = -H; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!colorBmp || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    uint32_t* px = static_cast<uint32_t*>(bits);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            float dx = (x - 15.5f) / 14.5f;
            float dy = (y - 15.5f) / 14.5f;
            float ax = dx < 0 ? -dx : dx;
            float ay = dy < 0 ? -dy : dy;
            // 4-point star prism silhouette (super-ellipse p=0.72) + inner highlight
            float star = powf(ax, 0.72f) + powf(ay, 0.72f);
            uint32_t col = 0x00000000;
            if (star <= 1.0f) {
                float core = 1.0f - star;
                float t = std::clamp((dx + dy) * 0.35f + 0.5f, 0.0f, 1.0f);
                uint8_t r = static_cast<uint8_t>(std::clamp(45.0f + t * 135.0f + core * 70.0f, 0.0f, 255.0f));
                uint8_t g = static_cast<uint8_t>(std::clamp(225.0f - t * 90.0f + core * 30.0f, 0.0f, 255.0f));
                uint8_t b = 255;
                col = (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | b;
            }
            px[y * W + x] = col;
        }
    }

    HBITMAP maskBmp = CreateBitmap(W, H, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = colorBmp;
    ii.hbmMask = maskBmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(colorBmp);
    DeleteObject(maskBmp);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

bool TrayApp::Init() {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = &TrayApp::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kTrayClassName;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        0, kTrayClassName, L"WinVfx Tray Host",
        0, 0, 0, 0, 0,
        nullptr, nullptr, wc.hInstance, this);
    if (!hwnd_) return false;

    icon_ = CreateAppIcon();

    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = kWmTrayIcon;
    nid_.hIcon = icon_;
    UpdateTooltip();

    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;

    // Panic-restore global hotkey: Ctrl+Alt+Shift+R
    hotkeyRegistered_ = RegisterHotKey(hwnd_, kHotkeyRestoreId, MOD_CONTROL | MOD_ALT | MOD_SHIFT, 'R') != FALSE;

    // Shell hook: gold-standard Windows notification for newly created top-level app windows!
    wmShellHook_ = RegisterWindowMessageW(L"SHELLHOOK");
    if (wmShellHook_ != 0) {
        shellHookRegistered_ = RegisterShellHookWindow(hwnd_) != FALSE;
    }

    // Registered messages for WinVfxHook64.dll (WH_CALLWNDPROC synchronous DWMWA_CLOAK)
    wmHookShow_ = RegisterWindowMessageW(L"WinVfx_HookShow");
    wmSetCloak_ = RegisterWindowMessageW(L"WinVfx_SetCloak");

    // Allow AppContainer / lower-IL processes (Calculator, Snipping Tool, browsers) to post to our host window
    if (wmHookShow_ != 0) {
        ChangeWindowMessageFilterEx(hwnd_, wmHookShow_, MSGFLT_ALLOW, nullptr);
    }
    return true;
}

void TrayApp::UpdateTooltip() {
    auto enabledEffects = config_.EnabledPrimaryEffects();
    wchar_t modeBuf[64]{};
    if (enabledEffects.empty()) {
        wcscpy_s(modeBuf, L"No effects");
    } else if (enabledEffects.size() == 1) {
        switch (enabledEffects[0]) {
        case EffectKind::TileEffect:     wcscpy_s(modeBuf, L"Tile Effect"); break;
        case EffectKind::Blinds:         wcscpy_s(modeBuf, L"Blinds"); break;
        case EffectKind::ClothSim:       wcscpy_s(modeBuf, L"Cloth Sim"); break;
        case EffectKind::PortalWormhole: wcscpy_s(modeBuf, L"Portal / Wormhole"); break;
        case EffectKind::FireBurn:       wcscpy_s(modeBuf, L"Fire / Burn"); break;
        case EffectKind::Genie:
        default:                         wcscpy_s(modeBuf, L"Mac / Genie"); break;
        }
    } else {
        swprintf_s(modeBuf, L"Random (%zu effects)", enabledEffects.size());
    }

    swprintf_s(nid_.szTip, L"WinVfx (%ls | %ls)", config_.enabled ? L"Active" : L"Paused", modeBuf);
    if (trayAdded_) {
        Shell_NotifyIconW(NIM_MODIFY, &nid_);
    }
}

void TrayApp::ShowBalloon(const wchar_t* title, const wchar_t* text) {
    if (!trayAdded_) return;
    NOTIFYICONDATAW b = nid_;
    b.uFlags = NIF_INFO;
    wcsncpy_s(b.szInfoTitle, title, _TRUNCATE);
    wcsncpy_s(b.szInfo, text, _TRUNCATE);
    b.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &b);
}

void TrayApp::OpenSettings() {
    if (settings_) {
        settings_->Show(icon_);
    }
}

void TrayApp::ShowContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"Settings...");
    SetMenuDefaultItem(menu, IDM_SETTINGS, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING | (config_.enabled ? MF_CHECKED : 0), IDM_ENABLE, L"Enable WinVfx Transitions");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING, IDM_RELOAD_SHADERS, L"Reload HLSL Shaders");
    AppendMenuW(menu, MF_STRING, IDM_RESTORE_ALL, L"Restore All Windows (Ctrl+Alt+Shift+R)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Exit WinVfx");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

LRESULT CALLBACK TrayApp::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    TrayApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<TrayApp*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TrayApp::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    if (wmShellHook_ != 0 && msg == wmShellHook_) {
        if (wp == HSHELL_WINDOWCREATED && lp != 0 && cb_.onShellWindowCreated) {
            cb_.onShellWindowCreated(reinterpret_cast<HWND>(lp));
        }
        return 0;
    }
    if (wmHookShow_ != 0 && msg == wmHookShow_) {
        if (wp != 0 && cb_.onHookWindowEvent) {
            cb_.onHookWindowEvent(reinterpret_cast<HWND>(wp), static_cast<int>(lp));
        }
        return 0;
    }

    switch (msg) {
    case kWmTrayIcon:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) {
            OpenSettings();
        } else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
            ShowContextMenu();
        }
        return 0;

    case WM_HOTKEY:
        if (wp == kHotkeyRestoreId) {
            if (cb_.onRestoreAll) cb_.onRestoreAll();
            ShowBalloon(L"WinVfx Safety Restore", L"All windows restored to original visibility and DWM state.");
        }
        return 0;

    case WM_DISPLAYCHANGE:
        if (cb_.onDisplayChanged) cb_.onDisplayChanged();
        return 0;

    case WM_QUERYENDSESSION:
        if (cb_.onRestoreAll) cb_.onRestoreAll();
        return TRUE;

    case WM_CLOSE:
        if (cb_.onExit) cb_.onExit();
        return 0;

    case WM_ENDSESSION:
        if (wp && cb_.onExit) cb_.onExit();
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_SETTINGS:
            OpenSettings();
            break;
        case IDM_ENABLE:
            config_.enabled = !config_.enabled;
            if (!config_.enabled && cb_.onRestoreAll) cb_.onRestoreAll();
            UpdateTooltip();
            if (settings_) settings_->RefreshFromConfig();
            if (cb_.onConfigChanged) cb_.onConfigChanged();
            break;
        case IDM_RELOAD_SHADERS:
            if (cb_.onReloadShaders) cb_.onReloadShaders();
            break;
        case IDM_RESTORE_ALL:
            if (cb_.onRestoreAll) cb_.onRestoreAll();
            ShowBalloon(L"WinVfx", L"All windows restored cleanly.");
            break;
        case IDM_EXIT:
            if (cb_.onExit) cb_.onExit();
            break;
        }
        return 0;

    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

void TrayApp::Shutdown() {
    if (settings_) {
        settings_->Close();
    }
    if (hwnd_ && shellHookRegistered_) {
        DeregisterShellHookWindow(hwnd_);
        shellHookRegistered_ = false;
    }
    if (hwnd_ && hotkeyRegistered_) {
        UnregisterHotKey(hwnd_, kHotkeyRestoreId);
        hotkeyRegistered_ = false;
    }
    if (trayAdded_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        trayAdded_ = false;
    }
    if (icon_) {
        DestroyIcon(icon_);
        icon_ = nullptr;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

} // namespace winvfx
