# WinVfx — Technical Architecture & Engineering Brief

**Version:** `v0.1.3` (Windows 11 Build `26300`, MSVC 2022 C++20, Windows SDK `10.0.26100.0`)  
**Purpose:** Technical architecture reference, empirical Windows 11 findings, solved pitfalls, and VSync diagnostic workflow for **WinVfx** before expanding the VFX shader library.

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
│   └─ WinVfxHook64.dll (WH_CALLWNDPROC + WH_CBT + WH_GETMESSAGE, .shared)  │
│        • WM_SHOWWINDOW / SWP_SHOWWINDOW  ──► sync DWMWA_CLOAK=TRUE (Open) │
│        • HCBT_MINMAX / WM_QUERYOPEN /    ──► sync DWMWA_CLOAK=TRUE (Rest) │
│          iconic exit (!IsIconic+rect)                                     │
│        • HCBT_MINMAX / SC_MINIMIZE /     ──► sync SendMessageTimeout(3)   │
│          iconic (-32000)                                                  │
│        • SW_HIDE / SWP_HIDEWINDOW /      ──► sync SendMessageTimeout(4)   │
│          UWP posted WM_CLOSE                                              │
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
│                               FOREGROUND) + WH_MOUSE_LL (pre-max & UWP X) │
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
- **Hook DLL**: [src/hook/CbtHook.h](src/hook/CbtHook.h), [src/hook/CbtHook.cpp](src/hook/CbtHook.cpp) *(implements `WH_CALLWNDPROC` + `WH_CBT` (`HCBT_MINMAX`) + `WH_GETMESSAGE` (posted UWP `WM_CLOSE`) + in-process `DWMWA_CLOAK`)*
- **Core App**: [src/app/main.cpp](src/app/main.cpp), [src/app/TransitionOrchestrator.h](src/app/TransitionOrchestrator.h), [src/app/TransitionOrchestrator.cpp](src/app/TransitionOrchestrator.cpp), [src/app/TrayApp.h](src/app/TrayApp.h), [src/app/TrayApp.cpp](src/app/TrayApp.cpp)
- **Platform**: [src/platform/WindowTracker.cpp](src/platform/WindowTracker.cpp), [src/platform/WindowMasker.cpp](src/platform/WindowMasker.cpp), [src/platform/WindowFilter.cpp](src/platform/WindowFilter.cpp), [src/platform/TaskbarLocator.cpp](src/platform/TaskbarLocator.cpp)
- **Capture & Render**: [src/capture/D3DContext.cpp](src/capture/D3DContext.cpp), [src/capture/FrameCache.cpp](src/capture/FrameCache.cpp), [src/render/OverlayManager.cpp](src/render/OverlayManager.cpp), [src/render/EffectRenderer.cpp](src/render/EffectRenderer.cpp)
- **Shaders**: [shaders/genie.hlsl](shaders/genie.hlsl), [shaders/voxel_teleport.hlsl](shaders/voxel_teleport.hlsl), [shaders/elastic_morph.hlsl](shaders/elastic_morph.hlsl)
- **Diagnostics & Tests**: [src/diag/main.cpp](src/diag/main.cpp) (`vfx_diag.exe`), [src/spike/main.cpp](src/spike/main.cpp), [tests/winvfx_tests.cpp](tests/winvfx_tests.cpp)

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
1. `WinVfxHook64.dll` intercepts `WM_SHOWWINDOW(TRUE, lParam==0)` or `WM_WINDOWPOSCHANGING(SWP_SHOWWINDOW)` in-process (for standard, UWP, and borderless custom-chrome apps including `SDL_app`), sets `DWMWA_TRANSITIONS_FORCEDISABLED = TRUE`, applies `DWMWA_CLOAK = TRUE`, sets `WinVfx_CloakedByHook` + `WinVfx_OpenedOnce` properties, and posts `wmHookShow(hwnd, 1)`. On 64-bit apps with the hook DLL active, cross-process `CREATE-PREMASK` (`WS_EX_LAYERED`) is skipped so `DWMWA_CLOAK` operates without mutating extended styles (retained for 32-bit WOW64 fallback).
2. `OnWindowOpen()` also checks `GetPropW(hwnd, L"WinVfx_CloakedByHook") != nullptr` directly cross-process so `HSHELL_WINDOWCREATED` racing ahead of `wmHookShow` never drops off the cloaked path. `ProcessPendingOpens()` ignores our own `DWM_CLOAKED_APP (1)` bit while waiting for Windows' `DWM_CLOAKED_SHELL (2)` bit (e.g., UWP Calculator startup cloak) to clear.
3. Captures texture invisibly via cached WGC snapshot (for hide-to-tray re-opens like Steam, `0 ms`) or `FrameCache::CaptureMaskedSnapshot()` (`PrintWindow(PW_RENDERFULLCONTENT)`, cropped to `DWMWA_EXTENDED_FRAME_BOUNDS`) with up to `380 ms` budget for cold launches. If still blank at `380 ms`, uncloaks cleanly *once* and warms WGC (never uncloak-then-remask).
4. Plays **Voxel Teleport** (`1.0 → 0.0`, backface-culled with `rsBackCull_` + `D3D11_COMPARISON_LESS`). On completion, sends `WinVfx_SetCloak(0)` to uncloak in-process and holds the flat 1:1 overlay for **2 VSync frames** (`handoffHoldFrames = 2`) before clearing.

