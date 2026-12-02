# WinVfx — Technical Architecture & Engineering Brief

**Version:** `v0.1.2` (commit `56bf8af`, Windows 11 Build `26300`, MSVC 2022 C++20, Windows SDK `10.0.26100.0`)  
**Purpose:** Technical handoff document for code review, architecture auditing, and diagnosing remaining edge-case timing blinks before expanding the VFX shader library.

---

## 1. Goal & Core Constraints

**WinVfx** is a native Windows 11 desktop window transition VFX engine (Genie/plastic-sheet warps, 3D GPU-instanced Voxel Teleport, 9-slice Elastic Morph) with four core design constraints:

1. **No `dwm.exe` injection or API detouring/patching.** Stay on documented Win32, WinRT (`Windows.Graphics.Capture`), Direct3D 11, and DirectComposition APIs.
2. **GPU-only hot path & zero idle GPU load.** Window captures live in VRAM (`ID3D11Texture2D` → `ID3D11ShaderResourceView`) with zero CPU readbacks during steady-state animations; the render loop sleeps in `MsgWaitForMultipleObjects` at `0%` GPU when idle.
3. **Zero-blink visual handoff.** Neither raw window flashes before an animation starts nor disappearance holes before/after an animation should occur.
4. **Fail-safe window integrity.** Force-killing (`taskkill /F`), crashing, pausing, or exiting `WinVfx.exe` must **never** leave any desktop window permanently invisible, cloaked, or missing from the taskbar.

---

## 2. Architecture & Module Map

```text
┌───────────────────────────────────────────────────────────────────────────┐
│ Target Desktop Processes (64-bit Win32 / WinUI 3 / UWP / Electron / MSIX) │
│   └─ WinVfxHook64.dll (WH_CALLWNDPROC, .shared section, RX ACL for MSIX)  │
│        • WM_SHOWWINDOW / SWP_SHOWWINDOW  ──► sync DWMWA_CLOAK=TRUE (Open) │
│        • SC_RESTORE / iconic exit        ──► sync DWMWA_CLOAK=TRUE (Rest) │
│        • SC_MINIMIZE / iconic (-32000)   ──► sync SendMessageTimeout(3)   │
│        • WinVfx_SetCloak(0)              ──► uncloak iff kPropCloaked set │
└───────────────────────────────┬───────────────────────────────────────────┘
                                │ PostMessage / SendMessageTimeout (UIPI allowed)
                                ▼
┌───────────────────────────────────────────────────────────────────────────┐
│ WinVfx.exe (C++20, Single-Instance System Tray Host, PerMonitorV2 DPI)    │
│                                                                           │
│  src/app/TrayApp            : Hidden host HWND, tray menu, SHELLHOOK,     │
│                               global hotkey Ctrl+Alt+Shift+R, UIPI filter │
│  src/platform/WindowTracker : SetWinEventHook (CREATE/SHOW/HIDE/DESTROY/  │
│                               MINIMIZESTART/END/LOCATIONCHANGE/UNCLOAKED/ │
│                               FOREGROUND) + WH_MOUSE_LL (pre-max click)   │
│  src/platform/WindowFilter  : App eligibility, excluded classes/processes │
│                               (msedgewebview2, Chrome_WidgetWin_0, etc.), │
│                               exclusive/borderless fullscreen detector    │
│  src/platform/WindowMasker  : Transient LWA_ALPHA=0 fallback, hookCloaked │
│                               tracking, per-HWND DWM transition suppress, │
│                               reversible SPI_SETANIMATION, 1.6s watchdog  │
│  src/platform/TaskbarLocator: Background MTA UIAutomation scanner for     │
│                               Shell_TrayWnd + Shell_SecondaryTrayWnd      │
│  src/capture/D3DContext     : Shared ID3D11Device (BGRA + MT protected),  │
│                               WinRT IDirect3DDevice, Borderless WGC req   │
│  src/capture/FrameCache     : LRU pool (max 12) of throttled WGC sessions │
│                               (80ms fg / 350ms bg / 0ms urgent) +         │
│                               PrintWindow(PW_RENDERFULLCONTENT) for Open  │
│  src/render/OverlayManager  : Per-monitor DComp premultiplied-alpha       │
│                               click-through overlays + D24S8 depth buffer │
│  src/render/EffectRenderer  : Pluggable HLSL pipelines + live hot-reload  │
│                               (genie.hlsl, voxel_teleport.hlsl,           │
│                                elastic_morph.hlsl)                        │
│  src/app/TransitionOrch.    : Active transition state machine, mid-flight │
│                               reversal, VSync overlap handoff, DwmFlush   │
└───────────────────────────────────────────────────────────────────────────┘
```

