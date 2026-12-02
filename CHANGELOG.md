# Changelog

All notable changes to **WinVfx** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [0.1.1] - 2026-12-02

### Fixed
- **Minimized Windows Getting Stuck Invisible After Stopping WinVfx**:
  - Removed persistent `LWA_ALPHA = 0` pre-masking on minimized and hidden-to-tray windows so idle/minimized windows remain 100% untouched even if `WinVfx.exe` is force-terminated (`Stop-Process` / `taskkill`).
  - Added synchronous in-process `DWMWA_CLOAK = TRUE` on Restore (`SC_RESTORE` and leaving iconic coordinates in `WM_WINDOWPOSCHANGING`) inside `WinVfxHook64.dll` so Restore stays zero-blink without ever leaving minimized windows masked.
  - Fixed shutdown and crash/console-ctrl teardown order to restore/uncloak all windows *before* uninstalling `WinVfxHook64.dll`, and added `SWP_FRAMECHANGED` on `GWL_EXSTYLE` restoration.
  - Added `WinVfx.exe --restore-all` one-shot CLI recovery mode to immediately unmask any stuck window and restore global window animation settings.

## [0.1.0] - 2026-12-02

### Added
- **Phase 0 Validation Spike (`vfx_spike.exe`)**:
  - Empirically verified borderless `Windows.Graphics.Capture` (`RequestAccessAsync(Borderless) => Allowed`, `3.03 ms` first frame), exact `DWMWA_EXTENDED_FRAME_BOUNDS` pixel alignment, cross-process `DWMWA_TRANSITIONS_FORCEDISABLED`, `DirectComposition` premultiplied-alpha click-through overlays, `PrintWindow(PW_RENDERFULLCONTENT)` on masked/cloaked surfaces, and in-process `DWMWA_CLOAK`.
- **Core Multi-Monitor VFX Engine (`WinVfx.exe`)**:
  - Per-monitor `Direct3D 11` + `DirectComposition` premultiplied-alpha click-through overlays with hardware `D24S8` depth buffers, `WDA_EXCLUDEFROMCAPTURE`, topmost Z-order lock, and `0%` idle GPU sleep.
  - LRU-capped throttled **WGC GPU Frame Cache** (`FrameCache`) preserving full-opacity VRAM snapshots across minimize, maximize, hide-to-tray, and close events.
  - Background MTA **UIAutomation Taskbar Locator** (`TaskbarLocator`) scanning both `Shell_TrayWnd` and `Shell_SecondaryTrayWnd` with cursor-origin launch fallback.
  - Full window lifecycle tracking (`WindowTracker`) covering Open, Close, Minimize, Restore, Maximize, Unmaximize, mid-flight reversal, and hide-to-tray apps (e.g., Steam).
- **Zero-Blink Transition Pipeline**:
  - **`WinVfxHook64.dll`**: Minimal `WH_CALLWNDPROC` hook using a shared PE section (`.shared`) to synchronously apply `DWMWA_CLOAK = TRUE` on `WM_SHOWWINDOW` / `SWP_SHOWWINDOW` before DWM composites frame 0 (eliminating Open blink on WinUI 3, Mica, UWP, WPF, and Win32 apps), with UIPI message-filter allowlisting and self-healing auto-uncloak on host exit/crash.
  - Pre-masked minimized & hidden-to-tray windows for zero-blink Restore and tray re-open.
  - Lightweight `WH_MOUSE_LL` pre-click Maximize/Unmaximize hold (`[PLAY-SEAMLESS]`) + 1–2 frame VSync overlap handoff on unmask.
  - Reversible `SPI_SETANIMATION` (`iMinAnimate = 0`) suppression while active so built-in Windows 250 ms DWM open animations never race with custom VFX.
- **Pluggable HLSL VFX Shaders** (with live hot-reload from system tray):
  - `genie.hlsl`: `48×48` S-curve Bézier plastic-sheet funnel warp with curvature specular sheen.
  - `voxel_teleport.hlsl`: GPU-instanced 3D textured voxel chunks with wave stagger, swirl arcs, 3D tumble, directional lighting, holographic rim glow, and exact `z = 0` pixel alignment.
  - `elastic_morph.hlsl`: DPI-aware 9-slice frame-preserving morph keeping titlebar, caption buttons, borders, and status bar at 1:1 scale during Maximize/Unmaximize.
- **System Tray UI & Safety Mechanisms**:
  - Programmatic tray icon with menu controls for Enable/Pause, presets (*Hybrid*, *Genie*, *Voxel Teleport*), speed (`280 / 360 / 550 ms`), voxel grid density (`24×16 / 32×20 / 48×30`), fullscreen game auto-pause, shader hot-reload, panic restore (`Ctrl+Alt+Shift+R`), and clean exit.
  - `1.6 s` unmask/uncloak watchdog, unhandled-exception / `WM_ENDSESSION` cleanup hooks, and `--console` live diagnostic mode.
- **Automated Test Suite (`winvfx_tests.exe`)**:
  - 27 automated checks covering multi-monitor geometry, progress/reversal math, taskbar matching, window filtering, preset routing, hardware D3D11 compilation of all 3 HLSL shaders, `TrayApp` initialization, and `WinVfxHook64.dll` load/install/uninstall.