### Minimize
1. `WinVfxHook64.dll` intercepts `HCBT_MINMAX` (`SW_MINIMIZE` / `SW_SHOWMINIMIZED` / `SW_FORCEMINIMIZE`), `WM_SYSCOMMAND(SC_MINIMIZE)`, or `WM_WINDOWPOSCHANGING(x <= -10000 && y <= -10000)` (deduplicated via harmless `WinVfx_WasMinimized` property; window is **never** masked/cloaked while sitting minimized).
2. Sends synchronous `SendMessageTimeoutW(hostHwnd, wmHookShow, hwnd, 3, SMTO_ABORTIFHUNG, 65ms)`.
3. `WinVfx.exe` uses **strictly in-memory** cached metadata (`WindowTracker::GetCachedWindowInfo`, `FrameCache::GetSnapshot`, `TaskbarLocator` — zero Win32 messages back to target thread to prevent deadlock), renders Genie frame 0 (`progress = 0.0`) with `RenderFrame(false)`, calls **`OverlayManager::FlushGpuAndWaitCommit()`** (`ID3D11DeviceContext::Flush` + `IDCompositionDevice3::WaitForCommitCompletion`) and **`DwmFlush()`** so DWM composites the overlay before returning to the target app.
4. Target app proceeds to minimize off-screen behind the already-presented overlay; subsequent `EVENT_SYSTEM_MINIMIZESTART` is deduplicated.

### Restore (Un-Minimize)
1. `WinVfxHook64.dll` intercepts `HCBT_MINMAX` (`SW_RESTORE` / `SW_SHOWNORMAL` / `SW_SHOWMAXIMIZED`), `WM_QUERYOPEN`, `SC_RESTORE`, or `WM_WINDOWPOSCHANGING` (`!IsIconic(hwnd)` leaving iconic coords `curRect <= -10000` or `WinVfx_WasMinimized` set), synchronously applies `DWMWA_CLOAK = TRUE`, and posts `wmHookShow(hwnd, 2)`.
2. `OnWindowRestore` checks `GetPropW(hwnd, L"WinVfx_CloakedByHook") != nullptr` *before* snapshot lookup. If a cached WGC snapshot exists (`freshCap = 0`), plays **Genie** (`1.0 → 0.0`) immediately.
3. On a cold cache-miss 1st Restore (e.g., Steam or Notepad already minimized when `WinVfx` launched), **never** calls `UnmaskWindow()` into WGC; instead queues a non-blocking cloaked `PendingRestore` (`ProcessPendingRestores()` polling `PrintWindow(PW_RENDERFULLCONTENT)` up to `260 ms` while cloaked — animating the crisp painted frame with zero black/empty flash, or cleanly uncloaking *once* if GPU-suspended).
4. Orphan-cloak safety timer (`pendingRestoreCloaks_`): if neither `active_` nor `pendingRestores_` consumes a Restore cloak within `350 ms`, it immediately uncloaks.

### Maximize / Unmaximize
1. Lightweight `WH_MOUSE_LL` (ignores `WM_MOUSEMOVE`; only inspects `WM_LBUTTONUP` in DPI-scaled caption Maximize button bounds `[right-98s .. right-46s, top .. top+44s]` and titlebar double-click `WM_LBUTTONDOWN`) calls `OnPreMaximizeIntent(hwnd)` *before* the click reaches the target app.
2. Commits 1:1 frozen overlay frame 0 **first** (`RenderFrame(false)`), then masks real window (`LWA_ALPHA = 0`) for up to `130 ms` hold.
3. `EVENT_OBJECT_LOCATIONCHANGE` (`IsZoomed` flip) upgrades the hold seamlessly into **9-Slice Elastic Morph** (`elastic_morph.hlsl`, keeping titlebar `36s`, caption buttons, side borders, and status bar `28s` at 1:1 scale), then unmasks + 1-frame overlap hold.

