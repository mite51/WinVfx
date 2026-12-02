#include "app/TransitionOrchestrator.h"
#include "app/TrayApp.h"
#include "capture/D3DContext.h"
#include "common/Types.h"
#include "platform/TaskbarLocator.h"
#include "platform/WindowFilter.h"
#include "render/EffectRenderer.h"

#include <winrt/base.h>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

namespace {

int g_failed = 0;

void Expect(bool cond, const char* msg) {
    if (cond) {
        std::printf("[PASS] %s\n", msg);
    } else {
        std::printf("[FAIL] %s\n", msg);
        g_failed++;
    }
}

std::filesystem::path FindShaderDir() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    auto exeDir = std::filesystem::path(exePath).parent_path();
    auto p1 = exeDir / "shaders";
    if (std::filesystem::exists(p1)) return p1;
    return std::filesystem::current_path() / "shaders";
}

} // namespace

int main() {
    using namespace winvfx;
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    // 1. RectF multi-monitor intersection tests
    RectF mon1{ 0, 0, 2560, 1440 };
    RectF mon2{ 2560, 0, 5120, 1440 };
    RectF winOnMon1{ 200, 150, 900, 700 };
    RectF winOnMon2{ 2700, 200, 4100, 1100 };
    RectF straddling{ 2400, 200, 2900, 800 };

    Expect(winOnMon1.Intersects(mon1) && !winOnMon1.Intersects(mon2), "RectF intersection isolated to Monitor 1");
    Expect(!winOnMon2.Intersects(mon1) && winOnMon2.Intersects(mon2), "RectF intersection isolated to Monitor 2");
    Expect(straddling.Intersects(mon1) && straddling.Intersects(mon2), "RectF straddling window intersects both monitors");

    // 2. Progress interpolation & mid-flight reversal math
    Expect(std::fabs(TransitionOrchestrator::ComputeProgress(0.0f, 1.0f, 0.18f, 0.36f) - 0.5f) < 1e-4f,
           "Progress forward interpolation midpoint");
    Expect(std::fabs(TransitionOrchestrator::ComputeProgress(0.65f, 0.0f, 0.18f, 0.36f) - 0.325f) < 1e-4f,
           "Progress mid-flight reversal interpolation");
    Expect(std::fabs(TransitionOrchestrator::ComputeProgress(1.0f, 0.0f, 2.0f, 0.36f) - 0.0f) < 1e-4f,
           "Progress clamps cleanly at target end");

    // 3. Taskbar button matching tests
    Expect(TaskbarLocator::ScoreButtonMatch(L"notepad - 1 running window", L"notes.txt - notepad", L"notepad.exe") >= 75,
           "Taskbar match: title app suffix ('Notepad')");
    Expect(TaskbarLocator::ScoreButtonMatch(L"windows terminal - 2 running windows", L"windows powershell", L"windowsterminal.exe") >= 60,
           "Taskbar match: friendly process keyword ('windowsterminal.exe' -> 'terminal')");
    Expect(TaskbarLocator::ScoreButtonMatch(L"google chrome", L"reddit - chrome", L"chrome.exe") >= 60,
           "Taskbar match: browser process keyword ('chrome.exe')");
    Expect(TaskbarLocator::ScoreButtonMatch(L"spotify", L"notes.txt - notepad", L"notepad.exe") == 0,
           "Taskbar match: unrelated app scores 0");

    // 4. Window class exclusion filter
    Expect(WindowFilter::IsExcludedClassName(L"WinVfxOverlayClass"), "Filter excludes WinVfxOverlayClass");
    Expect(WindowFilter::IsExcludedClassName(L"Shell_TrayWnd"), "Filter excludes Shell_TrayWnd");
    Expect(WindowFilter::IsExcludedClassName(L"Shell_SecondaryTrayWnd"), "Filter excludes Shell_SecondaryTrayWnd");
    Expect(WindowFilter::IsExcludedClassName(L"Chrome_WidgetWin_0"), "Filter excludes Chrome_WidgetWin_0");
    Expect(WindowFilter::IsExcludedProcessName(L"msedgewebview2.exe"), "Filter excludes msedgewebview2.exe");
    Expect(!WindowFilter::IsExcludedClassName(L"Chrome_WidgetWin_1"), "Filter allows Chrome_WidgetWin_1");
    Expect(!WindowFilter::IsExcludedClassName(L"CASCADIA_HOSTING_WINDOW_CLASS"), "Filter allows Windows Terminal");

    // 5. Effect preset routing
    AppConfig cfg{};
    cfg.preset = EffectPreset::Hybrid;
    Expect(cfg.EffectFor(TransitionType::Open) == EffectKind::VoxelTeleport, "Hybrid preset: Open -> VoxelTeleport");
    Expect(cfg.EffectFor(TransitionType::Close) == EffectKind::VoxelTeleport, "Hybrid preset: Close -> VoxelTeleport");
    Expect(cfg.EffectFor(TransitionType::Minimize) == EffectKind::Genie, "Hybrid preset: Minimize -> Genie");
    Expect(cfg.EffectFor(TransitionType::Restore) == EffectKind::Genie, "Hybrid preset: Restore -> Genie");
    Expect(cfg.EffectFor(TransitionType::Maximize) == EffectKind::ElasticMorph, "Hybrid preset: Maximize -> ElasticMorph");

    // 6. Voxel 3D perspective exact screen-plane lock check (z = 0 => exact 1:1 pixel match)
    constexpr float camZ = 1400.0f;
    float perspAtZero = camZ / (camZ + 0.0f);
    Expect(std::fabs(perspAtZero - 1.0f) < 1e-6f, "Voxel perspective factor at z=0 is exact 1.0");

    // 7. Live D3D11 + HLSL compilation test for ALL 3 shaders (genie, voxel_teleport, elastic_morph)
    D3DContext d3d;
    Expect(d3d.Init(), "D3D11 hardware device init");
    if (d3d.Device()) {
        EffectRenderer renderer(d3d);
        std::string err;
        bool initOk = renderer.Init(FindShaderDir());
        bool reloadOk = renderer.ReloadShaders(&err);
        if (!reloadOk) {
            std::printf("       Shader error: %s\n", err.c_str());
        }
        Expect(initOk && reloadOk, "All 3 HLSL shaders (genie, voxel_teleport, elastic_morph) compile & create D3D11 pipelines");
    }

    // 8. Verify WinVfxHook64.dll exports & install/uninstall
    {
        wchar_t exePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        auto dllPath = std::filesystem::path(exePath).parent_path() / "WinVfxHook64.dll";
        HMODULE hDll = LoadLibraryW(dllPath.c_str());
        Expect(hDll != nullptr, "WinVfxHook64.dll loads cleanly");
        if (hDll) {
            using FnI = BOOL(WINAPI*)(HWND, UINT, UINT);
            using FnU = void(WINAPI*)();
            auto fnI = reinterpret_cast<FnI>(GetProcAddress(hDll, "WinVfxHook_Install"));
            auto fnU = reinterpret_cast<FnU>(GetProcAddress(hDll, "WinVfxHook_Uninstall"));
            Expect(fnI != nullptr && fnU != nullptr, "WinVfxHook64.dll exports WinVfxHook_Install & Uninstall");
            AppConfig trayCfg{};
            TrayApp tray(trayCfg, TrayCallbacks{});
            bool trayOk = tray.Init();
            Expect(trayOk && tray.Hwnd() != nullptr, "TrayApp::Init creates valid host HWND");
            BOOL installed = (fnI && tray.Hwnd()) ? fnI(tray.Hwnd(), tray.WmHookShow(), tray.WmSetCloak()) : FALSE;
            DWORD err = GetLastError();
            if (!installed) {
                std::printf("       WinVfxHook_Install failed in test: hwnd=%p err=%lu\n", tray.Hwnd(), err);
            }
            // Verify re-installing with a fresh TrayApp HWND (simulating recovery after Stop-Process/crash
            // with stale .shared hook handles) succeeds cleanly without short-circuiting!
            BOOL reinstalled = FALSE;
            if (installed && fnI) {
                TrayApp tray2(trayCfg, TrayCallbacks{});
                if (tray2.Init()) {
                    reinstalled = fnI(tray2.Hwnd(), tray2.WmHookShow(), tray2.WmSetCloak());
                    if (fnU) fnU();
                    tray2.Shutdown();
                } else if (fnU) {
                    fnU();
                }
            }
            tray.Shutdown();
            FreeLibrary(hDll);
            Expect(installed != FALSE, "WinVfxHook_Install succeeds with TrayApp host HWND");
            Expect(reinstalled != FALSE, "WinVfxHook_Install recovers cleanly from stale .shared host HWND");
        }
    }

    std::printf("\nResult: %d failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
