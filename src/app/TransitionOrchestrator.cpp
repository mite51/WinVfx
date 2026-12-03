#include "app/TransitionOrchestrator.h"
#include "platform/WindowFilter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace winvfx {

using namespace std::chrono_literals;

TransitionOrchestrator::TransitionOrchestrator(AppConfig& config,
                                               WindowMasker& masker,
                                               FrameCache& frameCache,
                                               TaskbarLocator& taskbar,
                                               OverlayManager& overlays,
                                               EffectRenderer& renderer)
    : config_(config),
      masker_(masker),
      frameCache_(frameCache),
      taskbar_(taskbar),
      overlays_(overlays),
      renderer_(renderer) {}

float TransitionOrchestrator::ComputeProgress(float startP, float endP, float elapsed, float duration) {
    if (duration <= 1e-4f) return endP;
    float t = std::clamp(elapsed / duration, 0.0f, 1.0f);
    return startP + (endP - startP) * t;
}

bool TransitionOrchestrator::ShouldSkipVfx() const {
    if (!config_.enabled) return true;
    if (config_.pauseOnFullscreen && WindowFilter::IsFullscreenAppActive()) {
        std::printf("[SKIP] Fullscreen app detected -> VFX paused\n");
        return true;
    }
    return false;
}

bool TransitionOrchestrator::FindAndCancelExisting(HWND hwnd, float* outCurrentProgress) {
    for (auto it = active_.begin(); it != active_.end(); ++it) {
        if (it->hwnd == hwnd) {
            if (outCurrentProgress) *outCurrentProgress = it->currentProgress;
            if (it->masksRealWindow) {
                masker_.UnmaskWindow(hwnd);
            }
            active_.erase(it);
            return true;
        }
    }
    return false;
}

void TransitionOrchestrator::InitClothIfNeeded(ActiveTransition& tr) {
    if (tr.effect != EffectKind::ClothSim) return;
    int resolvedMode = static_cast<int>(config_.cloth.mode);
    if (config_.cloth.mode == ClothMode::Random) {
        resolvedMode = static_cast<int>(tr.transitionSeed % 4u);
    }
    tr.clothSim = std::make_unique<ClothSimulator>();
    tr.clothSim->Init(tr.startRect, tr.anchorRect, tr.direction, resolvedMode, tr.transitionSeed, config_.cloth);
}

void TransitionOrchestrator::OnWindowTracked(HWND hwnd) {
    if (!config_.enabled) return;
    masker_.SuppressNativeTransitions(hwnd);
    frameCache_.EnsureSession(hwnd, GetForegroundWindow() == hwnd);
}

void TransitionOrchestrator::OnWindowForeground(HWND hwnd) {
    if (!config_.enabled) return;
    masker_.SuppressNativeTransitions(hwnd);
    frameCache_.EnsureSession(hwnd, true);
}

void TransitionOrchestrator::OnHookWindowShown(HWND hwnd, bool isRestore) {
    if (!hwnd || !IsWindow(hwnd)) return;
    masker_.RegisterHookCloaked(hwnd);
    bool wantAnim = isRestore
        ? (config_.animateRestore && config_.HasEffectFor(TransitionType::Restore))
        : (config_.animateOpen && config_.HasEffectFor(TransitionType::Open));
    if (ShouldSkipVfx() || !wantAnim) {
        masker_.UnmaskWindow(hwnd);
        return;
    }
    if (isRestore) {
        // Tight 150ms orphan-cloak guard: if EVENT_SYSTEM_MINIMIZEEND does not start a Restore
        // animation within 150ms, immediately uncloak so no app (like WhatsApp) ever sits cloaked!
        bool alreadyPending = false;
        for (auto& e : pendingRestoreCloaks_) {
            if (e.hwnd == hwnd) { e.createdAt = std::chrono::steady_clock::now(); alreadyPending = true; break; }
        }
        if (!alreadyPending) {
            pendingRestoreCloaks_.push_back(PreMaskCreatedEntry{ hwnd, std::chrono::steady_clock::now() });
        }
    }
    std::wstring proc = WindowFilter::GetWindowProcessName(hwnd);
    std::wstring cls = WindowFilter::GetWindowClassName(hwnd);
    std::printf("[t=%.1fms] [HOOK-CLOAK] hwnd=0x%p (%ls / %ls) sync-cloaked before %s frame 0!\n",
                QpcNowMs(), hwnd, proc.c_str(), cls.c_str(), isRestore ? "Restore" : "Open");
}

void TransitionOrchestrator::OnWindowCreatedPreMask(HWND hwnd) {
    // If WinVfxHook64.dll already cloaked it via DWMWA_CLOAK, do not add WS_EX_LAYERED on top!
    if (masker_.IsHookCloaked(hwnd)) return;
    if (ShouldSkipVfx() || !config_.animateOpen || !config_.HasEffectFor(TransitionType::Open)) return;
    if (!hwnd || !IsWindow(hwnd)) return;

    // When WinVfxHook64.dll is active, let the in-process DWMWA_CLOAK hook handle 64-bit apps
    // without mutating WS_EX_LAYERED on creation (avoids WinUI 3 / Mica / Notepad frame races
    // and avoids SWP_FRAMECHANGED on unmask). Keep CREATE-PREMASK for 32-bit WOW64 apps!
    if (hookDllActive_) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != 0) {
            HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (hProc) {
                BOOL isWow64 = FALSE;
                bool known64Bit = (IsWow64Process(hProc, &isWow64) && !isWow64);
                CloseHandle(hProc);
                if (known64Bit) {
                    masker_.SuppressNativeTransitions(hwnd);
                    return;
                }
            }
        }
    }

    for (const auto& e : preMaskedCreated_) {
        if (e.hwnd == hwnd) return;
    }

    BOOL visAtCreate = IsWindowVisible(hwnd);
    DWORD cloakedAtCreate = 0;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloakedAtCreate, sizeof(cloakedAtCreate));
    RECT r{};
    GetWindowRect(hwnd, &r);
    std::wstring proc = WindowFilter::GetWindowProcessName(hwnd);
    std::wstring cls = WindowFilter::GetWindowClassName(hwnd);

    masker_.SuppressNativeTransitions(hwnd);
    bool ok = masker_.MaskWindow(hwnd, 0);
    if (ok) {
        preMaskedCreated_.push_back(PreMaskCreatedEntry{ hwnd, std::chrono::steady_clock::now() });
        std::printf("[t=%.1fms] [CREATE-PREMASK] hwnd=0x%p (%ls / %ls) vis=%d cloaked=%lu rect=%ldx%ld\n",
                    QpcNowMs(), hwnd, proc.c_str(), cls.c_str(), visAtCreate ? 1 : 0, cloakedAtCreate,
                    r.right - r.left, r.bottom - r.top);
    }
}