### Close / Hide-to-Tray
1. **Win32 / Custom-Chrome apps**: `WinVfxHook64.dll` intercepts `WM_SHOWWINDOW(FALSE, 0)`, `WM_WINDOWPOSCHANGING(SWP_HIDEWINDOW)`, and `WM_DESTROY` (*after* any *"Save changes?"* `WM_CLOSE` prompt is resolved, while the window is still visible) and sends synchronous `SendMessageTimeoutW(..., kind = 4, 65ms)`.
2. **UWP `ApplicationFrameWindow` (Calculator, Settings, Photos)**: `ApplicationFrameHost.exe` cloaks the window *inside* `WM_CLOSE` before calling `SW_HIDE`, and titlebar **`X`** clicks go through `ApplicationFrameTitleBarWindow` directly. Handled via companion `WH_GETMESSAGE` hook on posted `WM_CLOSE` / `SC_CLOSE` (taskbar/Alt+F4 close) + `WH_MOUSE_LL` paired `WM_LBUTTONDOWN`/`WM_LBUTTONUP` on the DPI-scaled top-right `X` button (`[right-46s .. right, top .. top+40s]`).
3. `OnWindowClose(..., syncFlush = true)` commits exact 1:1 Voxel Teleport frame 0 (`progress = 0.0`) + `FlushGpuAndWaitCommit()` + `DwmFlush()` *before* the real window hides/cloaks/destroys; subsequent `EVENT_OBJECT_HIDE` / `EVENT_OBJECT_DESTROY` is deduplicated within `350 ms` (evicting `FrameCache` once `!IsWindow(hwnd)`, or pausing & keeping the snapshot for hide-to-tray apps like Steam).

---

## 5. Technical Pitfalls Solved (Do Not Regress!)

1. **Fullscreen Self-Detection (`QUNS_BUSY`)**: `SHQueryUserNotificationState()` returns `QUNS_BUSY` because our own `WS_EX_TOPMOST` fullscreen overlays cover the monitors. **Fix**: Only check `QUNS_RUNNING_D3D_FULL_SCREEN` + non-self foreground borderless-fullscreen window bounds.
2. **Startup LRU Cache Eviction Order**: `EnumWindows` walks top-to-bottom in Z-order; inserting in order caused bottom-most old windows to evict active foreground windows from the 12-slot LRU pool. **Fix**: Register in reverse Z-order.
3. **Overlay Z-Order Slippage**: Previously-animated or newly-focused windows could render on top of another window's VFX. **Fix**: Re-assert `SetWindowPos(ov.hwnd, HWND_TOPMOST, ..., SWP_NOACTIVATE | SWP_NOREDRAW)` while an overlay is active.
4. **Win11 UWP Uncloak Burst Counter**: Counting non-trackable XAML/CoreWindow `EVENT_OBJECT_UNCLOAKED` events tripped virtual-desktop-switch burst suppression and skipped Calculator `Open`. **Fix**: Only count trackable top-level app windows (threshold `>= 4` in `100 ms`).
5. **MSVC `.shared` PE Section Zero-Init Trap**: Zero-initialized globals inside `#pragma data_seg(".shared")` are moved by MSVC into unshared `.bss`, causing hooked processes to always read `enabled == 0`. **Fix**: Pack all shared hook fields into one struct `SharedHookState g_shared = { 0x56465834u, ... }` with a non-zero magic initializer; keep PE section name `<= 8` chars (`.shared`).
6. **`TrayApp::WndProc` `WM_NCCREATE` Bug**: Calling `DefWindowProcW(hwnd_, ...)` before `hwnd_` was assigned returned `0`, failing `CreateWindowExW` and silently breaking tray icon, `SHELLHOOK`, and `WinVfxHook_Install`. **Fix**: Set `self->hwnd_ = hwnd;` inside `WM_NCCREATE` and test `TrayApp::Init()` in `winvfx_tests`.
7. **`HCBT_CREATEWND` Pre-`WM_NCCREATE` Failure & UIPI**: `SetLayeredWindowAttributes` fails inside `HCBT_CREATEWND` before `WM_NCCREATE` completes, and AppContainer apps are blocked from posting to our host HWND without `ChangeWindowMessageFilterEx(hwnd_, wmHookShow_, MSGFLT_ALLOW, nullptr)`. **Fix**: Use `WH_CALLWNDPROC` + `WH_CBT` (`HCBT_MINMAX` *only*, never `HCBT_CREATEWND`) + in-process `DWMWA_CLOAK` + `ChangeWindowMessageFilterEx`.
8. **AppContainer / MSIX / LPAC DLL Load ACL**: Windows blocks `SetWindowsHookExW` from loading a DLL into AppContainer & LPAC apps (WhatsApp, Snipping Tool, Store Notepad) unless the DLL grants Read+Execute to both `ALL APPLICATION PACKAGES` (`*S-1-15-2-1`) and `ALL RESTRICTED APPLICATION PACKAGES` (`*S-1-15-2-2`). **Fix**: Two CMake post-build `icacls` grants (`*S-1-15-2-1:(RX)` and `*S-1-15-2-2:(RX)`). Note: sandboxed shells may filter DACL writes silently — verify with `icacls` after rebuilding `WinVfxHook64.dll`.
9. **Minimized Windows Stuck Invisible on Stop/Kill**: Persistently masking minimized windows at `LWA_ALPHA = 0` left apps invisible if `WinVfx` was killed (`Stop-Process`/`taskkill`), and `main.cpp` originally unhooked `WinVfxHook64.dll` *before* `CancelAllAndRestore()`. **Fix**: Never leave idle/minimized windows masked; cloak only transiently at Restore time; always restore/uncloak *before* unhooking; added `WinVfx.exe --restore-all`.
10. **Unguarded `HWND_BROADCAST` Uncloak & Embedded WebView2 Spawning 2nd WhatsApp Taskbar Window**:
    - `WinVfx_SetCloak(0)` broadcast without checking `WinVfx_CloakedByHook` uncloaked `WhatsApp.Root`'s own hidden background window.
    - Pre-masking & `SWP_FRAMECHANGED`-restoring `msedgewebview2.exe` (`Chrome_WidgetWin_0` / `Chrome_WidgetWin_1`) made Windows Shell create a 2nd WhatsApp taskbar entry.
    - **Fix**: Guard uncloak with `GetPropW(hwnd, kPropCloaked) != nullptr`; exclude `msedgewebview2.exe`, `Chrome_WidgetWin_0`, and shell hosts everywhere; never call `SWP_FRAMECHANGED`/`RedrawWindow` on invisible windows.
