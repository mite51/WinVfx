# Changelog

All notable changes to **WinVfx** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [0.1.3] - 2026-12-02

### Added
- **Automated VSync Filmstrip & Blink Regression Tool (`vfx_diag.exe`)**:
  - Uses `Windows.Graphics.Capture` (`CreateForMonitor` at `0 ms` interval) to record every DWM compositor VSync frame into VRAM around live Notepad, Steam, borderless `SDL_app`, and UWP Calculator transitions across both monitors.
  - Correlates `WinVfx.exe --diag-log` QPC timestamps (`--allow-capture-overlay`), generates labeled 4×4 PNG contact sheets via WIC, and automatically flags pre-`[PLAY]` blinks, empty-frame flashes, black-rect flashes, and post-play disappearance holes.
- **Opt-In Diagnostic CLI Flags (`WinVfx.exe`)**:
  - Added `--diag-log <path>` (QPC-timestamped unbuffered log output), `--allow-capture-overlay` (skips `WDA_EXCLUDEFROMCAPTURE` during visual regression testing), and clean `WM_CLOSE` teardown on `WinVfxTrayClass`.

### Fixed
- **Zero-Blink Cold 1st-Attempt Restore & Open (Steam All-Black Flash + Win11 Empty Frame)**:
  - Eliminated live `UnmaskWindow()` + WGC capture on cache-miss Restore (e.g., already-minimized Steam or Notepad on 1st Restore after launch); replaced with non-blocking cloaked `ProcessPendingRestores()` (`PrintWindow(PW_RENDERFULLCONTENT)` up to `260 ms` while cloaked, or single clean uncloak if GPU-suspended — never uncloak-then-remask).
  - Raised cloaked Open `PrintWindow` budget from `180 ms` to `380 ms` and replaced the live-uncloak WGC fallback with a single clean uncloak so slow cold-start windows never flash before Voxel Teleport.
  - Skipped redundant cross-process `WS_EX_LAYERED` `CREATE-PREMASK` on 64-bit apps when `WinVfxHook64.dll` is active (keeping it for 32-bit WOW64 apps) and added exact cross-process `GetPropW(hwnd, L"WinVfx_CloakedByHook")` checks in `OnWindowOpen` and `OnWindowRestore` to eliminate `PostMessage` ordering races.
- **Borderless Custom-Chrome Apps (`SDL_app`, Steam, Electron, Discord, Spotify)**:
  - Broadened `IsEligibleTopLevelWindow()` in `WinVfxHook64.dll` and `EVENT_OBJECT_CREATE` in `WindowTracker` to include borderless app windows carrying `WS_MINIMIZEBOX | WS_MAXIMIZEBOX`, `WS_EX_APPWINDOW`, or `SDL_app` while preserving all WhatsApp / `msedgewebview2.exe` / `Chrome_WidgetWin_0` / shell exclusions.
- **Hook Architecture, Stale `.shared` Recovery, & LPAC ACL**:
  - Added companion `WH_CBT` (`HCBT_MINMAX` only) + `WM_QUERYOPEN` + `!IsIconic && curRect <= -10000` guard in `WM_WINDOWPOSCHANGING` so Minimize never false-triggers Restore and already-minimized windows cloak synchronously before frame 0.
  - Fixed `WinVfxHook_Install()` short-circuiting on stale `g_shared.callWndHook` handles left in `.shared` RAM after `Stop-Process` / crash when other desktop processes kept `WinVfxHook64.dll` mapped.
  - Granted `ALL RESTRICTED APPLICATION PACKAGES` (`*S-1-15-2-2:(RX)`) alongside `*S-1-15-2-1:(RX)` on `WinVfxHook64.dll` for LPAC AppContainer compatibility.
- **Zero-Disappearance-Hole Close (Win32 + UWP Calculator)**:
  - Added synchronous Pre-Close / Pre-Hide handshake (`kind = 4` on `WM_SHOWWINDOW(FALSE)`, `SWP_HIDEWINDOW`, and `WM_DESTROY`) with `OverlayManager::FlushGpuAndWaitCommit()` (`ID3D11DeviceContext::Flush` + `IDCompositionDevice3::WaitForCommitCompletion`) + `DwmFlush()` before letting DWM remove the real window.
  - Added `WH_GETMESSAGE` interception of posted `WM_CLOSE`/`SC_CLOSE` and `WH_MOUSE_LL` paired caption `X` click handling specifically for UWP `ApplicationFrameWindow` (fixing Calculator's pre-`SW_HIDE` cloaking on both taskbar close and titlebar `X` close).
- **Voxel Teleport Backface Mirroring & Top/Left Frame Duplication**:
  - Switched `EffectRenderer::DrawVoxelTeleport` from `rsNoCull_` to `rsBackCull_` and tightened `dsEnabled_` depth comparison to `D3D11_COMPARISON_LESS`, preventing the horizontally-mirrored cube back face from overdrawing flat (`z = 0`) voxel cells on Open and Close.

### Tests
- Expanded `winvfx_tests.exe` to **30/30** passing checks (added stale `.shared` host HWND recovery test).
- Verified **0 blink frames** via `vfx_diag.exe` across Notepad (Open/Min/Restore on Monitor 0 & Monitor 1), real Steam (cold 1st Restore), borderless `SDL_app` (Open/Restore), and UWP Calculator (Open/Min/Restore/Close).

## [0.1.2] - 2026-12-02

### Fixed
- **AppContainer / MSIX Hook Loading (WhatsApp, Snipping Tool, Store Apps)**:
  - Granted `ALL APPLICATION PACKAGES` (`*S-1-15-2-1`) Read+Execute ACL on `WinVfxHook64.dll` via CMake post-build so `WH_CALLWNDPROC` loads cleanly into sandboxed MSIX apps.
- **Duplicate Taskbar Window on WebView2 Apps (e.g., WhatsApp)**:
  - Guarded `WinVfx_SetCloak(0)` in `WinVfxHook64.dll` with `WinVfx_CloakedByHook` property so `HWND_BROADCAST` never uncloaks an app's own hidden background windows.
  - Excluded embedded WebView2 host (`msedgewebview2.exe`), `Chrome_WidgetWin_0`, and shell host processes across `WindowFilter`, `WindowTracker`, and `WinVfxHook64.dll`; prevented `SWP_FRAMECHANGED` / `RedrawWindow` calls on invisible windows.
  - Tightened Restore cloak triggers to genuine restore transitions (`SC_RESTORE` / leaving iconic `-32000,-32000` coordinates) and added a `150 ms` orphan-cloak auto-uncloak guard.
- **Minimize & Restore VSync Synchronization**:
  - Added synchronous Pre-Minimize notification (`SendMessageTimeoutW`) + `DwmFlush()` VSync barrier so Genie frame 0 is composited on screen *before* DWM hides the real window (fixing intermittent titlebar & taskbar-click minimize blinks).
  - Tracked minimized state via harmless `WinVfx_WasMinimized` property (surviving `win32k` clearing `WS_MINIMIZE` before `WM_WINDOWPOSCHANGING`) and added live `DWM_CLOAKED_APP` detection in `OnWindowRestore`.
  - Added immediate frame-0 `RenderFrame(false)` commit on Minimize and Close transitions.

### Tests
- Expanded `winvfx_tests.exe` to **29/29** passing checks (added `msedgewebview2.exe` and `Chrome_WidgetWin_0` exclusion tests).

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
