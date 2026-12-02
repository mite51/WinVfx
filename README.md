# WinVfx

A native **Windows 11** desktop window transition VFX engine powered by **Windows.Graphics.Capture (WGC)**, **Direct3D 11**, **DirectComposition**, and a lightweight in-process **`DWMWA_CLOAK`** hook DLL (`WinVfxHook64.dll`) for zero-blink transitions across Win32, WPF, WinUI 3, UWP, Electron, and Chromium apps.

## Features

- **Zero-Copy GPU Rendering**: Captures window surfaces directly on the GPU via WGC (`IsBorderRequired = false`, `IsCursorCaptureEnabled = false`, `MinUpdateInterval` throttling) and renders onto per-monitor, premultiplied-alpha, click-through DirectComposition overlays (`0%` GPU while idle).
- **Zero-Blink Transitions**:
  - **Open / Re-Open**: Synchronous in-process `DWMWA_CLOAK = TRUE` via `WinVfxHook64.dll` (`WH_CALLWNDPROC`) before frame 0 + invisible `PrintWindow(PW_RENDERFULLCONTENT)` / cached WGC snapshot.
  - **Minimize / Restore**: Pre-masked minimized windows + cached GPU snapshots + VSync overlap handoff.
  - **Maximize / Unmaximize**: Pre-click `WH_MOUSE_LL` hold + 9-slice frame-preserving elastic morph.
  - **Close**: Instant dissolve from cached VRAM texture + hide-to-tray support (Steam, Discord, etc.).
- **Built-In HLSL VFX Shaders** (with live hot-reload from the tray menu):
  - **Genie (`shaders/genie.hlsl`)**: `48×48` Bézier funnel plastic-sheet warp with curvature sheen.
  - **Voxel Teleport (`shaders/voxel_teleport.hlsl`)**: GPU-instanced 3D textured micro-cubes with depth buffering, wave stagger, swirl arcs, 3D tumble, directional lighting, holographic rim glow, and exact `z = 0` pixel alignment.
  - **9-Slice Elastic Morph (`shaders/elastic_morph.hlsl`)**: DPI-aware chrome-preserving morph keeping titlebar, caption buttons, side borders, and status bar at 1:1 scale.
- **Multi-Monitor & Safety Built In**:
  - Per-monitor DirectComposition overlays + async UIAutomation taskbar button lookup across `Shell_TrayWnd` and `Shell_SecondaryTrayWnd`.
  - Auto-pauses in exclusive/borderless fullscreen games.
  - `1.6 s` watchdog, self-healing hook auto-uncloak, graceful logout/crash cleanup, automatic `SPI_SETANIMATION` restoration, and global panic-restore hotkey (`Ctrl+Alt+Shift+R`).

## Requirements

- Windows 11 (22H2 / 24H2+, tested on Build `26300`)
- Visual Studio 2022 (MSVC C++20) & Windows 11 SDK (`10.0.26100.0`+)
- CMake `3.24+`

## Build & Test

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release -- /m:1 /nr:false
.\build\Release\winvfx_tests.exe
```

## Run

```powershell
Start-Process .\build\Release\WinVfx.exe
# Or with live diagnostic console:
Start-Process .\build\Release\WinVfx.exe -ArgumentList "--console"
```

Right-click (or click) the cyan diamond icon in the system tray to switch presets (*Hybrid*, *Genie*, *Voxel Teleport*), adjust speed and voxel density, live-reload edited `.hlsl` shaders, restore all windows (`Ctrl+Alt+Shift+R`), or exit cleanly.

## Project Layout

```text
├── CMakeLists.txt
├── app.manifest                     # PerMonitorV2 DPI awareness
├── shaders/
│   ├── genie.hlsl                   # 48x48 Bézier plastic-sheet warp
│   ├── voxel_teleport.hlsl          # GPU-instanced 3D voxel assembly/dissolve
│   └── elastic_morph.hlsl           # DPI-aware 9-slice frame-preserving morph
├── src/
│   ├── common/Types.h               # Shared rects, presets, config, DWM bounds helper
│   ├── platform/                    # WindowFilter, WindowMasker, TaskbarLocator, WindowTracker
│   ├── capture/                     # D3DContext, WGC FrameCache + masked PrintWindow capture
│   ├── render/                      # Multi-monitor DirectComposition OverlayManager, EffectRenderer
│   ├── hook/                        # WinVfxHook64.dll (WH_CALLWNDPROC synchronous DWMWA_CLOAK)
│   ├── app/                         # TransitionOrchestrator, TrayApp, main entry point
│   └── spike/                       # Phase 0 empirical validation spike (vfx_spike.exe)
└── tests/
    └── winvfx_tests.cpp             # Automated unit, D3D11 shader compilation, and hook tests
```