11. **`win32k` `WS_MINIMIZE` Timing Asymmetry**:
    - On **Restore**, `win32k` clears `WS_MINIMIZE` (`IsIconic == FALSE`) *before* `WM_WINDOWPOSCHANGING`.
    - On **taskbar-click Minimize** (`ShowWindowAsync(SW_MINIMIZE)`), `win32k` sets `WS_MINIMIZE` (`IsIconic == TRUE`) *before* `WM_WINDOWPOSCHANGING(-32000, -32000)` — which previously false-triggered the Restore branch during Minimize.
    - **Fix**: Companion `WH_CBT` (`HCBT_MINMAX`) + `WM_QUERYOPEN` + require `!IsIconic(hwnd)` on `WM_WINDOWPOSCHANGING` Restore (checking `WinVfx_WasMinimized` or current `GetWindowRect <= -10000`).
12. **Locked Hook DLL During Development Rebuilds**: Desktop processes hold `WinVfxHook64.dll` mapped until they pump a message after `UnhookWindowsHookEx`. **Fix**: Broadcast `WM_NULL` after unhook; during dev builds, rename the old DLL aside (`WinVfxHook64.dll.old.<ts>`) before linking.
13. **Stale `.shared` Hook Handle Trap After `Stop-Process` / Unclean Exit**: When `WinVfx.exe` was force-stopped while another process kept `WinVfxHook64.dll` mapped, `.shared` retained a stale non-null `g_shared.callWndHook` and dead `hostHwnd`. `if (g_shared.callWndHook) return TRUE;` caused subsequent launches to silently skip `SetWindowsHookExW`! **Fix**: Only short-circuit when `g_shared.hostPid == GetCurrentProcessId() && g_shared.hostHwnd == hostHwnd`; otherwise unhook stale handles and reinstall fresh hooks (covered by `winvfx_tests`).
14. **Live-Uncloak Flash on Cache-Miss 1st Restore & Cold Open**: Uncloaking an already-minimized window (e.g., Steam) inside `OnWindowRestore` to run WGC `CaptureFreshSnapshot` flashed Steam's all-black `#000000` CEF surface for 2 VSyncs and animated a black box. **Fix**: Keep cloaked and poll `PrintWindow(PW_RENDERFULLCONTENT)` non-blockingly (`ProcessPendingRestores()`, `260 ms` budget; `ProcessPendingOpens()`, `380 ms` budget); never uncloak-then-remask.
15. **Voxel Teleport Backface Overdraw & Mirrored UVs at `z = 0`**: `DrawVoxelTeleport` bound `rsNoCull_` with `D3D11_COMPARISON_LESS_EQUAL`, causing each cube's horizontally-mirrored back face (`+Z`) to overdraw its front face (`-Z`) whenever `voxelDepth == 0` (at rest on Open/Close), scrambling text and duplicating top/left borders. **Fix**: Bind `rsBackCull_` + `D3D11_COMPARISON_LESS`.
16. **UWP `ApplicationFrameWindow` Pre-`SW_HIDE` Cloaking & `X`-Button Bypass**: `WH_CALLWNDPROC` does not see *posted* `WM_CLOSE` messages, and clicking a UWP titlebar `X` goes through `ApplicationFrameTitleBarWindow` directly, cloaking the window *before* `SW_HIDE`. **Fix**: Companion `WH_GETMESSAGE` hook for posted `WM_CLOSE`/`SC_CLOSE` + `WH_MOUSE_LL` paired caption `X` click on `ApplicationFrameWindow` triggering synchronous `OnWindowClose(..., syncFlush = true)`.

