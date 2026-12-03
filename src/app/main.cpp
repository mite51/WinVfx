#include "app/ConfigStore.h"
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
#include <aclapi.h>
#include <sddl.h>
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
    // Restore/uncloak windows FIRST while WinVfxHook64.dll is still attached to process wmSetCloak!
    if (g_maskerForCrashRecovery) {
        g_maskerForCrashRecovery->RestoreAll();
    }
    if (g_hookUninstallForCrash) {
        g_hookUninstallForCrash();
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

BOOL WINAPI ConsoleCtrlHandler(DWORD) {
    if (g_maskerForCrashRecovery) {
        g_maskerForCrashRecovery->RestoreAll();
    }
    if (g_hookUninstallForCrash) {
        g_hookUninstallForCrash();
    }
    g_running = false;
    return TRUE;
}

int RunEmergencyRestoreAll() {
    // One-shot rescue utility: unmasks any desktop window left stuck at LWA_ALPHA=0,
    // restores global SPI_SETANIMATION, and broadcasts WinVfx_SetCloak(0).
    UINT wmSetCloak = RegisterWindowMessageW(L"WinVfx_SetCloak");
    if (wmSetCloak != 0) {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(HWND_BROADCAST, wmSetCloak, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &res);
    }

    EnumWindows([](HWND hwnd, LPARAM) -> BOOL {
        if (!IsWindowVisible(hwnd)) return TRUE;
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((style & WS_CHILD) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return TRUE;

        if (ex & WS_EX_LAYERED) {
            BYTE alpha = 255;
            DWORD flags = 0;
            if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0) {
                SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
                SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
            }
        }
        BOOL disable = FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
        return TRUE;
    }, 0);

    ANIMATIONINFO ai{ sizeof(ai) };
    ai.iMinAnimate = 1;
    SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, 0);
    return 0;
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

// Automatically grants Read+Execute on WinVfxHook64.dll to ALL APPLICATION PACKAGES (S-1-15-2-1)
// and ALL RESTRICTED APPLICATION PACKAGES (S-1-15-2-2) so portable ZIP extractions work
// seamlessly with UWP / MSIX / LPAC apps (Calculator, Notepad, Edge/Chrome) without admin rights!
void EnsureHookDllAppContainerAcl(const std::filesystem::path& dllPath) {
    if (!std::filesystem::exists(dllPath)) return;

    std::wstring pathStr = dllPath.wstring();
    PACL oldDacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(pathStr.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, &oldDacl, nullptr, &sd) != ERROR_SUCCESS) {
        return;
    }

    PSID sidAppPkg = nullptr;
    PSID sidRestrictedPkg = nullptr;
    bool ok1 = ConvertStringSidToSidW(L"S-1-15-2-1", &sidAppPkg) != FALSE;
    bool ok2 = ConvertStringSidToSidW(L"S-1-15-2-2", &sidRestrictedPkg) != FALSE;

    EXPLICIT_ACCESSW eas[2]{};
    ULONG count = 0;
    auto addSid = [&](PSID sid) {
        EXPLICIT_ACCESSW& ea = eas[count++];
        ea.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    };
    if (ok1 && sidAppPkg) addSid(sidAppPkg);
    if (ok2 && sidRestrictedPkg) addSid(sidRestrictedPkg);

    if (count > 0) {
        PACL newDacl = nullptr;
        if (SetEntriesInAclW(count, eas, oldDacl, &newDacl) == ERROR_SUCCESS && newDacl) {
            SetNamedSecurityInfoW(pathStr.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, newDacl, nullptr);
            LocalFree(newDacl);
        }
    }

    if (sidAppPkg) LocalFree(sidAppPkg);
    if (sidRestrictedPkg) LocalFree(sidRestrictedPkg);
    if (sd) LocalFree(sd);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
    // Emergency one-shot recovery mode: WinVfx.exe --restore-all
    if (cmdLine && wcsstr(cmdLine, L"--restore-all") != nullptr) {
        return RunEmergencyRestoreAll();
    }

    // Enforce single instance so two VFX overlays never fight
    HANDLE singleInstanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\WinVfxSingleInstanceMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"WinVfx is already running in the system tray.", L"WinVfx", MB_OK | MB_ICONINFORMATION);
        if (singleInstanceMutex) CloseHandle(singleInstanceMutex);
        return 0;
    }

    // Optional --console flag opens a clean dedicated diagnostic console window
    bool allowCaptureOverlay = false;
    if (cmdLine) {
        if (wcsstr(cmdLine, L"--allow-capture-overlay") != nullptr) {
            allowCaptureOverlay = true;
        }
        if (wcsstr(cmdLine, L"--console") != nullptr) {
            if (AllocConsole()) {
                FILE* fp = nullptr;
                freopen_s(&fp, "CONOUT$", "w", stdout);
                freopen_s(&fp, "CONOUT$", "w", stderr);
                setvbuf(stdout, nullptr, _IONBF, 0);
                SetConsoleTitleW(L"WinVfx Diagnostics");
            }
        }
        if (const wchar_t* diagFlag = wcsstr(cmdLine, L"--diag-log ")) {
            const wchar_t* p = diagFlag + 11;
            while (*p == L' ') ++p;
            std::wstring logPath;
            if (*p == L'"') {
                ++p;
                while (*p && *p != L'"') logPath.push_back(*p++);
            } else {
                while (*p && *p != L' ') logPath.push_back(*p++);
            }
            if (!logPath.empty()) {
                FILE* outFp = nullptr;
                if (_wfreopen_s(&outFp, logPath.c_str(), L"w", stdout) == 0 && outFp) {
                    setvbuf(stdout, nullptr, _IONBF, 0);
                }
            }
        }
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);

    winvfx::AppConfig config{};
    auto settingsPath = winvfx::ConfigStore::DefaultPath();
    if (winvfx::ConfigStore::Load(config, settingsPath)) {
        std::printf("[WinVfx] Loaded settings from %ls\n", settingsPath.c_str());
    }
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
    if (allowCaptureOverlay) {
        overlays.SetExcludeFromCapture(false);
    }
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
    winCbs.onPreCloseIntent = [&](HWND h, const RECT& r, const std::wstring& t, const std::wstring& p) {
        orchestrator.OnWindowClose(h, r, t, p, true);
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
        winvfx::ConfigStore::Save(config, settingsPath);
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
    trayCbs.onHookWindowEvent = [&](HWND h, int kind) {
        if (kind == 3 || kind == 4) {
            // Synchronous Pre-Minimize (3) or Pre-Close/Pre-Hide (4): commit exact 1:1 overlay
            // frame 0 + FlushGpuAndWaitCommit + DwmFlush BEFORE DWM hides/removes the real window!
            // Uses strictly in-memory cached metadata (no SendMessage/GetWindowText back to h -> deadlock-free).
            RECT bounds{};
            std::wstring title, proc;
            if (tracker.GetCachedWindowInfo(h, bounds, title, proc)) {
                RECT liveBounds{};
                if (!IsIconic(h) && winvfx::GetDwmBounds(h, liveBounds) &&
                    liveBounds.left > -10000 && liveBounds.top > -10000) {
                    bounds = liveBounds;
                }
                if (kind == 3) {
                    orchestrator.OnWindowMinimize(h, bounds, title, proc, true);
                } else {
                    orchestrator.OnWindowClose(h, bounds, title, proc, true);
                }
            }
        } else {
            bool isRestore = (kind == 2);
            orchestrator.OnHookWindowShown(h, isRestore);
            if (!isRestore) {
                tracker.OnHookWindowShown(h);
            }
        }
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
    EnsureHookDllAppContainerAcl(hookPath);
    hookDll = LoadLibraryW(hookPath.c_str());
    if (hookDll) {
        fnHookInstall = reinterpret_cast<FnHookInstall>(GetProcAddress(hookDll, "WinVfxHook_Install"));
        fnHookUninstall = reinterpret_cast<FnHookUninstall>(GetProcAddress(hookDll, "WinVfxHook_Uninstall"));
        fnHookSetEnabled = reinterpret_cast<FnHookSetEnabled>(GetProcAddress(hookDll, "WinVfxHook_SetEnabled"));
        if (fnHookInstall && fnHookUninstall && fnHookInstall(tray.Hwnd(), tray.WmHookShow(), tray.WmSetCloak())) {
            g_hookUninstallForCrash = fnHookUninstall;
            orchestrator.SetHookDllActive(true);
            std::printf("[WinVfx] WH_CALLWNDPROC+WH_CBT DWM-Cloak Hook DLL active (%ls)\n", hookPath.c_str());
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
        L"Left-click the tray icon to open Settings (effects, per-effect tuning & slow-motion speed slider). Panic restore: Ctrl+Alt+Shift+R.");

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
            HWND settingsHwnd = tray.SettingsHwnd();
            if (settingsHwnd && IsWindowVisible(settingsHwnd) && IsDialogMessageW(settingsHwnd, &msg)) {
                continue;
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
            // Scale watchdog maxAge cleanly with slow-motion duration slider (up to 4.0s!)
            auto watchdogMs = std::chrono::milliseconds(
                std::max(1800, static_cast<int>(config.durationSec * 1000.0f) + 1200));
            masker.CheckWatchdog(watchdogMs);
            tracker.Tick();
            frameCache.PruneDeadWindows();
        }
    }

    // Clean teardown: ALWAYS restore/uncloak every window FIRST while hook is still attached,
    // THEN uninstall the hook DLL so no cloaked window is ever left behind!
    winvfx::ConfigStore::Save(config, settingsPath);
    tracker.Stop();
    orchestrator.CancelAllAndRestore();
    if (fnHookUninstall) {
        fnHookUninstall();
        g_hookUninstallForCrash = nullptr;
    }
    if (hookDll) {
        FreeLibrary(hookDll);
        hookDll = nullptr;
    }
    frameCache.StopAll();
    taskbar.Stop();
    tray.Shutdown();
    overlays.Shutdown();
    g_maskerForCrashRecovery = nullptr;

    if (singleInstanceMutex) CloseHandle(singleInstanceMutex);
    return 0;
}
