#pragma once

#include "app/SettingsDialog.h"
#include "common/Types.h"

#include <windows.h>
#include <shellapi.h>
#include <functional>
#include <memory>
#include <string>

namespace winvfx {

struct TrayCallbacks {
    std::function<void()> onConfigChanged;
    std::function<void()> onReloadShaders;
    std::function<void()> onRestoreAll;
    std::function<void()> onDisplayChanged;
    std::function<void(HWND)> onShellWindowCreated;
    std::function<void(HWND, int)> onHookWindowEvent; // kind: 1=Open, 2=Restore, 3=PreMinimize
    std::function<void()> onExit;
};

class TrayApp {
public:
    TrayApp(AppConfig& config, TrayCallbacks callbacks);
    ~TrayApp();

    bool Init();
    void Shutdown();
    void ShowBalloon(const wchar_t* title, const wchar_t* text);
    void OpenSettings();
    HWND Hwnd() const { return hwnd_; }
    HWND SettingsHwnd() const { return settings_ ? settings_->Hwnd() : nullptr; }
    UINT WmHookShow() const { return wmHookShow_; }
    UINT WmSetCloak() const { return wmSetCloak_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
    void ShowContextMenu();
    void UpdateTooltip();
    HICON CreateAppIcon();

    AppConfig& config_;
    TrayCallbacks cb_;
    std::unique_ptr<SettingsDialog> settings_;
    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    NOTIFYICONDATAW nid_{};
    bool trayAdded_ = false;
    bool hotkeyRegistered_ = false;
    bool shellHookRegistered_ = false;
    UINT wmShellHook_ = 0;
    UINT wmHookShow_ = 0;
    UINT wmSetCloak_ = 0;
};

} // namespace winvfx
