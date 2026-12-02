#include "app/TransitionOrchestrator.h"
#include "app/TrayApp.h"
#include "capture/D3DContext.h"
#include "capture/FrameCache.h"
#include "common/Types.h"
#include "platform/TaskbarLocator.h"
#include "platform/WindowMasker.h"
#include "platform/WindowTracker.h"
#include "render/EffectRenderer.h"
#include "render/OverlayManager.h"

#include <windows.h>
#include <winrt/base.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

namespace {

winvfx::WindowMasker* g_maskerForCrashRecovery = nullptr;
using FnHookInstall = BOOL(WINAPI*)(HWND, UINT, UINT);
using FnHookUninstall = void(WINAPI*)();
using FnHookSetEnabled = void(WINAPI*)(BOOL);
FnHookUninstall g_hookUninstallForCrash = nullptr;
std::atomic<bool> g_running{ true };

LONG WINAPI UnhandledExceptionRestore(EXCEPTION_POINTERS*) {
    if (g_hookUninstallForCrash) {
        g_hookUninstallForCrash();
    }
    if (g_maskerForCrashRecovery) {
        g_maskerForCrashRecovery->RestoreAll();
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

BOOL WINAPI ConsoleCtrlHandler(DWORD) {
    if (g_hookUninstallForCrash) {
        g_hookUninstallForCrash();
    }
    if (g_maskerForCrashRecovery) {
        g_maskerForCrashRecovery->RestoreAll();
    }
    g_running = false;
    return TRUE;
}

std::filesystem::path GetExeDir() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    return std::filesystem::path(exePath).parent_path();
}

std::filesystem::path FindShaderDir() {
    auto p1 = GetExeDir() / "shaders";
    if (std::filesystem::exists(p1)) return p1;
    return std::filesystem::current_path() / "shaders";
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
    // Enforce single instance so two VFX overlays never fight
    HANDLE singleInstanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\WinVfxSingleInstanceMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"WinVfx is already running in the system tray.", L"WinVfx", MB_OK | MB_ICONINFORMATION);
        if (singleInstanceMutex) CloseHandle(singleInstanceMutex);
        return 0;
    }

    // Optional --console flag opens a clean dedicated diagnostic console window
    if (cmdLine && wcsstr(cmdLine, L"--console") != nullptr) {
        if (AllocConsole()) {
            FILE* fp = nullptr;
            freopen_s(&fp, "CONOUT$", "w", stdout);
            freopen_s(&fp, "CONOUT$", "w", stderr);
            SetConsoleTitleW(L"WinVfx Diagnostics");
        }
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);

    winvfx::AppConfig config{};
    winvfx::WindowMasker masker;
    g_maskerForCrashRecovery = &masker;
    SetUnhandledExceptionFilter(UnhandledExceptionRestore);
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    // Silence Windows' built-in 250ms DWM window open/min/max animations while WinVfx is active
    // (automatically restored on pause, panic hotkey, exit, crash, or logout!)
    masker.SetGlobalWindowAnimationsSuppressed(config.enabled);