---

## 6. Status & Next Planned Improvements

### A. Frame-0 Blink & Visual Handoff Audit (`v0.1.3` — Resolved & Verified)
Verified **0 blink frames** via `vfx_diag.exe` VSync filmstrip capture across all target scenarios:
- **Win11 Notepad**: Open, Minimize, Restore 1 & 2 across Monitor 0 and Monitor 1 (`0` blink frames).
- **Real Steam (`steamwebhelper.exe` / `SDL_app`)**: Cold 1st Restore while already minimized (`0` blink frames; full-color Store UI animated cleanly).
- **Borderless `SDL_app` (`SteamSim`)**: Open & Restore (`0` blink frames).
- **UWP Calculator (`ApplicationFrameWindow`)**: Open, Minimize, Restore, taskbar Close, and caption `X` Close (`0` blink frames; razor-sharp 1:1 un-mirrored Voxel Teleport).

*Remaining inherent Windows platform boundaries (non-bugs):*
- **Elevated (Admin) apps**: UIPI blocks standard-IL hooks and `SetWindowLongPtr` (would require signed `uiAccess="true"` or running elevated).
- **32-bit (WOW64) apps**: `WinVfxHook64.dll` hooks 64-bit processes; 32-bit apps fall back to `CREATE-PREMASK` / out-of-process events unless a companion `WinVfxHook32.dll` + helper process is added later.

### B. Planned Improvements (Ready for Next Phase!)
- **VFX Library Expansion**: Add Glass Shatter (Voronoi shards), Portal/Wormhole, Fire/Pixel Dissolve, Compiz Wobbly Windows (live drag), and particle trails for Voxel Teleport.
- **Keyboard Maximize/Unmaximize (`Win+Up` / `Win+Down`)**: Currently mouse clicks get `[PLAY-SEAMLESS]` via `WH_MOUSE_LL` pre-mask hold, while keyboard shortcuts fall back to out-of-process `LOCATIONCHANGE` (1-frame blink). Can be made zero-blink via `HCBT_MINMAX` (`SW_MAXIMIZE` / `SW_RESTORE` from zoomed) + `DwmFlush()`.
- **Persistent Config & Exclusions**: Save tray preferences and per-app exclusions to `%APPDATA%/WinVfx/config.json` (currently in-memory defaults).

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

# Run automated unit + hardware D3D11 shader compilation + hook tests (30 checks)
c:\Dev\Vibe\Windows\build\Release\winvfx_tests.exe

# Run automated VSync filmstrip blink regression suite (writes labeled PNG contact sheets + correlated timelines)
c:\Dev\Vibe\Windows\build\Release\vfx_diag.exe --out c:\Dev\Vibe\Windows\diag_out
c:\Dev\Vibe\Windows\build\Release\vfx_diag.exe --only calc --out c:\Dev\Vibe\Windows\diag_calc

# Run live app with diagnostic console
Start-Process c:\Dev\Vibe\Windows\build\Release\WinVfx.exe -ArgumentList "--console"

# Emergency one-shot recovery (unmasks stuck LWA_ALPHA=0 windows, uncloaks hook-cloaked windows, restores SPI_SETANIMATION)
c:\Dev\Vibe\Windows\build\Release\WinVfx.exe --restore-all
```