### Key Files
- **Build & Manifest**: [CMakeLists.txt](CMakeLists.txt), [app.manifest](app.manifest)
- **Hook DLL**: [src/hook/CbtHook.h](src/hook/CbtHook.h), [src/hook/CbtHook.cpp](src/hook/CbtHook.cpp) *(filename retained from initial `WH_CBT` attempt; now implements `WH_CALLWNDPROC` + `DWMWA_CLOAK`)*
- **Core App**: [src/app/main.cpp](src/app/main.cpp), [src/app/TransitionOrchestrator.h](src/app/TransitionOrchestrator.h), [src/app/TransitionOrchestrator.cpp](src/app/TransitionOrchestrator.cpp), [src/app/TrayApp.h](src/app/TrayApp.h), [src/app/TrayApp.cpp](src/app/TrayApp.cpp)
- **Platform**: [src/platform/WindowTracker.cpp](src/platform/WindowTracker.cpp), [src/platform/WindowMasker.cpp](src/platform/WindowMasker.cpp), [src/platform/WindowFilter.cpp](src/platform/WindowFilter.cpp), [src/platform/TaskbarLocator.cpp](src/platform/TaskbarLocator.cpp)
- **Capture & Render**: [src/capture/D3DContext.cpp](src/capture/D3DContext.cpp), [src/capture/FrameCache.cpp](src/capture/FrameCache.cpp), [src/render/OverlayManager.cpp](src/render/OverlayManager.cpp), [src/render/EffectRenderer.cpp](src/render/EffectRenderer.cpp)
- **Shaders**: [shaders/genie.hlsl](shaders/genie.hlsl), [shaders/voxel_teleport.hlsl](shaders/voxel_teleport.hlsl), [shaders/elastic_morph.hlsl](shaders/elastic_morph.hlsl)
- **Diagnostics & Tests**: [src/spike/main.cpp](src/spike/main.cpp), [tests/winvfx_tests.cpp](tests/winvfx_tests.cpp)

---

## 3. Empirical Windows 11 (Build 26300) Findings

Verified via `vfx_spike.exe` on a dual `2560×1440` desktop:

| Mechanism | Empirical Result | Design Implication |
|---|---|---|
| `GraphicsCaptureAccess::RequestAccessAsync(Borderless)` | Returns `Allowed` for unpackaged Win32 `.exe` (must call on MTA thread to avoid STA `.get()` assert). | No yellow WGC border; `IsBorderRequired(false)`, `IsCursorCaptureEnabled(false)`, `IncludeSecondaryWindows(true)`, `MinUpdateInterval` all work natively. |
| WGC Frame Dimensions & Latency | First GPU frame arrives in **`3.03 ms`**; dimensions match `DWMWA_EXTENDED_FRAME_BOUNDS` (`746×493`) **1:1**, *not* `GetWindowRect` (`760×500`, which includes invisible 7px resize shadows). | Always position overlay quads and crop `PrintWindow` bitmaps using `DWMWA_EXTENDED_FRAME_BOUNDS`. |
| `LWA_ALPHA = 0` vs WGC | WGC returns `0.0%` non-black (transparent/blank) when `LWA_ALPHA = 0`, and `80.2%` quantized pixels when `LWA_ALPHA = 1`. | `FrameCache::FrameArrived` MUST check `if (masker_.IsMasked(hwnd)) return;` so masked windows never clobber cached crisp VRAM textures. |
| `PrintWindow(PW_RENDERFULLCONTENT)` while masked/cloaked | Returns `ok=1`, `96.4–100%` crisp full-opacity pixels (`0xFF2D5FBE`) even when `LWA_ALPHA = 0` **or** `DWMWA_CLOAK = TRUE` (`15–48 ms`). | Enables invisible first-frame capture of newly opened windows while cloaked/masked. |
| `DWMWA_CLOAK = TRUE` | Cross-process returns `E_ACCESSDENIED`; **in-process** (via `WinVfxHook64.dll`) returns **`S_OK`** (`DWM_CLOAKED_APP = 1`). | Atomically hides WinUI 3, Mica/Acrylic backdrops, XAML Islands, and drop shadows without modifying `WS_EX_LAYERED`. |
| `DWMWA_TRANSITIONS_FORCEDISABLED` vs `SPI_SETANIMATION` | Cross-process `DWMWA_TRANSITIONS_FORCEDISABLED` returns `S_OK`, *but* for brand-new windows Windows starts its built-in **250 ms (`15–16` frame)** DWM open fade *before* out-of-process hooks run. | Temporarily set `SPI_SETANIMATION` (`iMinAnimate = 0`) while active and restore original value on pause/exit/crash/logout. |
| Taskbar UIAutomation | `Shell_TrayWnd` + `Shell_SecondaryTrayWnd` button scan takes **`~62 ms`**. | Must run asynchronously on a background MTA thread; transition-time anchor lookup is `<0.01 ms` from cache. |
| DirectComposition Overlay | `CreateSwapChainForComposition` (`DXGI_ALPHA_MODE_PREMULTIPLIED`, `FLIP_SEQUENTIAL`) + `WS_EX_NOREDIRECTIONBITMAP \| WS_EX_TRANSPARENT \| WS_EX_LAYERED \| WS_EX_NOACTIVATE \| WS_EX_TOOLWINDOW \| WS_EX_TOPMOST` + `WDA_EXCLUDEFROMCAPTURE`. | Zero CPU copies, true per-pixel alpha, immune to self-capture, click-through across processes. |

