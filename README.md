# WinVfx

![WinVfx Demo — E. Gadd Teleport, Blinds, Portal, Cloth & Fire Burn](docs/demo.webp)

A native **Windows 11** desktop window transition VFX engine powered by **Windows.Graphics.Capture (WGC)**, **Direct3D 11**, **DirectComposition**, and a lightweight in-process **`DWMWA_CLOAK`** hook DLL (`WinVfxHook64.dll`) for zero-blink transitions across Win32, WPF, WinUI 3, UWP, Electron, and Chromium apps.

> **[Download Latest Portable Release (`WinVfx-Portable.zip`)](https://github.com/mite51/WinVfx/releases/latest)** — No installer, no admin rights, and no Visual C++ Redistributable required.

## Built-In Effects

Check one effect in the Settings window, or check **multiple effects** to randomly cycle through them on every window open, close, minimize, and restore:

- **Mac / Genie (`shaders/genie.hlsl`)**: `48×48` Bézier funnel plastic-sheet warp into/out of the matching taskbar button.
- **Tile Effect (`shaders/tile_effect.hlsl`)**: Watertight **Square Grid**, **Regular Hexagons**, **Circles**, **Diamonds**, and **Tetris Tetrominoes** with 6 animations (**E. Gadd Teleport**, **Thanos Snap**, **Tetris Drop**, **Turbulent Wind**, **3D Portal Flip**, **Shrink/Grow Wave**) + customizable RGB glowing edges.
- **Blinds (`shaders/blinds.hlsl`)**: Horizontal, Vertical, and Diagonal cuts with **Alternating**, **Middle Cut**, and **Cascade** animations, strip stagger, travel fade-out, slam shake, and RGB edge glow.
- **Cloth Simulation (`shaders/cloth_sim.hlsl` + `ClothSimulator`)**: Real-time 3D Verlet cloth physics with aerodynamic air resistance (**Pinch & Yank**, **Curtain Drop**, **Flag Scroll**, and **Tablecloth**).
- **Portal / Wormhole (`shaders/portal_wormhole.hlsl`)**: Spiraling dimensional vortex with independent start/end rotation speeds.
- **Fire / Ember Burn (`shaders/fire_burn.hlsl`)**: In-place flame front with ember sparks, wind modes, and localized heat shimmer.
- **Elastic Morph (`shaders/elastic_morph.hlsl`)**: DPI-aware 9-slice chrome-preserving Maximize / Unmaximize morph.

## Key Features

- **Zero-Copy GPU Rendering**: Captures window surfaces directly on the GPU via WGC (`IsBorderRequired = false`, `IsCursorCaptureEnabled = false`) and renders onto per-monitor, premultiplied-alpha, click-through DirectComposition overlays (`0%` GPU while idle).
- **Zero-Blink Transitions**: Synchronous in-process `DWMWA_CLOAK = TRUE` via `WinVfxHook64.dll` (`WH_CALLWNDPROC`) before frame 0 + cached GPU snapshots + VSync overlap handoff.
- **Live Settings & Multi-Monitor Safety**:
  - Per-monitor overlays + async UIAutomation taskbar button lookup across `Shell_TrayWnd` and `Shell_SecondaryTrayWnd`.
  - Auto-pauses in exclusive/borderless fullscreen games.
  - Never injects into `dwm.exe`. Automatic restoration on pause, exit, or crash + global panic-restore hotkey (`Ctrl+Alt+Shift+R`).
  - Live HLSL shader hot-reload directly from the tray menu.

## Quick Start (Portable)

1. Download and extract [`WinVfx-Portable.zip`](https://github.com/mite51/WinVfx/releases/latest).
2. Run `WinVfx.exe` and left-click the glowing prism icon in the system tray to open **Settings**.
3. Recording with OBS Studio? Launch with `--allow-capture-overlay` and use OBS **Display Capture**:
   ```powershell
   .\WinVfx.exe --allow-capture-overlay
   ```

## Build from Source

### Requirements
- Windows 11 (22H2 / 24H2+)
- Visual Studio 2022 (MSVC C++20) & Windows 11 SDK
- CMake `3.24+`

### Build & Test
```powershell
cmake -S . -B build -A x64
cmake --build build --config Release -- /m:1 /nr:false
.\build\Release\winvfx_tests.exe
```

### Package Portable ZIP
```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\package_portable.ps1 -BuildDir .\build\Release -OutDir .\dist
```

## Project Layout

```text
├── CMakeLists.txt
├── app.manifest                     # PerMonitorV2 DPI awareness
├── .github/workflows/release.yml    # Automated tag-based portable release builds
├── scripts/package_portable.ps1     # Portable ZIP packager
├── shaders/                         # 7 live-reloadable HLSL shaders
├── src/
│   ├── common/Types.h               # Shared rects, config, per-effect settings
│   ├── platform/                    # WindowFilter, WindowMasker, TaskbarLocator, WindowTracker
│   ├── capture/                     # D3DContext, WGC FrameCache + PrintWindow fallback
│   ├── render/                      # OverlayManager, ClothSimulator, EffectRenderer
│   ├── hook/                        # WinVfxHook64.dll (WH_CALLWNDPROC synchronous DWMWA_CLOAK)
│   └── app/                         # TransitionOrchestrator, ConfigStore, SettingsDialog, TrayApp
└── tests/
    └── winvfx_tests.cpp             # Automated unit, physics, D3D11 shader, and hook tests
```