void TransitionOrchestrator::CheckPreMaskExpiry() {
    auto now = std::chrono::steady_clock::now();
    for (auto it = preMaskedCreated_.begin(); it != preMaskedCreated_.end(); ) {
        auto ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->createdAt).count();
        if (!IsWindow(it->hwnd) || ageMs > 450) {
            bool stillOwned = false;
            for (const auto& p : pendingOpens_) {
                if (p.hwnd == it->hwnd) { stillOwned = true; break; }
            }
            for (const auto& a : active_) {
                if (a.hwnd == it->hwnd) { stillOwned = true; break; }
            }
            if (!stillOwned && IsWindow(it->hwnd)) {
                masker_.UnmaskWindow(it->hwnd);
            }
            it = preMaskedCreated_.erase(it);
        } else {
            ++it;
        }
    }

    // 350ms orphan-cloak guard for Restore hooks that never triggered EVENT_SYSTEM_MINIMIZEEND
    // (gives cold/cross-monitor DPI restores plenty of time while guaranteeing zero stuck cloaks!)
    for (auto it = pendingRestoreCloaks_.begin(); it != pendingRestoreCloaks_.end(); ) {
        auto ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->createdAt).count();
        bool owned = false;
        for (const auto& a : active_) {
            if (a.hwnd == it->hwnd) { owned = true; break; }
        }
        if (!owned) {
            for (const auto& pr : pendingRestores_) {
                if (pr.hwnd == it->hwnd) { owned = true; break; }
            }
        }
        if (owned) {
            it = pendingRestoreCloaks_.erase(it);
        } else if (!IsWindow(it->hwnd) || ageMs > 350) {
            if (IsWindow(it->hwnd)) {
                masker_.UnmaskWindow(it->hwnd);
            }
            it = pendingRestoreCloaks_.erase(it);
        } else {
            ++it;
        }
    }
}

void TransitionOrchestrator::OnWindowOpen(HWND hwnd, const RECT& rect,
                                          const std::wstring& title, const std::wstring& procName) {
    (void)rect;

    // Cross-process exact check: if WinVfxHook64.dll already cloaked this window before
    // our posted wmHookShow(hwnd, 1) was dequeued (e.g. HSHELL_WINDOWCREATED arrived first),
    // register it immediately so we stay on the zero-blink cloaked path!
    if (!masker_.IsHookCloaked(hwnd) && GetPropW(hwnd, L"WinVfx_CloakedByHook") != nullptr) {
        masker_.RegisterHookCloaked(hwnd);
    }

    bool isHookCloaked = masker_.IsHookCloaked(hwnd);
    bool wasPreMasked = masker_.IsMasked(hwnd);
    int64_t msSinceCreate = -1;
    auto nowOpen = std::chrono::steady_clock::now();
    for (const auto& e : preMaskedCreated_) {
        if (e.hwnd == hwnd) {
            msSinceCreate = std::chrono::duration_cast<std::chrono::milliseconds>(nowOpen - e.createdAt).count();
            break;
        }
    }
    preMaskedCreated_.erase(
        std::remove_if(preMaskedCreated_.begin(), preMaskedCreated_.end(),
                       [hwnd](const PreMaskCreatedEntry& e) { return e.hwnd == hwnd; }),
        preMaskedCreated_.end());

    if (ShouldSkipVfx() || !config_.animateOpen || !config_.HasEffectFor(TransitionType::Open)) {
        if (wasPreMasked) masker_.UnmaskWindow(hwnd);
        return;
    }

    masker_.SuppressNativeTransitions(hwnd);
    taskbar_.TriggerRefresh();

    // Deduplicate pending open entries
    for (auto& p : pendingOpens_) {
        if (p.hwnd == hwnd) {
            if (isHookCloaked) {
                p.hookCloaked = true;
                p.preMasked = true;
            }
            return;
        }
    }

    // If not already cloaked/pre-masked, start WGC in urgent 0ms burst mode
    if (!wasPreMasked) {
        frameCache_.EnsureSession(hwnd, true, true);
    }

    auto now = std::chrono::steady_clock::now();
    PendingOpen po{};
    po.hwnd = hwnd;
    po.title = title;
    po.procName = procName;
    po.createdAt = now;
    po.lastRetryAt = now - 20ms; // Allow immediate first capture attempt
    po.preMasked = wasPreMasked;
    po.hookCloaked = isHookCloaked;
    pendingOpens_.push_back(std::move(po));
    std::printf("[t=%.1fms] [PENDING-OPEN] hwnd=0x%p (%ls) hookCloaked=%d preMasked=%d dtCreate=%lldms\n",
                QpcNowMs(), hwnd, procName.c_str(), isHookCloaked ? 1 : 0, wasPreMasked ? 1 : 0, msSinceCreate);

    // Immediately check if a frame is already available
    ProcessPendingOpens();
}