---

## 4. Transition Synchronization Protocols

### Open (New Window / Hide-to-Tray Re-Open)
1. `WinVfxHook64.dll` intercepts `WM_SHOWWINDOW(TRUE, lParam==0)` or `WM_WINDOWPOSCHANGING(SWP_SHOWWINDOW)` in-process, sets `DWMWA_TRANSITIONS_FORCEDISABLED = TRUE`, applies `DWMWA_CLOAK = TRUE`, sets `WinVfx_CloakedByHook` + `WinVfx_OpenedOnce` properties, and posts `wmHookShow(hwnd, 1)`.
2. `TransitionOrchestrator::ProcessPendingOpens()` ignores our own `DWM_CLOAKED_APP (1)` bit while still waiting for Windows' `DWM_CLOAKED_SHELL (2)` bit (e.g., UWP Calculator startup cloak) to clear.
3. Captures texture invisibly via cached WGC snapshot (for hide-to-tray re-opens like Steam, `0 ms`) or `FrameCache::CaptureMaskedSnapshot()` (`PrintWindow(PW_RENDERFULLCONTENT)`, cropped to `DWMWA_EXTENDED_FRAME_BOUNDS`). Fallback to `0 ms` WGC after `180 ms` if an exotic DirectX/Vulkan app returns blank `PrintWindow`.
4. Plays **Voxel Teleport** (`1.0 → 0.0`). On completion, sends `WinVfx_SetCloak(0)` to uncloak in-process and holds the flat 1:1 overlay for **2 VSync frames** (`handoffHoldFrames = 2`) before clearing.

### Minimize
1. `WinVfxHook64.dll` intercepts `WM_SYSCOMMAND(SC_MINIMIZE)` or `WM_WINDOWPOSCHANGING(x <= -10000 && y <= -10000)` (deduplicated via harmless `WinVfx_WasMinimized` property; window is **never** masked/cloaked while sitting minimized).
2. Sends synchronous `SendMessageTimeoutW(hostHwnd, wmHookShow, hwnd, 3, SMTO_ABORTIFHUNG, 45ms)`.
3. `WinVfx.exe` uses **strictly in-memory** cached metadata (`WindowTracker::GetCachedWindowInfo`, `FrameCache::GetSnapshot`, `TaskbarLocator` — zero Win32 messages back to target thread to prevent deadlock), renders Genie frame 0 (`progress = 0.0`) with `RenderFrame(false)`, and calls **`DwmFlush()`** so DWM composites the overlay before returning to the target app.
4. Target app proceeds to minimize off-screen behind the already-presented overlay; subsequent `EVENT_SYSTEM_MINIMIZESTART` is deduplicated.