    winvfx::D3DContext d3d;
    if (!d3d.Init()) {
        MessageBoxW(nullptr, L"Failed to initialize Direct3D 11 + WinRT capture device.", L"WinVfx Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    winvfx::OverlayManager overlays(d3d);
    if (!overlays.Init()) {
        MessageBoxW(nullptr, L"Failed to initialize DirectComposition overlays.", L"WinVfx Error", MB_OK | MB_ICONERROR);
        return 1;
    }
    std::printf("[WinVfx] Borderless WGC=%d | Monitors=%zu\n",
                d3d.BorderlessAllowed() ? 1 : 0, overlays.Overlays().size());
    for (const auto& ov : overlays.Overlays()) {
        std::printf("         Monitor overlay: (%ld,%ld)-(%ld,%ld) %ux%u\n",
                    ov->bounds.left, ov->bounds.top, ov->bounds.right, ov->bounds.bottom, ov->width, ov->height);
    }

    winvfx::EffectRenderer renderer(d3d);
    auto shaderDir = FindShaderDir();
    if (!renderer.Init(shaderDir)) {
        MessageBoxW(nullptr, L"Failed to compile HLSL shaders from ./shaders directory.", L"WinVfx Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    winvfx::FrameCache frameCache(d3d, masker);
    winvfx::TaskbarLocator taskbar;
    taskbar.Start();

    winvfx::TransitionOrchestrator orchestrator(config, masker, frameCache, taskbar, overlays, renderer);

    winvfx::WindowTracker tracker;
    winvfx::WindowEventCallbacks winCbs{};
    winCbs.onTracked = [&](HWND h) { orchestrator.OnWindowTracked(h); };
    winCbs.onForeground = [&](HWND h) { orchestrator.OnWindowForeground(h); };
    winCbs.onOpen = [&](HWND h, const RECT& r, const std::wstring& t, const std::wstring& p) {
        orchestrator.OnWindowOpen(h, r, t, p);
    };
    winCbs.onClose = [&](HWND h, const RECT& r, const std::wstring& t, const std::wstring& p) {
        orchestrator.OnWindowClose(h, r, t, p);
    };
    winCbs.onMinimize = [&](HWND h, const RECT& r, const std::wstring& t, const std::wstring& p) {
        orchestrator.OnWindowMinimize(h, r, t, p);
    };
    winCbs.onRestore = [&](HWND h, const RECT& r, const std::wstring& t, const std::wstring& p) {
        orchestrator.OnWindowRestore(h, r, t, p);
    };
    winCbs.onMaximizeToggle = [&](HWND h, const RECT& b, const RECT& a, bool m, const std::wstring& t, const std::wstring& p) {
        orchestrator.OnWindowMaximizeToggle(h, b, a, m, t, p);
    };
    winCbs.onPreMaximizeIntent = [&](HWND h) {
        orchestrator.OnPreMaximizeIntent(h);
    };
    winCbs.onWindowCreatedPreMask = [&](HWND h) {
        orchestrator.OnWindowCreatedPreMask(h);
    };
    tracker.Start(std::move(winCbs));

    HMODULE hookDll = nullptr;
    FnHookInstall fnHookInstall = nullptr;
    FnHookUninstall fnHookUninstall = nullptr;
    FnHookSetEnabled fnHookSetEnabled = nullptr;

    winvfx::TrayApp* trayPtr = nullptr;
    winvfx::TrayCallbacks trayCbs{};
    trayCbs.onConfigChanged = [&]() {
        masker.SetGlobalWindowAnimationsSuppressed(config.enabled);
        if (fnHookSetEnabled) fnHookSetEnabled(config.enabled ? TRUE : FALSE);
    };
    trayCbs.onReloadShaders = [&]() {
        std::string err;
        if (renderer.ReloadShaders(&err)) {
            if (trayPtr) trayPtr->ShowBalloon(L"WinVfx Shaders", L"HLSL shaders reloaded successfully!");
        } else {
            std::wstring werr(err.begin(), err.end());
            MessageBoxW(nullptr, werr.c_str(), L"WinVfx Shader Compile Error", MB_OK | MB_ICONWARNING);
        }
    };
    trayCbs.onRestoreAll = [&]() {
        orchestrator.CancelAllAndRestore();
    };
    trayCbs.onDisplayChanged = [&]() {
        orchestrator.CancelAllAndRestore();
        overlays.RebuildMonitors();
        taskbar.TriggerRefresh();
    };
    trayCbs.onShellWindowCreated = [&](HWND h) {
        tracker.OnShellWindowCreated(h);
    };
    trayCbs.onHookWindowShown = [&](HWND h) {
        orchestrator.OnHookWindowShown(h);
        tracker.OnHookWindowShown(h);
    };
    trayCbs.onExit = [&]() {
        g_running = false;
        PostQuitMessage(0);
    };

    winvfx::TrayApp tray(config, std::move(trayCbs));
    trayPtr = &tray;
    tray.Init();
    masker.SetCloakMessage(tray.WmSetCloak());

    // Load optional WinVfxHook64.dll (WH_CALLWNDPROC synchronous DWMWA_CLOAK for true 0-frame Open)
    auto hookPath = GetExeDir() / "WinVfxHook64.dll";
    hookDll = LoadLibraryW(hookPath.c_str());
    if (hookDll) {
        fnHookInstall = reinterpret_cast<FnHookInstall>(GetProcAddress(hookDll, "WinVfxHook_Install"));
        fnHookUninstall = reinterpret_cast<FnHookUninstall>(GetProcAddress(hookDll, "WinVfxHook_Uninstall"));
        fnHookSetEnabled = reinterpret_cast<FnHookSetEnabled>(GetProcAddress(hookDll, "WinVfxHook_SetEnabled"));
        if (fnHookInstall && fnHookUninstall && fnHookInstall(tray.Hwnd(), tray.WmHookShow(), tray.WmSetCloak())) {
            g_hookUninstallForCrash = fnHookUninstall;
            std::printf("[WinVfx] WH_CALLWNDPROC DWM-Cloak Hook DLL active (%ls)\n", hookPath.c_str());
        } else {
            std::printf("[WinVfx] Hook DLL loaded but install failed (fnI=%p fnU=%p hwnd=%p err=%lu)\n",
                        reinterpret_cast<void*>(fnHookInstall), reinterpret_cast<void*>(fnHookUninstall),
                        tray.Hwnd(), GetLastError());
        }
    } else {
        std::printf("[WinVfx] WinVfxHook64.dll not found (running out-of-process mode)\n");
    }

    tray.ShowBalloon(
        L"WinVfx Active",
        L"Right-click the tray icon to switch between Genie & Voxel Teleport. Panic restore: Ctrl+Alt+Shift+R.");

    // Main hybrid event/render loop:
    // - 0% GPU & near-0% CPU while idle (blocks in MsgWaitForMultipleObjects up to 250ms for housekeeping)
    // - Locked VSync refresh rate while any transition is active
    auto lastHousekeeping = std::chrono::steady_clock::now();
    MSG msg{};

    while (g_running.load()) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                g_running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!g_running.load()) break;

        if (orchestrator.NeedsTick()) {
            orchestrator.StepAndRender();
        } else {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 250, QS_ALLINPUT);
        }

        auto now = std::chrono::steady_clock::now();
        if (now - lastHousekeeping >= std::chrono::milliseconds(200)) {
            lastHousekeeping = now;
            orchestrator.CheckPreMaskExpiry();
            masker.CheckWatchdog();
            tracker.Tick();
            frameCache.PruneDeadWindows();
        }
    }

    // Clean teardown: ALWAYS uninstall hook & restore every window & DWM attribute!
    if (fnHookUninstall) {
        fnHookUninstall();
        g_hookUninstallForCrash = nullptr;
    }
    if (hookDll) {
        FreeLibrary(hookDll);
        hookDll = nullptr;
    }
    tracker.Stop();
    orchestrator.CancelAllAndRestore();
    frameCache.StopAll();
    taskbar.Stop();
    tray.Shutdown();
    overlays.Shutdown();
    g_maskerForCrashRecovery = nullptr;

    if (singleInstanceMutex) CloseHandle(singleInstanceMutex);
    return 0;
}