void TransitionOrchestrator::ProcessPendingOpens() {
    CheckPreMaskExpiry();
    if (pendingOpens_.empty()) return;
    auto now = std::chrono::steady_clock::now();

    for (auto it = pendingOpens_.begin(); it != pendingOpens_.end(); ) {
        HWND hwnd = it->hwnd;
        auto ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->createdAt).count();

        if (!IsWindow(hwnd) || IsIconic(hwnd) || ageMs > 600) {
            frameCache_.SetUrgentFast(hwnd, false);
            if (it->preMasked && IsWindow(hwnd)) {
                masker_.UnmaskWindow(hwnd);
            }
            if (ageMs > 600) {
                std::printf("[SKIP] Open hwnd=0x%p (%ls): timed out waiting for painted DWM frame\n",
                            hwnd, it->procName.c_str());
            }
            it = pendingOpens_.erase(it);
            continue;
        }

        // Check visibility & cloak state: allow our own DWM_CLOAKED_APP (1) while still waiting
        // for Windows shell cloak (DWM_CLOAKED_SHELL = 2) on UWP apps like Calculator!
        DWORD cloaked = 0;
        DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        DWORD effectiveCloak = it->hookCloaked ? (cloaked & ~DWM_CLOAKED_APP) : cloaked;
        RECT actualRect{};
        bool hasBounds = IsWindowVisible(hwnd) && effectiveCloak == 0 && GetDwmBounds(hwnd, actualRect) &&
                         (actualRect.right - actualRect.left) >= 120 &&
                         (actualRect.bottom - actualRect.top) >= 80;
        if (hasBounds && it->uncloakedAtMs < 0) {
            it->uncloakedAtMs = ageMs;
        }

        CachedSnapshot snap{};
        float opaqueRatio = 0.0f;

        if (it->preMasked) {
            // ZERO-BLINK PATH: Window is completely invisible (LWA_ALPHA=0) since creation or hide-to-tray!
            if (!hasBounds) {
                ++it;
                continue;
            }
            // If we already have a crisp cached GPU snapshot (e.g. Steam re-opening from tray), use it in 0ms!
            CachedSnapshot cached = frameCache_.GetSnapshot(hwnd);
            if (cached.IsValid()) {
                snap = std::move(cached);
                opaqueRatio = 1.0f;
                it->firstFrameAtMs = 0;
            } else if ((now - it->lastRetryAt) >= 12ms) {
                it->lastRetryAt = now;
                auto tCap0 = std::chrono::steady_clock::now();
                snap = frameCache_.CaptureMaskedSnapshot(hwnd, &opaqueRatio);
                auto capDurMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tCap0).count();
                if (snap.IsValid()) {
                    it->firstFrameAtMs = capDurMs;
                }
            }
            if (!snap.IsValid()) {
                // Allow up to 380ms for cold WinUI 3 / Electron / CEF windows to paint their first
                // non-black frame while cloaked. If an exotic GPU surface still won't render into
                // PrintWindow at 380ms, uncloak cleanly ONCE (NEVER uncloak-then-remask!) and start
                // WGC so all future transitions for this window are instant and zero-blink.
                if (ageMs >= 380) {
                    std::printf("[t=%.1fms] [SKIP] Open hwnd=0x%p (%ls): PrintWindow empty at %lldms -> clean uncloak (no flash)\n",
                                QpcNowMs(), hwnd, it->procName.c_str(), ageMs);
                    masker_.UnmaskWindow(hwnd);
                    frameCache_.EnsureSession(hwnd, true);
                    it = pendingOpens_.erase(it);
                    continue;
                }
                ++it;
                continue;
            }
            if (it->firstFrameAtMs < 0) it->firstFrameAtMs = ageMs;
        } else {
            // Standard WGC path (fallback for windows created before EVENT_OBJECT_CREATE or exotic DX windows)
            snap = frameCache_.GetSnapshot(hwnd);
            if (!snap.IsValid()) {
                if ((now - it->lastRetryAt) >= 2ms) {
                    it->lastRetryAt = now;
                    frameCache_.EnsureSession(hwnd, true, true);
                }
                ++it;
                continue;
            }
            if (it->firstFrameAtMs < 0) {
                it->firstFrameAtMs = ageMs;
            }
            if (!hasBounds) {
                ++it;
                continue;
            }
            opaqueRatio = frameCache_.EstimateOpaqueRatio(snap);
            if (opaqueRatio < 0.05f && ageMs < 280) {
                ++it;
                continue;
            }
            frameCache_.SetUrgentFast(hwnd, false);
        }

        // Refresh title/proc if they weren't populated yet at creation time
        std::wstring title = it->title.empty() ? WindowFilter::GetWindowTitle(hwnd) : it->title;
        std::wstring procName = it->procName.empty() ? WindowFilter::GetWindowProcessName(hwnd) : it->procName;

        ActiveTransition tr{};
        tr.hwnd = hwnd;
        tr.type = TransitionType::Open;
        tr.effect = config_.EffectFor(TransitionType::Open);
        tr.startRect = RectF::FromRECT(actualRect);
        tr.endRect = tr.startRect;
        tr.anchorRect = taskbar_.FindAnchorForWindow(actualRect, title, procName, TransitionType::Open);
        tr.primaryTex = std::move(snap);
        tr.startProgress = 1.0f;   // Start collapsed at launch icon
        tr.endProgress = 0.0f;     // Assemble to full window
        tr.currentProgress = 1.0f;
        tr.durationSec = config_.durationSec;
        tr.direction = -1.0f;
        tr.transitionSeed = nextSeed_ = (nextSeed_ ^ static_cast<uint32_t>(GetTickCount64())) * 1664525u + 1013904223u;
        tr.masksRealWindow = true;
        InitClothIfNeeded(tr);

        if (!it->hookCloaked) {
            if (!masker_.MaskWindow(hwnd, 0)) {
                std::printf("[SKIP] Open hwnd=0x%p (%ls): mask failed (elevated/layered)\n", hwnd, procName.c_str());
                it = pendingOpens_.erase(it);
                continue;
            }
        }

        const char* tag = it->hookCloaked ? "-CLOAKED" : (it->preMasked ? "-ZERO-BLINK" : "");
        std::printf("[t=%.1fms] [PLAY%s] Open hwnd=0x%p (%ls) total=%lldms (uncloak=%lldms cap=%lldms) tex=%ux%u opaque=%.0f%% rect=(%ld,%ld,%ld,%ld)\n",
                    QpcNowMs(), tag,
                    hwnd, procName.c_str(), ageMs, it->uncloakedAtMs, it->firstFrameAtMs,
                    tr.primaryTex.width, tr.primaryTex.height, opaqueRatio * 100.0f,
                    actualRect.left, actualRect.top, actualRect.right, actualRect.bottom);
        active_.push_back(std::move(tr));
        hasPrevFrameTime_ = false;
        it = pendingOpens_.erase(it);

        RenderFrame(false); // Immediate non-blocking frame 0 commit
    }
}

