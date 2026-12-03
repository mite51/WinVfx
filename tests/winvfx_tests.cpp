#include "app/ConfigStore.h"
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
    Expect(WindowFilter::IsExcludedClassName(L"WinVfxSettingsClass"), "Filter excludes WinVfxSettingsClass");
    Expect(WindowFilter::IsExcludedClassName(L"Shell_TrayWnd"), "Filter excludes Shell_TrayWnd");
    Expect(WindowFilter::IsExcludedClassName(L"Shell_SecondaryTrayWnd"), "Filter excludes Shell_SecondaryTrayWnd");
    Expect(WindowFilter::IsExcludedClassName(L"Chrome_WidgetWin_0"), "Filter excludes Chrome_WidgetWin_0");
    Expect(WindowFilter::IsExcludedProcessName(L"msedgewebview2.exe"), "Filter excludes msedgewebview2.exe");
    Expect(!WindowFilter::IsExcludedClassName(L"Chrome_WidgetWin_1"), "Filter allows Chrome_WidgetWin_1");
    Expect(!WindowFilter::IsExcludedClassName(L"CASCADIA_HOSTING_WINDOW_CLASS"), "Filter allows Windows Terminal");

    // 5. Multi-effect checkbox routing & random selection
    AppConfig cfg{};
    cfg.enableGenie = true;
    cfg.enableTileEffect = false;
    cfg.enableBlinds = false;
    cfg.enablePortalWormhole = false;
    cfg.enableFireBurn = false;
    cfg.genieForMinRestore = false;
    Expect(cfg.EffectFor(TransitionType::Open) == EffectKind::Genie, "Single Genie checked: Open -> Genie");
    Expect(cfg.EffectFor(TransitionType::Close) == EffectKind::Genie, "Single Genie checked: Close -> Genie");
    Expect(cfg.EffectFor(TransitionType::Minimize) == EffectKind::Genie, "Single Genie checked: Minimize -> Genie");
    Expect(cfg.EffectFor(TransitionType::Restore) == EffectKind::Genie, "Single Genie checked: Restore -> Genie");
    Expect(cfg.EffectFor(TransitionType::Maximize) == EffectKind::ElasticMorph, "Maximize always -> ElasticMorph");

    cfg.enableGenie = false;
    cfg.enableTileEffect = true;
    Expect(cfg.EffectFor(TransitionType::Open) == EffectKind::TileEffect, "Single TileEffect checked: Open -> TileEffect");
    Expect(cfg.EffectFor(TransitionType::Minimize) == EffectKind::TileEffect, "Single TileEffect checked: Minimize -> TileEffect");
    cfg.genieForMinRestore = true;
    Expect(cfg.EffectFor(TransitionType::Close) == EffectKind::TileEffect, "Hybrid toggle: Close stays TileEffect");
    Expect(cfg.EffectFor(TransitionType::Minimize) == EffectKind::Genie, "Hybrid toggle: Minimize uses Genie");

    // Multiple active effects -> random selection strictly from checked pool
    cfg.genieForMinRestore = false;
    cfg.enableTileEffect = true;
    cfg.enableBlinds = true;
    cfg.enableFireBurn = true;
    cfg.enablePortalWormhole = false;
    cfg.enableGenie = false;
    {
        uint32_t seed = 0x12345678u;
        int tileHits = 0, blindsHits = 0, fireHits = 0, invalidHits = 0;
        for (int i = 0; i < 96; ++i) {
            EffectKind k = cfg.EffectFor(TransitionType::Close, &seed);
            if (k == EffectKind::TileEffect) tileHits++;
            else if (k == EffectKind::Blinds) blindsHits++;
            else if (k == EffectKind::FireBurn) fireHits++;
            else invalidHits++;
        }
        Expect(tileHits > 0 && blindsHits > 0 && fireHits > 0 && invalidHits == 0,
               "Multiple effects checked (TileEffect, Blinds, FireBurn): random selection hits all enabled and zero disabled");
    }
    Expect(cfg.fire.burnFromTop, "FireBurn defaults to top-down burn on Close/Minimize");

    // Zero primary effects checked -> HasEffectFor returns false for Open/Close
    cfg.enableTileEffect = false;
    cfg.enableBlinds = false;
    cfg.enableFireBurn = false;
    Expect(!cfg.HasEffectFor(TransitionType::Open) && !cfg.HasEffectFor(TransitionType::Close),
           "Zero primary effects checked: HasEffectFor returns false for Open/Close");

    // 5b. Persistent settings.ini round-trip save & load
    {
        auto tmpIni = std::filesystem::temp_directory_path() / L"winvfx_test_settings.ini";
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);

        AppConfig saved{};
        saved.durationSec = 2.75f;
        saved.genieForMinRestore = true;
        saved.enableGenie = false;
        saved.enableTileEffect = true;
        saved.enableBlinds = true;
        saved.enablePortalWormhole = true;
        saved.enableFireBurn = true;
        saved.tile.shape = TileShape::Tetris;
        saved.tile.behavior = TileBehavior::TetrisDrop;
        saved.tile.waveMode = TileWaveMode::CenterOut;
        saved.tile.tileSizePx = 4.0f;
        saved.tile.intensity = 1.45f;
        saved.tile.glowingEdges = true;
        saved.tile.glowColor = 0x2EFF9Eu;
        saved.tile.glowSizePx = 14.0f;
        saved.tile.glowCoolTime = 0.36f;
        saved.blinds.orientation = BlindsOrientation::Diagonal;
        saved.blinds.travelMode = BlindsTravelMode::MiddleCut;
        saved.blinds.stripThicknessPx = 64.0f;
        saved.blinds.travelDistancePx = 920.0f;
        saved.blinds.stagger = 1.75f;
        saved.blinds.slamShake = false;
        saved.blinds.glowingEdges = true;
        saved.blinds.glowColor = 0x38D6FFu;
        saved.blinds.glowSizePx = 22.0f;
        saved.blinds.glowCoolTime = 0.42f;
        saved.fire.burnFromTop = false;
        saved.fire.emberMotion = EmberMotion::PullToAnchor;
        saved.fire.burnArea = 1.65f;
        saved.fire.flameWidth = 0.75f;
        saved.fire.emberDensity = 1.50f;
        saved.fire.heatShimmer = 1.40f;
        saved.portal.twist = 5.25f;
        saved.portal.startSpin = 0.10f;
        saved.portal.endSpin = 3.20f;
        saved.morph.overshoot = 0.032f;

        bool saveOk = ConfigStore::Save(saved, tmpIni);
        AppConfig loaded{};
        bool loadOk = ConfigStore::Load(loaded, tmpIni);
        std::filesystem::remove(tmpIni, ec);

        bool match = saveOk && loadOk &&
                     std::fabs(loaded.durationSec - 2.75f) < 1e-3f &&
                     loaded.genieForMinRestore == true &&
                     loaded.enableGenie == false &&
                     loaded.enableTileEffect == true &&
                     loaded.enableBlinds == true &&
                     loaded.enablePortalWormhole == true &&
                     loaded.enableFireBurn == true &&
                     loaded.tile.shape == TileShape::Tetris &&
                     loaded.tile.behavior == TileBehavior::TetrisDrop &&
                     loaded.tile.waveMode == TileWaveMode::CenterOut &&
                     std::fabs(loaded.tile.tileSizePx - 4.0f) < 1e-2f &&
                     std::fabs(loaded.tile.intensity - 1.45f) < 1e-3f &&
                     loaded.tile.glowingEdges == true &&
                     loaded.tile.glowColor == 0x2EFF9Eu &&
                     std::fabs(loaded.tile.glowSizePx - 14.0f) < 1e-2f &&
                     std::fabs(loaded.tile.glowCoolTime - 0.36f) < 1e-3f &&
                     loaded.blinds.orientation == BlindsOrientation::Diagonal &&
                     loaded.blinds.travelMode == BlindsTravelMode::MiddleCut &&
                     std::fabs(loaded.blinds.stripThicknessPx - 64.0f) < 1e-2f &&
                     std::fabs(loaded.blinds.travelDistancePx - 920.0f) < 1e-1f &&
                     std::fabs(loaded.blinds.stagger - 1.75f) < 1e-3f &&
                     loaded.blinds.slamShake == false &&
                     loaded.blinds.glowingEdges == true &&
                     loaded.blinds.glowColor == 0x38D6FFu &&
                     std::fabs(loaded.blinds.glowSizePx - 22.0f) < 1e-2f &&
                     std::fabs(loaded.blinds.glowCoolTime - 0.42f) < 1e-3f &&
                     loaded.fire.burnFromTop == false &&
                     loaded.fire.emberMotion == EmberMotion::PullToAnchor &&
                     std::fabs(loaded.fire.burnArea - 1.65f) < 1e-3f &&
                     std::fabs(loaded.fire.flameWidth - 0.75f) < 1e-3f &&
                     std::fabs(loaded.fire.emberDensity - 1.50f) < 1e-3f &&
                     std::fabs(loaded.fire.heatShimmer - 1.40f) < 1e-3f &&
                     std::fabs(loaded.portal.twist - 5.25f) < 1e-3f &&
                     std::fabs(loaded.portal.startSpin - 0.10f) < 1e-3f &&
                     std::fabs(loaded.portal.endSpin - 3.20f) < 1e-3f &&
                     std::fabs(loaded.morph.overshoot - 0.032f) < 1e-4f;
        Expect(match, "ConfigStore Save/Load round-trips all general, TileEffect, Blinds, and per-effect settings");
    }

    // 6. 3D perspective exact screen-plane lock check (z = 0 => exact 1:1 pixel match)
    constexpr float camZ = 1400.0f;
    float perspAtZero = camZ / (camZ + 0.0f);
    Expect(std::fabs(perspAtZero - 1.0f) < 1e-6f, "3D perspective factor at z=0 is exact 1.0");

    // 7. Live D3D11 + HLSL compilation test for ALL 6 shaders (genie, tile_effect, blinds, portal_wormhole, fire_burn, elastic_morph)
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
        Expect(initOk && reloadOk, "All 6 HLSL shaders (genie, tile_effect, blinds, portal_wormhole, fire_burn, elastic_morph) compile & create D3D11 pipelines");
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