### Restore (Un-Minimize)
1. `WinVfxHook64.dll` intercepts `SC_RESTORE` or `WM_WINDOWPOSCHANGING` moving out of iconic coords (`x > -10000 && y > -10000`) when `WinVfx_WasMinimized` is set, synchronously applies `DWMWA_CLOAK = TRUE`, and posts `wmHookShow(hwnd, 2)`.
2. `OnWindowRestore` checks both `masker_.IsHookCloaked(hwnd)` and live `DWM_CLOAKED_APP` (handling message-order races between `EVENT_SYSTEM_MINIMIZEEND` and `wmHookShow`). Plays **Genie** (`1.0 → 0.0`) using cached pre-minimize GPU texture, then uncloaks + 2-frame VSync overlap hold.
3. Orphan-cloak safety timer (`pendingRestoreCloaks_`): if `EVENT_SYSTEM_MINIMIZEEND` does not consume a Restore cloak within `150 ms`, it immediately uncloaks.

### Maximize / Unmaximize
1. Lightweight `WH_MOUSE_LL` (ignores `WM_MOUSEMOVE`; only inspects `WM_LBUTTONUP` in DPI-scaled caption Maximize button bounds `[right-98s .. right-44s, top .. top+44s]` and titlebar double-click `WM_LBUTTONDOWN`) calls `OnPreMaximizeIntent(hwnd)` *before* the click reaches the target app.
2. Commits 1:1 frozen overlay frame 0 **first** (`RenderFrame(false)`), then masks real window (`LWA_ALPHA = 0`) for up to `130 ms` hold.
3. `EVENT_OBJECT_LOCATIONCHANGE` (`IsZoomed` flip) upgrades the hold seamlessly into **9-Slice Elastic Morph** (`elastic_morph.hlsl`, keeping titlebar `36s`, caption buttons, side borders, and status bar `28s` at 1:1 scale), then unmasks + 1-frame overlap hold.

### Close / Hide-to-Tray
- `EVENT_OBJECT_HIDE` / `EVENT_OBJECT_DESTROY` triggers **Voxel Teleport** dissolve from the cached GPU snapshot (`RenderFrame(false)` immediate frame 0) with a `350 ms` per-HWND dedup guard.
- For hide-to-tray apps (`IsWindow(hwnd) && !IsWindowVisible(hwnd)`, e.g., Steam), the cached GPU snapshot is kept (WGC session paused), and `WinVfx_OpenedOnce` is cleared on `WM_SHOWWINDOW(FALSE)` so re-opening re-cloaks cleanly.

---

## 5. Technical Pitfalls Solved (Do Not Regress!)