void TransitionOrchestrator::OnWindowClose(HWND hwnd, const RECT& lastRect,
                                           const std::wstring& title, const std::wstring& procName,
                                           bool syncFlush) {
    // Deduplicate when synchronous Pre-Close hook already started Voxel Teleport frame 0 before
    // EVENT_OBJECT_HIDE / EVENT_OBJECT_DESTROY arrived!
    for (const auto& tr : active_) {
        if (tr.hwnd == hwnd && tr.type == TransitionType::Close && tr.elapsedSec < 0.35f) {
            if (!syncFlush && !IsWindow(hwnd)) {
                frameCache_.EvictWindow(hwnd);
                masker_.ForgetWindow(hwnd);
            }
            return;
        }
    }

    CachedSnapshot snap = frameCache_.GetSnapshot(hwnd);
    bool hiddenAlive = syncFlush || (IsWindow(hwnd) && !IsWindowVisible(hwnd));
    if (hiddenAlive) {
        // Pre-close sync or hide-to-tray app (like Steam/Discord): keep GPU snapshot cached for
        // fast re-open; EVENT_OBJECT_DESTROY will evict if the HWND is actually destroyed!
        frameCache_.PauseSessionKeepSnapshot(hwnd);
    } else {
        frameCache_.EvictWindow(hwnd);
        masker_.ForgetWindow(hwnd);
    }

    float prevP = 0.0f;
    bool hadPrev = FindAndCancelExisting(hwnd, &prevP);
    if (ShouldSkipVfx() || !config_.animateClose || !config_.HasEffectFor(TransitionType::Close)) return;
    if (!snap.IsValid()) {
        std::printf("[SKIP] Close hwnd=0x%p (%ls): no cached snapshot\n", hwnd, procName.c_str());
        return;
    }

    ActiveTransition tr{};
    tr.hwnd = hwnd;
    tr.type = TransitionType::Close;
    tr.effect = config_.EffectFor(TransitionType::Close);
    tr.startRect = RectF::FromRECT(lastRect);
    tr.endRect = tr.startRect;
    tr.anchorRect = taskbar_.FindAnchorForWindow(lastRect, title, procName, TransitionType::Close);
    tr.primaryTex = std::move(snap);
    tr.startProgress = hadPrev ? prevP : 0.0f;
    tr.endProgress = 1.0f;
    tr.currentProgress = tr.startProgress;
    tr.durationSec = config_.durationSec * (1.0f - tr.startProgress * 0.5f);
    tr.direction = 1.0f;
    tr.transitionSeed = nextSeed_ = (nextSeed_ ^ static_cast<uint32_t>(GetTickCount64())) * 1664525u + 1013904223u;
    tr.masksRealWindow = false; // Real window is already closing
    InitClothIfNeeded(tr);

    std::printf("[t=%.1fms] [PLAY%s] Close hwnd=0x%p (%ls) tex=%ux%u\n",
                QpcNowMs(), syncFlush ? "-SYNC" : "", hwnd, procName.c_str(),
                tr.primaryTex.width, tr.primaryTex.height);
    active_.push_back(std::move(tr));
    hasPrevFrameTime_ = false;
    RenderFrame(false); // Commit exact 1:1 frame 0 immediately
    if (syncFlush) {
        // Flush D3D11 + DirectComposition + DWM VSync BEFORE returning to the closing window
        // so DWM never removes the real window 1 frame before Voxel Teleport frame 0 lands!
        overlays_.FlushGpuAndWaitCommit();
        DwmFlush();
    }
}

void TransitionOrchestrator::OnWindowMinimize(HWND hwnd, const RECT& lastRect,
                                              const std::wstring& title, const std::wstring& procName,
                                              bool syncFlush) {
    // Deduplicate when synchronous Pre-Minimize hook already started Genie frame 0 before
    // EVENT_SYSTEM_MINIMIZESTART arrived!
    for (const auto& tr : active_) {
        if (tr.hwnd == hwnd && tr.type == TransitionType::Minimize && tr.elapsedSec < 0.25f) {
            return;
        }
    }

    CachedSnapshot snap = frameCache_.GetSnapshot(hwnd);
    // Pause active WGC capture while minimized, keeping the crisp snapshot for Restore!
    frameCache_.PauseSessionKeepSnapshot(hwnd);

    float prevP = 0.0f;
    bool hadPrev = FindAndCancelExisting(hwnd, &prevP);
    if (ShouldSkipVfx() || !config_.animateMinimize || !config_.HasEffectFor(TransitionType::Minimize)) return;
    if (!snap.IsValid()) {
        std::printf("[SKIP] Minimize hwnd=0x%p (%ls): no cached snapshot\n", hwnd, procName.c_str());
        return;
    }

    // IMPORTANT SAFETY INVARIANT: Never leave minimized windows persistently masked with LWA_ALPHA=0!
    // WinVfxHook64.dll synchronously cloaks the window via DWMWA_CLOAK right at Restore time, so even
    // force-terminating WinVfx.exe while windows are minimized can never leave any window invisible!

    ActiveTransition tr{};
    tr.hwnd = hwnd;
    tr.type = TransitionType::Minimize;
    tr.effect = config_.EffectFor(TransitionType::Minimize);
    tr.startRect = RectF::FromRECT(lastRect);
    tr.endRect = tr.startRect;
    tr.anchorRect = taskbar_.FindAnchorForWindow(lastRect, title, procName, TransitionType::Minimize);
    tr.primaryTex = std::move(snap);
    tr.startProgress = hadPrev ? prevP : 0.0f;
    tr.endProgress = 1.0f;
    tr.currentProgress = tr.startProgress;
    tr.durationSec = config_.durationSec * std::max(0.25f, 1.0f - tr.startProgress);
    tr.direction = 1.0f;
    tr.transitionSeed = nextSeed_ = (nextSeed_ ^ static_cast<uint32_t>(GetTickCount64())) * 1664525u + 1013904223u;
    tr.masksRealWindow = false;
    InitClothIfNeeded(tr);

    std::printf("[t=%.1fms] [PLAY%s] Minimize hwnd=0x%p (%ls) tex=%ux%u\n",
                QpcNowMs(), syncFlush ? "-SYNC" : "", hwnd, procName.c_str(),
                tr.primaryTex.width, tr.primaryTex.height);
    active_.push_back(std::move(tr));
    hasPrevFrameTime_ = false;
    RenderFrame(false); // Commit frame 0 immediately
    if (syncFlush) {
        // Flush D3D11 commands + wait for DirectComposition commit + DWM VSync BEFORE returning to
        // the target window so DWM cannot hide the real window 1 frame before overlay frame 0 lands!
        overlays_.FlushGpuAndWaitCommit();
        DwmFlush();
    }
}

