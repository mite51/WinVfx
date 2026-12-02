#pragma once

#include <windows.h>
#include <dwmapi.h>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace winvfx {

struct RectF {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    float Width() const { return right - left; }
    float Height() const { return bottom - top; }
    float CenterX() const { return 0.5f * (left + right); }
    float CenterY() const { return 0.5f * (top + bottom); }
    bool IsValid() const { return Width() > 1.0f && Height() > 1.0f; }

    static RectF FromRECT(const RECT& r) {
        return {
            static_cast<float>(r.left),
            static_cast<float>(r.top),
            static_cast<float>(r.right),
            static_cast<float>(r.bottom)
        };
    }

    bool Intersects(const RectF& other) const {
        return !(right <= other.left || left >= other.right ||
                 bottom <= other.top || top >= other.bottom);
    }
};

enum class TransitionType {
    Open,
    Close,
    Minimize,
    Restore,
    Maximize,
    Unmaximize
};

enum class EffectKind {
    Genie,          // macOS-style curved plastic sheet warp
    GlassShatter,   // 3D Voronoi crystalline glass shard fracture
    PortalWormhole, // Gravitational event-horizon vortex swirl
    FireBurn,       // Procedural FBM ember & flame dissolve
    ElasticMorph    // Dual-texture 9-slice spring morph (Maximize/Unmaximize)
};

enum class EffectPreset {
    MacGenie,       // Classic macOS Genie for Open/Close/Min/Restore
    GlassShatter,   // 3D Voronoi Glass Shatter
    PortalWormhole, // Gravitational Portal / Wormhole
    FireBurn        // Procedural Fire / Ember Burn
};

struct GenieSettings {
    float pinchPhase = 0.55f;   // 0.30..0.85
    float sheen = 0.12f;        // 0.00..0.35
};

struct GlassShatterSettings {
    float shardCount = 135.0f;  // 40..260 target Voronoi shards
    float spread = 1.0f;        // 0.40..2.00 explosion/gravity multiplier
};

struct PortalSettings {
    float twist = 1.0f;         // 0.40..2.20 swirl rotation strength
    float ringGlow = 1.0f;      // 0.00..2.00 horizon plasma glow
};

enum class EmberMotion : int {
    RisingUpdraft = 0, // Classic upward rising embers with gentle heat sway
    SwirlingWind  = 1, // Turbulent diagonal wind gusts & vortex curls
    FallingAsh    = 2, // Gravity-pulled falling cinders with flutter
    PullToAnchor  = 3, // Embers stream toward the Genie taskbar/launch anchor
    GlowingCoals  = 4  // Stationary twinkling coals fading where burned
};

struct FireBurnSettings {
    bool  burnFromTop = true;   // true = burn top-down on Close/Minimize
    EmberMotion emberMotion = EmberMotion::RisingUpdraft;
    float burnArea = 1.0f;      // 0.25..2.20 Short <-> Tall burn frontier zone
    float flameWidth = 1.0f;    // 0.40..1.80 fire band width scale
    float emberDensity = 1.0f;  // 0.00..2.00 rising spark density
    float heatShimmer = 1.0f;   // 0.00..2.00 heat ripple intensity
};

struct ElasticMorphSettings {
    float durationScale = 0.70f; // 0.35..1.50 relative to base durationSec
    float overshoot = 0.012f;    // 0.000..0.045 spring bounce
};

struct AppConfig {
    bool enabled = true;
    bool pauseOnFullscreen = true;
    bool animateOpen = true;
    bool animateClose = true;
    bool animateMinimize = true;
    bool animateRestore = true;
    bool animateMaximize = true;

    // Multiple primary effects can be enabled simultaneously (randomly picked per transition)
    bool enableGenie = true;
    bool enableGlassShatter = false;
    bool enablePortalWormhole = false;
    bool enableFireBurn = false;

    bool genieForMinRestore = false;  // Optional hybrid mode: keep Genie for Minimize/Restore
    float durationSec = 0.40f;        // Balanced default (400ms), supports 0.10s .. 4.00s

    GenieSettings genie{};
    GlassShatterSettings shatter{};
    PortalSettings portal{};
    FireBurnSettings fire{};
    ElasticMorphSettings morph{};

    std::vector<EffectKind> EnabledPrimaryEffects() const {
        std::vector<EffectKind> list;
        list.reserve(4);
        if (enableGenie) list.push_back(EffectKind::Genie);
        if (enableGlassShatter) list.push_back(EffectKind::GlassShatter);
        if (enablePortalWormhole) list.push_back(EffectKind::PortalWormhole);
        if (enableFireBurn) list.push_back(EffectKind::FireBurn);
        return list;
    }

    bool HasEffectFor(TransitionType type) const {
        if (type == TransitionType::Maximize || type == TransitionType::Unmaximize) {
            return animateMaximize;
        }
        if (genieForMinRestore && (type == TransitionType::Minimize || type == TransitionType::Restore)) {
            return true;
        }
        return enableGenie || enableGlassShatter || enablePortalWormhole || enableFireBurn;
    }

    EffectKind EffectFor(TransitionType type, uint32_t* deterministicSeed = nullptr) const {
        if (type == TransitionType::Maximize || type == TransitionType::Unmaximize) {
            return EffectKind::ElasticMorph;
        }
        if (genieForMinRestore && (type == TransitionType::Minimize || type == TransitionType::Restore)) {
            return EffectKind::Genie;
        }
        auto enabledList = EnabledPrimaryEffects();
        if (enabledList.empty()) {
            return EffectKind::Genie;
        }
        if (enabledList.size() == 1) {
            return enabledList[0];
        }
        size_t idx = 0;
        if (deterministicSeed) {
            uint32_t x = *deterministicSeed;
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            *deterministicSeed = x;
            idx = static_cast<size_t>(x) % enabledList.size();
        } else {
            thread_local std::mt19937 rng{ std::random_device{}() };
            std::uniform_int_distribution<size_t> dist(0, enabledList.size() - 1);
            idx = dist(rng);
        }
        return enabledList[idx];
    }
};

inline bool GetDwmBounds(HWND hwnd, RECT& outRect) {
    if (!IsWindow(hwnd)) return false;
    HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outRect, sizeof(outRect));
    if (SUCCEEDED(hr) && outRect.right > outRect.left && outRect.bottom > outRect.top) {
        return true;
    }
    return GetWindowRect(hwnd, &outRect) != 0 && outRect.right > outRect.left && outRect.bottom > outRect.top;
}

inline double QpcNowMs() {
    static LARGE_INTEGER s_freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return s_freq.QuadPart > 0
        ? (static_cast<double>(now.QuadPart) * 1000.0 / static_cast<double>(s_freq.QuadPart))
        : 0.0;
}

inline const char* TransitionTypeName(TransitionType t) {
    switch (t) {
    case TransitionType::Open: return "Open";
    case TransitionType::Close: return "Close";
    case TransitionType::Minimize: return "Minimize";
    case TransitionType::Restore: return "Restore";
    case TransitionType::Maximize: return "Maximize";
    case TransitionType::Unmaximize: return "Unmaximize";
    }
    return "Unknown";
}

} // namespace winvfx
