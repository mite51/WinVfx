#include "app/TrayApp.h"

#include <cstring>

namespace winvfx {

namespace {
constexpr wchar_t kTrayClassName[] = L"WinVfxTrayClass";
constexpr UINT kWmTrayIcon = WM_APP + 10;
constexpr int kHotkeyRestoreId = 1;

enum MenuId : UINT {
    IDM_ENABLE = 1001,
    IDM_PRESET_HYBRID,
    IDM_PRESET_GENIE,
    IDM_PRESET_VOXEL,
    IDM_SPEED_SNAPPY,
    IDM_SPEED_NORMAL,
    IDM_SPEED_CINEMATIC,
    IDM_VOXEL_CHUNKY,
    IDM_VOXEL_BALANCED,
    IDM_VOXEL_FINE,
    IDM_PAUSE_FULLSCREEN,
    IDM_RELOAD_SHADERS,
    IDM_RESTORE_ALL,
    IDM_EXIT
};
} // namespace

TrayApp::TrayApp(AppConfig& config, TrayCallbacks callbacks)
    : config_(config), cb_(std::move(callbacks)) {}

TrayApp::~TrayApp() {
    Shutdown();
}

HICON TrayApp::CreateAppIcon() {
    // Programmatic 32x32 crisp cyan-blue voxel diamond icon (no external .ico asset required)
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
            float dx = (x - 15.5f) / 14.0f;
            float dy = (y - 15.5f) / 14.0f;
            float manhattan = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            uint32_t col = 0x00000000;
            if (manhattan <= 1.0f) {
                bool gridLine = (x % 8 == 0) || (y % 8 == 0);
                uint8_t r = gridLine ? 190 : static_cast<uint8_t>(35 + (1.0f - manhattan) * 60);
                uint8_t g = gridLine ? 245 : static_cast<uint8_t>(165 + (1.0f - manhattan) * 75);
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
    const wchar_t* mode = L"Hybrid";
    if (config_.preset == EffectPreset::GenieAll) mode = L"Genie";
    else if (config_.preset == EffectPreset::VoxelTeleportAll) mode = L"Voxel Teleport";

    swprintf_s(nid_.szTip, L"WinVfx (%ls | %ls)", config_.enabled ? L"Active" : L"Paused", mode);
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

void TrayApp::ShowContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING | (config_.enabled ? MF_CHECKED : 0), IDM_ENABLE, L"Enable WinVfx Transitions");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING | (config_.preset == EffectPreset::Hybrid ? MF_CHECKED : 0),
                IDM_PRESET_HYBRID, L"Effect: Hybrid (Genie Min/Restore + Voxel Open/Close)");
    AppendMenuW(menu, MF_STRING | (config_.preset == EffectPreset::GenieAll ? MF_CHECKED : 0),
                IDM_PRESET_GENIE, L"Effect: Genie (Plastic Sheet)");
    AppendMenuW(menu, MF_STRING | (config_.preset == EffectPreset::VoxelTeleportAll ? MF_CHECKED : 0),
                IDM_PRESET_VOXEL, L"Effect: Voxel Teleport (3D Chunks)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU speedMenu = CreatePopupMenu();
    AppendMenuW(speedMenu, MF_STRING | (config_.durationSec < 0.31f ? MF_CHECKED : 0), IDM_SPEED_SNAPPY, L"Snappy (280 ms)");
    AppendMenuW(speedMenu, MF_STRING | (config_.durationSec >= 0.31f && config_.durationSec < 0.45f ? MF_CHECKED : 0), IDM_SPEED_NORMAL, L"Normal (360 ms)");
    AppendMenuW(speedMenu, MF_STRING | (config_.durationSec >= 0.45f ? MF_CHECKED : 0), IDM_SPEED_CINEMATIC, L"Cinematic (550 ms)");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(speedMenu), L"Transition Speed");

    HMENU voxelMenu = CreatePopupMenu();
    AppendMenuW(voxelMenu, MF_STRING | (config_.voxelCols == 24 ? MF_CHECKED : 0), IDM_VOXEL_CHUNKY, L"Chunky (24x16)");
    AppendMenuW(voxelMenu, MF_STRING | (config_.voxelCols == 32 ? MF_CHECKED : 0), IDM_VOXEL_BALANCED, L"Balanced (32x20)");
    AppendMenuW(voxelMenu, MF_STRING | (config_.voxelCols == 48 ? MF_CHECKED : 0), IDM_VOXEL_FINE, L"Fine (48x30)");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(voxelMenu), L"Voxel Grid Density");

    AppendMenuW(menu, MF_STRING | (config_.pauseOnFullscreen ? MF_CHECKED : 0),
                IDM_PAUSE_FULLSCREEN, L"Auto-Pause in Fullscreen Games");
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
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == WM_LBUTTONUP) {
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
        case IDM_ENABLE:
            config_.enabled = !config_.enabled;
            if (!config_.enabled && cb_.onRestoreAll) cb_.onRestoreAll();
            UpdateTooltip();
            if (cb_.onConfigChanged) cb_.onConfigChanged();
            break;
        case IDM_PRESET_HYBRID:
            config_.preset = EffectPreset::Hybrid;
            UpdateTooltip();
            if (cb_.onConfigChanged) cb_.onConfigChanged();
            break;
        case IDM_PRESET_GENIE:
            config_.preset = EffectPreset::GenieAll;
            UpdateTooltip();
            if (cb_.onConfigChanged) cb_.onConfigChanged();
            break;
        case IDM_PRESET_VOXEL:
            config_.preset = EffectPreset::VoxelTeleportAll;
            UpdateTooltip();
            if (cb_.onConfigChanged) cb_.onConfigChanged();
            break;
        case IDM_SPEED_SNAPPY:
            config_.durationSec = 0.28f;
            break;
        case IDM_SPEED_NORMAL:
            config_.durationSec = 0.36f;
            break;
        case IDM_SPEED_CINEMATIC:
            config_.durationSec = 0.55f;
            break;
        case IDM_VOXEL_CHUNKY:
            config_.voxelCols = 24; config_.voxelRows = 16;
            break;
        case IDM_VOXEL_BALANCED:
            config_.voxelCols = 32; config_.voxelRows = 20;
            break;
        case IDM_VOXEL_FINE:
            config_.voxelCols = 48; config_.voxelRows = 30;
            break;
        case IDM_PAUSE_FULLSCREEN:
            config_.pauseOnFullscreen = !config_.pauseOnFullscreen;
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