void TransitionOrchestrator::OnWindowRestore(HWND hwnd, const RECT& targetRect,
                                             const std::wstring& title, const std::wstring& procName) {
    pendingRestoreCloaks_.erase(
        std::remove_if(pendingRestoreCloaks_.begin(), pendingRestoreCloaks_.end(),
                       [hwnd](const PreMaskCreatedEntry& e) { return e.hwnd == hwnd; }),
        pendingRestoreCloaks_.end());
    pendingRestores_.erase(
        std::remove_if(pendingRestores_.begin(), pendingRestores_.end(),
                       [hwnd](const PendingRestore& e) { return e.hwnd == hwnd; }),
        pendingRestores_.end());

    // Check BOTH our registered cloak state AND live WinVfx_CloakedByHook prop FIRST (before any
    // snapshot check!) in case EVENT_SYSTEM_MINIMIZEEND arrived before wmHookShow(hwnd, 2)!
    if (!masker_.IsHookCloaked(hwnd) && GetPropW(hwnd, L"WinVfx_CloakedByHook") != nullptr) {
        masker_.RegisterHookCloaked(hwnd);
    }

    float prevP = 1.0f;
    bool hadPrev = FindAndCancelExisting(hwnd, &prevP);
    if (ShouldSkipVfx() || !config_.animateRestore || !config_.HasEffectFor(TransitionType::Restore)) {
        masker_.UnmaskWindow(hwnd);
        frameCache_.EnsureSession(hwnd, true);
        return;
    }

    bool hookCloaked = masker_.IsHookCloaked(hwnd);
    CachedSnapshot snap = frameCache_.GetSnapshot(hwnd);
    if (!snap.IsValid()) {
        if (hookCloaked) {
            // ZERO-BLINK CACHE-MISS RESTORE: Window was already minimized before WinVfx started
            // (so no pre-minimize WGC snapshot exists), but WinVfxHook64.dll ALREADY cloaked it!
            // NEVER call UnmaskWindow() here (which flashes empty Notepad frames or all-black Steam
            // rects!). Keep it cloaked and poll PrintWindow(PW_RENDERFULLCONTENT) non-blockingly!
            auto now = std::chrono::steady_clock::now();
            PendingRestore pr{};
            pr.hwnd = hwnd;
            pr.targetRect = targetRect;
            pr.title = title;
            pr.procName = procName;
            pr.createdAt = now;
            pr.lastRetryAt = now - 20ms;
            pr.startProgress = hadPrev ? prevP : 1.0f;
            pendingRestores_.push_back(std::move(pr));
            std::printf("[t=%.1fms] [PENDING-RESTORE] hwnd=0x%p (%ls): cloaked cache-miss -> PrintWindow capture\n",
                        QpcNowMs(), hwnd, procName.c_str());
            ProcessPendingRestores();
            return;
        }
        // Unhooked + no cached snapshot: let it appear cleanly once (never mask-and-flash) and warm WGC!
        std::printf("[t=%.1fms] [SKIP] Restore hwnd=0x%p (%ls): unhooked cache-miss -> warming WGC\n",
                    QpcNowMs(), hwnd, procName.c_str());
        frameCache_.EnsureSession(hwnd, true);
        return;
    }

    // If WinVfxHook64.dll already cloaked this window synchronously on Restore, keep it cloaked
    // without touching WS_EX_LAYERED; otherwise fall back to transient LWA_ALPHA=0 masking!
    if (!hookCloaked && !masker_.MaskWindow(hwnd, 0)) {
        std::printf("[SKIP] Restore hwnd=0x%p (%ls): mask failed\n", hwnd, procName.c_str());
        frameCache_.EnsureSession(hwnd, true);
        return;
    }

    ActiveTransition tr{};
    tr.hwnd = hwnd;
    tr.type = TransitionType::Restore;
    tr.effect = config_.EffectFor(TransitionType::Restore);
    tr.startRect = RectF::FromRECT(targetRect);
    tr.endRect = tr.startRect;
    tr.anchorRect = taskbar_.FindAnchorForWindow(targetRect, title, procName, TransitionType::Restore);
    tr.primaryTex = std::move(snap);
    tr.startProgress = hadPrev ? prevP : 1.0f;
    tr.endProgress = 0.0f;
    tr.currentProgress = tr.startProgress;
    tr.durationSec = config_.durationSec * std::max(0.25f, tr.startProgress);
    tr.direction = -1.0f;
    tr.transitionSeed = nextSeed_ = (nextSeed_ ^ static_cast<uint32_t>(GetTickCount64())) * 1664525u + 1013904223u;
    tr.masksRealWindow = true;
    InitClothIfNeeded(tr);

    std::printf("[t=%.1fms] [PLAY%s] Restore hwnd=0x%p (%ls) tex=%ux%u freshCap=0 rect=(%ld,%ld,%ld,%ld)\n",
                QpcNowMs(), hookCloaked ? "-CLOAKED" : "", hwnd, procName.c_str(),
                tr.primaryTex.width, tr.primaryTex.height,
                targetRect.left, targetRect.top, targetRect.right, targetRect.bottom);
    active_.push_back(std::move(tr));
    hasPrevFrameTime_ = false;
    RenderFrame(false);
}