1. **Fullscreen Self-Detection (`QUNS_BUSY`)**: `SHQueryUserNotificationState()` returns `QUNS_BUSY` because our own `WS_EX_TOPMOST` fullscreen overlays cover the monitors. **Fix**: Only check `QUNS_RUNNING_D3D_FULL_SCREEN` + non-self foreground borderless-fullscreen window bounds.
2. **Startup LRU Cache Eviction Order**: `EnumWindows` walks top-to-bottom in Z-order; inserting in order caused bottom-most old windows to evict active foreground windows from the 12-slot LRU pool. **Fix**: Register in reverse Z-order.
3. **Overlay Z-Order Slippage**: Previously-animated or newly-focused windows could render on top of another window's VFX. **Fix**: Re-assert `SetWindowPos(ov.hwnd, HWND_TOPMOST, ..., SWP_NOACTIVATE | SWP_NOREDRAW)` while an overlay is active.
4. **Win11 UWP Uncloak Burst Counter**: Counting non-trackable XAML/CoreWindow `EVENT_OBJECT_UNCLOAKED` events tripped virtual-desktop-switch burst suppression and skipped Calculator `Open`. **Fix**: Only count trackable top-level app windows (threshold `>= 4` in `100 ms`).
5. **MSVC `.shared` PE Section Zero-Init Trap**: Zero-initialized globals inside `#pragma data_seg(".shared")` are moved by MSVC into unshared `.bss`, causing hooked processes to always read `enabled == 0`. **Fix**: Pack all shared hook fields into one struct `SharedHookState g_shared = { 0x56465832u, ... }` with a non-zero magic initializer; keep PE section name `<= 8` chars (`.shared`).
6. **`TrayApp::WndProc` `WM_NCCREATE` Bug**: Calling `DefWindowProcW(hwnd_, ...)` before `hwnd_` was assigned returned `0`, failing `CreateWindowExW` and silently breaking tray icon, `SHELLHOOK`, and `WinVfxHook_Install`. **Fix**: Set `self->hwnd_ = hwnd;` inside `WM_NCCREATE` and test `TrayApp::Init()` in `winvfx_tests`.
7. **`HCBT_CREATEWND` Pre-`WM_NCCREATE` Failure & UIPI**: `SetLayeredWindowAttributes` fails inside `HCBT_CREATEWND` before `WM_NCCREATE` completes, and AppContainer apps are blocked from posting to our host HWND without `ChangeWindowMessageFilterEx(hwnd_, wmHookShow_, MSGFLT_ALLOW, nullptr)`. **Fix**: Switched to `WH_CALLWNDPROC` + in-process `DWMWA_CLOAK` + `ChangeWindowMessageFilterEx`.
8. **AppContainer / MSIX DLL Load ACL**: Windows blocks `SetWindowsHookExW` from loading a DLL into AppContainer apps (WhatsApp, Snipping Tool, Store Notepad) unless the DLL grants Read+Execute to `ALL APPLICATION PACKAGES` (`*S-1-15-2-1`). **Fix**: CMake post-build `icacls "$<TARGET_FILE:WinVfxHook64>" /grant "*S-1-15-2-1:(RX)" /Q`.
9. **Minimized Windows Stuck Invisible on Stop/Kill**: Persistently masking minimized windows at `LWA_ALPHA = 0` left apps invisible if `WinVfx` was killed (`Stop-Process`/`taskkill`), and `main.cpp` originally unhooked `WinVfxHook64.dll` *before* `CancelAllAndRestore()`. **Fix**: Never leave idle/minimized windows masked; cloak only transiently at Restore time; always restore/uncloak *before* unhooking; added `WinVfx.exe --restore-all`.
10. **Unguarded `HWND_BROADCAST` Uncloak & Embedded WebView2 Spawning 2nd WhatsApp Taskbar Window**:
    - `WinVfx_SetCloak(0)` broadcast without checking `WinVfx_CloakedByHook` uncloaked `WhatsApp.Root`'s own hidden background window.
    - Pre-masking & `SWP_FRAMECHANGED`-restoring `msedgewebview2.exe` (`Chrome_WidgetWin_0` / `Chrome_WidgetWin_1`) made Windows Shell create a 2nd WhatsApp taskbar entry.
    - **Fix**: Guard uncloak with `GetPropW(hwnd, kPropCloaked) != nullptr`; exclude `msedgewebview2.exe`, `Chrome_WidgetWin_0`, and shell hosts everywhere; never call `SWP_FRAMECHANGED`/`RedrawWindow` on invisible windows.
11. **`win32k` `WS_MINIMIZE` Timing Asymmetry**:
    - On **Restore**, `win32k` clears `WS_MINIMIZE` (`IsIconic == FALSE`) *before* `WM_WINDOWPOSCHANGING`.
    - On **taskbar-click Minimize** (`ShowWindowAsync(SW_MINIMIZE)`), `win32k` sets `WS_MINIMIZE` (`IsIconic == TRUE`) *before* `WM_WINDOWPOSCHANGING(-32000, -32000)`.
    - **Fix**: Track minimize state with harmless `WinVfx_WasMinimized` property; do not gate `notifyPreMinimize` on `!IsIconic(target)`.
12. **Locked Hook DLL During Development Rebuilds**: Desktop processes hold `WinVfxHook64.dll` mapped until they pump a message after `UnhookWindowsHookEx`. **Fix**: Broadcast `WM_NULL` after unhook; during dev builds, rename the old DLL aside (`WinVfxHook64.dll.old.<ts>`) before linking.

---

## 6. Known Remaining Issues & Areas for Review

These are the exact areas worth investigating in the next review session:

### A. Residual Rare Blink on Minimize / Restore / Open (Primary Review Target)
Although **much** improved after `v0.1.2`, a subtle blink still occurs **just before the effect starts**, with a very telling visual signature:
- **Most apps (e.g., Win11 Notepad)**: an **empty window frame** (border/shadow with empty interior) flashes right before the effect starts.
- **Steam (`steamwebhelper.exe`)**: an **all-black (`#000000`) client rect** flashes right before the effect starts.

That exact signature narrows the root cause down to **frame-0 cloaking happening too late or being skipped** (not post-uncloak occlusion repaint):

1. **Borderless / Custom-Chrome Apps Skipped by `CbtHook.cpp` (Explains Steam's All-Black Flash!)**:
   - `IsEligibleTopLevelWindow()` in `src/hook/CbtHook.cpp` currently requires `(style & (WS_CAPTION | WS_SYSMENU)) == (WS_CAPTION | WS_SYSMENU)` or a hardcoded class allowlist (`ApplicationFrameWindow`, `Chrome_WidgetWin_1`, `MozillaWindowClass`, `CASCADIA_HOSTING_WINDOW_CLASS`, `XamlWindow`).
   - Steam (`steamwebhelper.exe`, class `SDL_app`) and many modern custom-chrome apps (Discord, Spotify, Electron frameless windows) omit `WS_CAPTION` and are therefore **skipped by `WinVfxHook64.dll`**, falling back to out-of-process `EVENT_SYSTEM_MINIMIZEEND` — where Chromium/CEF briefly displays its black `#000000` un-repainted surface for 1 frame before we mask it!
   - **Recommended Fix**: Broaden `IsEligibleTopLevelWindow()` in `CbtHook.cpp` (e.g., include `SDL_app`, or accept unowned non-toolwindow non-child windows with `WS_MINIMIZEBOX` or `WS_SYSMENU` or `WS_THICKFRAME`!).
2. **Empty Non-Client Frame Flash Before Effect Starts (Explains Notepad's Empty Frame!)**:
   - Two mechanisms cause an empty DWM border/shadow frame right before the effect starts:
     - **On `Open`**: If `DWMWA_CLOAK = TRUE` is only applied in `WM_SHOWWINDOW` / `WM_WINDOWPOSCHANGING` instead of earlier at `WM_CREATE`, or if `WinVfxHook64.dll` wasn't triggered and it fell back to `[CREATE-PREMASK]` (`LWA_ALPHA = 0`), Windows 11 DWM can draw the rounded non-client border/shadow frame for 1 tick before client content paints (and `LWA_ALPHA = 0` does not always suppress DWM's initial non-client border/shadow on WinUI 3 windows the way `DWMWA_CLOAK = TRUE` does).
     - **On `Restore`**: Check `--console` to confirm whether Notepad hits `[HOOK-CLOAK] ... Restore` → `[PLAY-CLOAKED] Restore` or falls back to `[PLAY] Restore`. On taskbar-click Restore, `win32k` may send `WM_NCACTIVATE` / `WM_NCPAINT` or commit the non-client frame before `WM_WINDOWPOSCHANGING` fires; also verify `WinVfxHook64.dll`'s `ALL APPLICATION PACKAGES` ACL works for `Microsoft.WindowsNotepad` (and check if `WM_CREATE` cloaking + `DwmFlush()` on `SC_RESTORE` / `WM_WINDOWPOSCHANGING` eliminates the empty frame completely).
   - **Note on `DWMWA_NCRENDERING_POLICY`**: Disabling DWM non-client rendering (`DWMNCRP_DISABLED`) falls back to classic Win32 frame painting rather than hiding the frame — only `DWMWA_CLOAK = TRUE` applied *before* DWM's first non-client frame commit hides both the border/shadow and the interior cleanly.
3. **Taskbar-Click Minimize GPU Fence vs `DwmFlush()`**:
   - On taskbar-click Minimize (`explorer.exe` → `ShowWindowAsync(SW_MINIMIZE)`), verify `ID3D11DeviceContext::Flush()` before `DwmFlush()` (or `DCompositionWaitForCompositorClock`) so D3D11 overlay frame 0 is guaranteed retired on the GPU before `DwmFlush()` returns to the minimizing app.
4. **Unhooked / Elevated / 32-Bit Apps**:
   - Check `--console` on the blinking app: did it print `[HOOK-CLOAK]` + `[PLAY-CLOAKED] Restore` and `[PLAY-SYNC] Minimize`?
   - If not:
     - **Elevated (Admin) apps** (e.g., Admin PowerShell / Admin VS / Task Manager elevated): UIPI blocks `WH_CALLWNDPROC` and `SetWindowLongPtr`. (Only solvable via signed `uiAccess="true"` manifest or running elevated.)
     - **32-bit (WOW64) apps**: `WinVfxHook64.dll` only hooks 64-bit processes; 32-bit apps need a matching `WinVfxHook32.dll` + tiny 32-bit host helper process.
     - **Apps minimizing via `SW_HIDE` / custom taskbar logic** (Electron/Chromium/WebView2 custom frames) that bypass `WM_SYSCOMMAND(SC_MINIMIZE)`.
5. **`RenderFrame(false)` + `StepAndRender()` Double-Frame Jump**:
   - On `OnWindowMinimize(..., syncFlush=true)`: `RenderFrame(false)` draws `progress = 0.0` (exact 1:1 window), then `DwmFlush()` waits up to `16.6 ms`, and then `StepAndRender()` starts advancing `elapsedSec` from `0.0`. Verify `hasPrevFrameTime_` resets cleanly and `EnsureTopmost` runs *before* `DwmFlush()` (it currently does inside `RenderFrame(false)`).
6. **Restore First-Frame Handoff When `OnHookWindowShown(hwnd, 2)` Arrives *After* `EVENT_SYSTEM_MINIMIZEEND`**:
   - In `OnWindowRestore`, we added a live `DWMWA_CLOAKED` check (`cloakedVal & DWM_CLOAKED_APP`). However, if `OnWindowRestore` runs *before* `wmHookShow(hwnd, 2)` is dequeued, `pendingRestoreCloaks_` is added *after* `OnWindowRestore` already started `active_`, then immediately pruned on the next `CheckPreMaskExpiry()` (harmless, since `animating == true`). Still worth auditing for any rapid double-click minimize/restore interruption edge case!

### B. Other Planned Improvements (Not Yet Implemented)
- **Keyboard Maximize/Unmaximize (`Win+Up` / `Win+Down`)**: Currently mouse clicks get `[PLAY-SEAMLESS]` via `WH_MOUSE_LL` pre-mask hold, while keyboard shortcuts fall back to out-of-process `LOCATIONCHANGE` (1-frame blink). Can be made zero-blink using the same `WH_CALLWNDPROC` `SC_MAXIMIZE` / `DwmFlush()` pattern as Minimize.
- **Persistent Config & Exclusions**: Save tray preferences and per-app exclusions to `%APPDATA%/WinVfx/config.json` (currently in-memory defaults).
- **VFX Library Expansion**: Add Glass Shatter (Voronoi shards), Portal/Wormhole, Fire/Pixel Dissolve, Compiz Wobbly Windows (live drag), and particle trails for Voxel Teleport.

---

## 7. Build, Test, & Debug Reference

```powershell
# Configure (Visual Studio 2022 x64, Windows 11 SDK 10.0.26100)
cmake -S c:\Dev\Vibe\Windows -B c:\Dev\Vibe\Windows\build -G "Visual Studio 17 2022" -A x64

# Build (use /m:1 /nr:false to avoid MSBuild multi-node named-pipe hangs in sandboxed shells)
cmake --build c:\Dev\Vibe\Windows\build --config Release -- /m:1 /nr:false

# If WinVfxHook64.dll is mapped by another desktop process during dev rebuilds, rename aside first:
$dll = "c:\Dev\Vibe\Windows\build\Release\WinVfxHook64.dll"
if (Test-Path $dll) { Rename-Item $dll ("WinVfxHook64.dll.old." + [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()) -Force }

# Run automated unit + hardware D3D11 shader compilation + hook tests (29 checks)
c:\Dev\Vibe\Windows\build\Release\winvfx_tests.exe

# Run live app with diagnostic console
Start-Process c:\Dev\Vibe\Windows\build\Release\WinVfx.exe -ArgumentList "--console"

# Emergency one-shot recovery (unmasks stuck LWA_ALPHA=0 windows, uncloaks hook-cloaked windows, restores SPI_SETANIMATION)
c:\Dev\Vibe\Windows\build\Release\WinVfx.exe --restore-all
```
