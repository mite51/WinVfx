#pragma once

#include "capture/FrameCache.h"
#include "common/Types.h"
#include "platform/TaskbarLocator.h"
#include "platform/WindowMasker.h"
#include "render/ClothSimulator.h"
#include "render/EffectRenderer.h"
#include "render/OverlayManager.h"

#include <windows.h>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace winvfx {

struct ActiveTransition {
    HWND hwnd = nullptr;
    TransitionType type = TransitionType::Minimize;
    EffectKind effect = EffectKind::Genie;

    RectF startRect{};
    RectF endRect{};
    RectF anchorRect{};

    CachedSnapshot primaryTex;
    CachedSnapshot secondaryTex;

    float startProgress = 0.0f; // Shader progress at t=0
    float endProgress = 1.0f;   // Shader progress at t=1
    float currentProgress = 0.0f;
    float elapsedSec = 0.0f;
    float durationSec = 0.36f;
    float direction = 1.0f;     // +1 Out, -1 In
    uint32_t transitionSeed = 0; // Per-transition seed so Random sub-options stay locked across all frames
    std::unique_ptr<ClothSimulator> clothSim;

    bool masksRealWindow = false;
    bool isPreMaximizeHold = false;
    std::chrono::steady_clock::time_point holdExpiresAt{};
    bool unmaskedForHandoff = false;
    int handoffHoldFrames = 0;
    bool completed = false;
};

class TransitionOrchestrator {
public:
    TransitionOrchestrator(AppConfig& config,
                           WindowMasker& masker,
                           FrameCache& frameCache,
                           TaskbarLocator& taskbar,
                           OverlayManager& overlays,
                           EffectRenderer& renderer);

    // Event handlers from WindowTracker
    void OnWindowTracked(HWND hwnd);
    void OnWindowForeground(HWND hwnd);
    void OnWindowOpen(HWND hwnd, const RECT& rect, const std::wstring& title, const std::wstring& procName);
    void OnWindowClose(HWND hwnd, const RECT& lastRect, const std::wstring& title, const std::wstring& procName,
                       bool syncFlush = false);
    void OnWindowMinimize(HWND hwnd, const RECT& lastRect, const std::wstring& title, const std::wstring& procName,
                          bool syncFlush = false);
    void OnWindowRestore(HWND hwnd, const RECT& targetRect, const std::wstring& title, const std::wstring& procName);
    void OnWindowMaximizeToggle(HWND hwnd, const RECT& beforeRect, const RECT& afterRect,
                                bool isMaximizing, const std::wstring& title, const std::wstring& procName);
    void OnPreMaximizeIntent(HWND hwnd);
    void OnWindowCreatedPreMask(HWND hwnd);
    void OnHookWindowShown(HWND hwnd, bool isRestore);
    void SetHookDllActive(bool active) { hookDllActive_ = active; }

    // Expire any pre-masked created windows that never ended up showing
    void CheckPreMaskExpiry();

    // True when animating OR when an overlay needs a final clear frame
    bool NeedsTick() const;

    // Advance timelines & render one VSync-locked frame across affected monitors
    void StepAndRender();

    // Cancel all active animations & restore all masked windows immediately
    void CancelAllAndRestore();

    // Pure math helper for unit testing progress interpolation
    static float ComputeProgress(float startP, float endP, float elapsed, float duration);

private:
    struct PendingOpen {
        HWND hwnd = nullptr;
        std::wstring title;
        std::wstring procName;
        std::chrono::steady_clock::time_point createdAt{};
        std::chrono::steady_clock::time_point lastRetryAt{};
        int64_t uncloakedAtMs = -1;
        int64_t firstFrameAtMs = -1;
        bool preMasked = false;
        bool hookCloaked = false;
    };

    struct PendingRestore {
        HWND hwnd = nullptr;
        RECT targetRect{};
        std::wstring title;
        std::wstring procName;
        std::chrono::steady_clock::time_point createdAt{};
        std::chrono::steady_clock::time_point lastRetryAt{};
        float startProgress = 1.0f;
    };

    struct PreMaskCreatedEntry {
        HWND hwnd = nullptr;
        std::chrono::steady_clock::time_point createdAt{};
    };

    bool ShouldSkipVfx() const;
    bool FindAndCancelExisting(HWND hwnd, float* outCurrentProgress);
    void InitClothIfNeeded(ActiveTransition& tr);
    void ProcessPendingOpens();
    void ProcessPendingRestores();
    void RenderFrame(bool useVsync);

    AppConfig& config_;
    WindowMasker& masker_;
    FrameCache& frameCache_;
    TaskbarLocator& taskbar_;
    OverlayManager& overlays_;
    EffectRenderer& renderer_;

    std::vector<PreMaskCreatedEntry> preMaskedCreated_;
    std::vector<PreMaskCreatedEntry> pendingRestoreCloaks_;
    std::vector<PendingOpen> pendingOpens_;
    std::vector<PendingRestore> pendingRestores_;
    std::vector<ActiveTransition> active_;
    std::chrono::steady_clock::time_point lastFrameTime_{};
    bool hasPrevFrameTime_ = false;
    bool hookDllActive_ = false;
    uint32_t nextSeed_ = 0xA341316Cu;
};

} // namespace winvfx