void TransitionOrchestrator::ProcessPendingRestores() {
    if (pendingRestores_.empty()) return;
    auto now = std::chrono::steady_clock::now();

    for (auto it = pendingRestores_.begin(); it != pendingRestores_.end(); ) {
        HWND hwnd = it->hwnd;
        auto ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->createdAt).count();

        if (!IsWindow(hwnd) || IsIconic(hwnd)) {
            if (IsWindow(hwnd)) masker_.UnmaskWindow(hwnd);
            it = pendingRestores_.erase(it);
            continue;
        }

        CachedSnapshot snap{};
        float opaqueRatio = 0.0f;
        if ((now - it->lastRetryAt) >= 12ms) {
            it->lastRetryAt = now;
            snap = frameCache_.CaptureMaskedSnapshot(hwnd, &opaqueRatio);
        }

        if (!snap.IsValid()) {
            // If GPU-composited CEF/Steam stays black/empty in PrintWindow while cloaked, cleanly
            // uncloak ONCE at 260ms (zero double-flash, zero black-box Genie!) and warm WGC!
            if (ageMs >= 260) {
                std::printf("[t=%.1fms] [SKIP] Restore hwnd=0x%p (%ls): cloaked PrintWindow empty at %lldms -> clean uncloak\n",
                            QpcNowMs(), hwnd, it->procName.c_str(), ageMs);
                masker_.UnmaskWindow(hwnd);
                frameCache_.EnsureSession(hwnd, true);
                it = pendingRestores_.erase(it);
                continue;
            }
            ++it;
            continue;
        }

        RECT actualRect = it->targetRect;
        GetDwmBounds(hwnd, actualRect);

        ActiveTransition tr{};
        tr.hwnd = hwnd;
        tr.type = TransitionType::Restore;
        tr.effect = config_.EffectFor(TransitionType::Restore);
        tr.startRect = RectF::FromRECT(actualRect);
        tr.endRect = tr.startRect;
        tr.anchorRect = taskbar_.FindAnchorForWindow(actualRect, it->title, it->procName, TransitionType::Restore);
        tr.primaryTex = std::move(snap);
        tr.startProgress = it->startProgress;
        tr.endProgress = 0.0f;
        tr.currentProgress = tr.startProgress;
        tr.durationSec = config_.durationSec * std::max(0.25f, tr.startProgress);
        tr.direction = -1.0f;
        tr.transitionSeed = nextSeed_ = (nextSeed_ ^ static_cast<uint32_t>(GetTickCount64())) * 1664525u + 1013904223u;
        tr.masksRealWindow = true;
        InitClothIfNeeded(tr);

        std::printf("[t=%.1fms] [PLAY-CLOAKED] Restore hwnd=0x%p (%ls) tex=%ux%u freshCap=1 wait=%lldms opaque=%.0f%% rect=(%ld,%ld,%ld,%ld)\n",
                    QpcNowMs(), hwnd, it->procName.c_str(),
                    tr.primaryTex.width, tr.primaryTex.height, ageMs, opaqueRatio * 100.0f,
                    actualRect.left, actualRect.top, actualRect.right, actualRect.bottom);
        active_.push_back(std::move(tr));
        hasPrevFrameTime_ = false;
        it = pendingRestores_.erase(it);
        RenderFrame(false);
    }
}

void TransitionOrchestrator::OnPreMaximizeIntent(HWND hwnd) {
    if (ShouldSkipVfx() || !config_.animateMaximize) return;

    // Don't double-arm if already holding or animating this window
    for (const auto& tr : active_) {
        if (tr.hwnd == hwnd) return;
    }

    CachedSnapshot beforeSnap = frameCache_.GetSnapshot(hwnd);
    if (!beforeSnap.IsValid()) return;

    RECT r{};
    if (!GetDwmBounds(hwnd, r)) return;

    ActiveTransition hold{};
    hold.hwnd = hwnd;
    hold.type = IsZoomed(hwnd) ? TransitionType::Unmaximize : TransitionType::Maximize;
    hold.effect = EffectKind::ElasticMorph;
    hold.startRect = RectF::FromRECT(r);
    hold.endRect = hold.startRect;
    hold.anchorRect = hold.startRect;
    hold.primaryTex = std::move(beforeSnap);
    hold.startProgress = 0.0f;
    hold.endProgress = 1.0f;
    hold.currentProgress = 0.0f;
    hold.durationSec = config_.durationSec * config_.morph.durationScale;
    hold.direction = IsZoomed(hwnd) ? -1.0f : 1.0f;
    hold.masksRealWindow = true;
    hold.isPreMaximizeHold = true;
    hold.holdExpiresAt = std::chrono::steady_clock::now() + 130ms;

    // OVERLAY-FIRST: Commit exact 1:1 frozen overlay BEFORE masking and BEFORE the click reaches the app!
    active_.push_back(std::move(hold));
    hasPrevFrameTime_ = false;
    RenderFrame(false);

    if (!masker_.MaskWindow(hwnd, 0)) {
        FindAndCancelExisting(hwnd, nullptr);
        overlays_.ClearAllDirty();
    } else {
        std::printf("[PRE-MASK] Armed maximize hold for hwnd=0x%p\n", hwnd);
    }
}

void TransitionOrchestrator::OnWindowMaximizeToggle(HWND hwnd, const RECT& beforeRect, const RECT& afterRect,
                                                    bool isMaximizing, const std::wstring& title, const std::wstring& procName) {
    (void)title;

    if (ShouldSkipVfx() || !config_.animateMaximize) {
        FindAndCancelExisting(hwnd, nullptr);
        return;
    }

    // Check if our pre-click hook already froze & masked this window BEFORE Windows resized it!
    for (auto& tr : active_) {
        if (tr.hwnd == hwnd && tr.isPreMaximizeHold) {
            tr.isPreMaximizeHold = false;
            tr.type = isMaximizing ? TransitionType::Maximize : TransitionType::Unmaximize;
            tr.endRect = RectF::FromRECT(afterRect);
            tr.anchorRect = tr.endRect;
            tr.elapsedSec = 0.0f;
            tr.currentProgress = 0.0f;
            tr.direction = isMaximizing ? 1.0f : -1.0f;
            hasPrevFrameTime_ = false;
            std::printf("[PLAY-SEAMLESS] %s hwnd=0x%p (%ls) tex=%ux%u\n",
                        isMaximizing ? "Maximize" : "Unmaximize",
                        hwnd, procName.c_str(), tr.primaryTex.width, tr.primaryTex.height);
            RenderFrame(false);
            return;
        }
    }

    FindAndCancelExisting(hwnd, nullptr);

    CachedSnapshot beforeSnap = frameCache_.GetSnapshot(hwnd);
    if (!beforeSnap.IsValid()) return;

    ActiveTransition tr{};
    tr.hwnd = hwnd;
    tr.type = isMaximizing ? TransitionType::Maximize : TransitionType::Unmaximize;
    tr.effect = EffectKind::ElasticMorph;
    tr.startRect = RectF::FromRECT(beforeRect);
    tr.endRect = RectF::FromRECT(afterRect);
    tr.anchorRect = tr.endRect;
    tr.primaryTex = std::move(beforeSnap);
    tr.startProgress = 0.0f;
    tr.endProgress = 1.0f;
    tr.currentProgress = 0.0f;
    tr.durationSec = config_.durationSec * config_.morph.durationScale;
    tr.direction = isMaximizing ? 1.0f : -1.0f;
    tr.masksRealWindow = true;

    std::printf("[PLAY] %s hwnd=0x%p (%ls) tex=%ux%u\n",
                isMaximizing ? "Maximize" : "Unmaximize",
                hwnd, procName.c_str(), tr.primaryTex.width, tr.primaryTex.height);

    // Fallback (e.g. Win+Up keyboard shortcut): overlay-first masking
    active_.push_back(std::move(tr));
    hasPrevFrameTime_ = false;
    RenderFrame(false);

    if (!masker_.MaskWindow(hwnd, 0)) {
        FindAndCancelExisting(hwnd, nullptr);
        overlays_.ClearAllDirty();
    }
}

bool TransitionOrchestrator::NeedsTick() const {
    if (!active_.empty() || !pendingOpens_.empty() || !pendingRestores_.empty() || !pendingRestoreCloaks_.empty()) return true;
    for (const auto& ov : overlays_.Overlays()) {
        if (ov->dirty) return true;
    }
    return false;
}

void TransitionOrchestrator::StepAndRender() {
    ProcessPendingOpens();
    ProcessPendingRestores();

    if (active_.empty()) {
        // If only pendingOpens_/pendingRestores_ are waiting, sleep briefly without burning CPU
        bool anyDirty = false;
        for (const auto& ov : overlays_.Overlays()) {
            if (ov->dirty) { anyDirty = true; break; }
        }
        if (anyDirty) {
            RenderFrame(true);
        } else if (!pendingOpens_.empty() || !pendingRestores_.empty()) {
            // Fast 1ms poll while waiting for a window's first painted frame while cloaked
            Sleep(1);
        } else if (!pendingRestoreCloaks_.empty()) {
            Sleep(4);
        }
        hasPrevFrameTime_ = false;
        return;
    }

    auto now = std::chrono::steady_clock::now();
    float dt = 0.0f;
    if (hasPrevFrameTime_) {
        dt = std::chrono::duration<float>(now - lastFrameTime_).count();
        dt = std::clamp(dt, 0.001f, 0.05f);
    }
    lastFrameTime_ = now;
    hasPrevFrameTime_ = true;

    // Advance all active transitions with VSync overlap handoff on unmask
    for (auto& tr : active_) {
        if (tr.unmaskedForHandoff) {
            if (tr.handoffHoldFrames > 0) {
                tr.handoffHoldFrames--;
            } else {
                tr.completed = true;
            }
            continue;
        }

        if (tr.isPreMaximizeHold) {
            if (tr.masksRealWindow && masker_.EnforceMaskZero(tr.hwnd)) {
                std::printf("[RE-CLAMP] Re-masked hwnd=0x%p during hold\n", tr.hwnd);
            }
            // Waiting up to 130ms for LOCATIONCHANGE after a caption maximize click;
            // if the app didn't maximize, release the hold cleanly with 1-frame overlap!
            if (now >= tr.holdExpiresAt || !IsWindow(tr.hwnd)) {
                tr.isPreMaximizeHold = false;
                masker_.UnmaskWindow(tr.hwnd);
                tr.unmaskedForHandoff = true;
                tr.handoffHoldFrames = 1;
            }
            continue;
        }

        // Guard against stubborn WinUI/WPF apps resetting their own alpha/exstyle mid-animation
        // (skip for hook-cloaked windows which are hidden via DWMWA_CLOAK without WS_EX_LAYERED!)
        if (tr.masksRealWindow && !masker_.IsHookCloaked(tr.hwnd) && masker_.EnforceMaskZero(tr.hwnd)) {
            std::printf("[RE-CLAMP] Re-masked hwnd=0x%p mid-animation (p=%.2f)\n", tr.hwnd, tr.currentProgress);
        }

        tr.elapsedSec += dt;
        tr.currentProgress = ComputeProgress(tr.startProgress, tr.endProgress, tr.elapsedSec, tr.durationSec);
        if (tr.clothSim && dt > 0.0f) {
            tr.clothSim->Step(dt, tr.currentProgress, tr.durationSec, config_.cloth);
        }
        if (tr.elapsedSec >= tr.durationSec) {
            tr.currentProgress = tr.endProgress;
            if (tr.masksRealWindow) {
                // Unmask the real window now AND hold the flat 1:1 overlay for 1-2 VSync frames
                // while DWM finishes compositing the real window underneath -> zero-blink handoff!
                masker_.UnmaskWindow(tr.hwnd);
                frameCache_.EnsureSession(tr.hwnd, GetForegroundWindow() == tr.hwnd);
                tr.unmaskedForHandoff = true;
                tr.handoffHoldFrames = (tr.effect == EffectKind::ElasticMorph) ? 1 : 2;
            } else {
                tr.completed = true;
            }
        }
    }

    // Remove completed transitions before drawing this frame so handoff happens on the exact same VSync!
    active_.erase(
        std::remove_if(active_.begin(), active_.end(), [](const ActiveTransition& t) { return t.completed; }),
        active_.end());

    RenderFrame(true);

    if (active_.empty()) {
        hasPrevFrameTime_ = false;
    }
}

void TransitionOrchestrator::RenderFrame(bool useVsync) {
    const float clearColor[4] = { 0.f, 0.f, 0.f, 0.f };
    bool vsyncUsed = !useVsync;
    bool anyPresented = false;

    for (auto& ov : overlays_.Overlays()) {
        RectF monBounds = ov->BoundsF();

        bool hasItems = false;
        for (const auto& tr : active_) {
            if (tr.startRect.Intersects(monBounds) || tr.endRect.Intersects(monBounds) ||
                tr.anchorRect.Intersects(monBounds)) {
                hasItems = true;
                break;
            }
        }

        if (!hasItems && !ov->dirty) {
            continue; // Idle monitor: zero GPU work!
        }

        // CRITICAL Z-ORDER FIX: Re-assert HWND_TOPMOST while active so newly-activated
        // or previously-animated windows NEVER obscure running VFX!
        if (hasItems) {
            overlays_.EnsureTopmost(*ov);
        }

        ID3D11RenderTargetView* rtv = ov->rtv.get();
        winrt::com_ptr<ID3D11Device> dev;
        rtv->GetDevice(dev.put());
        winrt::com_ptr<ID3D11DeviceContext> devCtx;
        dev->GetImmediateContext(devCtx.put());

        devCtx->OMSetRenderTargets(1, &rtv, ov->dsv.get());
        devCtx->ClearRenderTargetView(rtv, clearColor);
        devCtx->ClearDepthStencilView(ov->dsv.get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(ov->width);
        vp.Height = static_cast<float>(ov->height);
        vp.MaxDepth = 1.0f;
        devCtx->RSSetViewports(1, &vp);

        if (hasItems) {
            for (const auto& tr : active_) {
                if (!tr.startRect.Intersects(monBounds) && !tr.endRect.Intersects(monBounds) &&
                    !tr.anchorRect.Intersects(monBounds)) {
                    continue;
                }
                RenderItem item{};
                item.effect = tr.effect;
                item.startRect = tr.startRect;
                item.endRect = tr.endRect;
                item.anchorRect = tr.anchorRect;
                item.primarySrv = tr.primaryTex.srv.get();
                item.secondarySrv = tr.secondaryTex.srv.get();
                item.progress = tr.currentProgress;
                item.elapsedSec = tr.elapsedSec;
                item.direction = tr.direction;
                item.primaryTexW = static_cast<float>(tr.primaryTex.width);
                item.primaryTexH = static_cast<float>(tr.primaryTex.height);
                UINT winDpi = IsWindow(tr.hwnd) ? GetDpiForWindow(tr.hwnd) : 96;
                item.dpiScale = winDpi > 0 ? std::clamp(static_cast<float>(winDpi) / 96.0f, 1.0f, 3.0f) : 1.0f;

                switch (tr.effect) {
                case EffectKind::Genie:
                    item.param0 = config_.genie.pinchPhase;
                    item.param1 = config_.genie.sheen;
                    break;
                case EffectKind::TileEffect: {
                    int behaviorIdx = static_cast<int>(config_.tile.behavior);
                    if (config_.tile.behavior == TileBehavior::Random) {
                        behaviorIdx = static_cast<int>(tr.transitionSeed % 6u);
                    }
                    item.param0 = static_cast<float>(static_cast<int>(config_.tile.shape));
                    item.param1 = static_cast<float>(behaviorIdx);
                    item.param2 = static_cast<float>(static_cast<int>(config_.tile.waveMode));
                    item.param3 = config_.tile.tileSizePx;
                    item.param4 = config_.tile.intensity;
                    item.param5 = config_.tile.glowingEdges ? 1.0f : 0.0f;
                    item.param6 = config_.tile.glowSizePx;
                    item.param7 = config_.tile.glowCoolTime;
                    item.glowColor = config_.tile.glowColor;
                    break;
                }
                case EffectKind::Blinds: {
                    int orientIdx = static_cast<int>(config_.blinds.orientation);
                    if (config_.blinds.orientation == BlindsOrientation::Random) {
                        orientIdx = static_cast<int>(tr.transitionSeed % 3u);
                    }
                    int travelIdx = static_cast<int>(config_.blinds.travelMode);
                    if (config_.blinds.travelMode == BlindsTravelMode::Random) {
                        travelIdx = static_cast<int>((tr.transitionSeed >> 8) % 3u);
                    }
                    item.param0 = static_cast<float>(orientIdx);
                    item.param1 = static_cast<float>(travelIdx);
                    item.param2 = config_.blinds.stripThicknessPx;
                    item.param3 = config_.blinds.slamShake ? 1.0f : 0.0f;
                    item.param4 = config_.blinds.glowingEdges ? 1.0f : 0.0f;
                    item.param5 = config_.blinds.travelDistancePx;
                    item.param6 = config_.blinds.stagger;
                    item.param7 = config_.blinds.glowSizePx;
                    item.param8 = config_.blinds.glowCoolTime;
                    item.glowColor = config_.blinds.glowColor;
                    break;
                }
                case EffectKind::ClothSim:
                    item.clothSim = tr.clothSim.get();
                    item.param0 = config_.cloth.sheen;
                    break;
                case EffectKind::PortalWormhole:
                    item.param0 = config_.portal.twist;
                    item.param1 = config_.portal.ringGlow;
                    item.param2 = config_.portal.startSpin;
                    item.param3 = config_.portal.endSpin;
                    break;
                case EffectKind::FireBurn:
                    item.param0 = config_.fire.burnFromTop ? 1.0f : 0.0f;
                    item.param1 = config_.fire.flameWidth;
                    item.param2 = config_.fire.emberDensity;
                    item.param3 = config_.fire.heatShimmer;
                    item.param4 = config_.fire.burnArea;
                    item.param5 = static_cast<float>(static_cast<int>(config_.fire.emberMotion));
                    break;
                case EffectKind::ElasticMorph:
                    item.param0 = config_.morph.overshoot;
                    break;
                }

                renderer_.DrawItem(*ov, item);
            }
            ov->dirty = true;
        } else {
            ov->dirty = false;
        }

        ov->swapChain->Present(vsyncUsed ? 0 : 1, 0);
        vsyncUsed = true;
        anyPresented = true;
    }

    if (anyPresented) {
        overlays_.CommitAll();
    }
}

void TransitionOrchestrator::CancelAllAndRestore() {
    preMaskedCreated_.clear();
    pendingRestoreCloaks_.clear();
    pendingOpens_.clear();
    pendingRestores_.clear();
    active_.clear();
    hasPrevFrameTime_ = false;
    overlays_.ClearAllDirty();
    masker_.RestoreAll();
}

} // namespace winvfx
