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
    TileEffect,     // Multi-shape tile transitions (Grid, Hex, Circle, Diamond, Tetris)
    Blinds,         // Sliced strip blinds with middle-cut, slam shake & cooling glow
    ClothSim,       // Real-time 3D Verlet cloth physics simulation
    PortalWormhole, // Gravitational event-horizon vortex swirl
    FireBurn,       // Procedural FBM ember & flame dissolve
    ElasticMorph    // Dual-texture 9-slice spring morph (Maximize/Unmaximize)
};

struct GenieSettings {
    float pinchPhase = 0.55f;   // 0.30..0.85
    float sheen = 0.12f;        // 0.00..0.35
};

enum class TileShape : int {
    SquareGrid = 0,
    Hexagons   = 1,
    Circles    = 2,
    Diamonds   = 3,
    Tetris     = 4
};

enum class TileBehavior : int {
    ThanosSnap    = 0,
    EGaddTeleport = 1,
    TetrisDrop    = 2,
    TurbulentWind = 3,
    Flip3D        = 4,
    ShrinkGrow    = 5,
    Random        = 6
};

enum class TileWaveMode : int {
    DirectionalWave = 0,
    AllAtOnce       = 1,
    CenterOut       = 2,
    RandomStagger   = 3
};

struct TileEffectSettings {
    TileShape shape = TileShape::SquareGrid;
    TileBehavior behavior = TileBehavior::ThanosSnap;
    TileWaveMode waveMode = TileWaveMode::DirectionalWave;
    float tileSizePx = 56.0f;       // 4..140 px
    float intensity = 1.0f;         // 0.40..2.00 motion strength
    bool glowingEdges = false;      // Optional glowing tile outlines
    uint32_t glowColor = 0x38D6FFu; // RGB 0xRRGGBB (default luminous cyan)
    float glowSizePx = 6.0f;        // 2..28 px
    float glowCoolTime = 0.22f;     // 0.00..0.55 fraction of transition spent cooling
};

enum class BlindsOrientation : int {
    Horizontal = 0,
    Vertical   = 1,
    Diagonal   = 2,
    Random     = 3
};

enum class BlindsTravelMode : int {
    Alternating = 0,
    MiddleCut   = 1,
    Cascade     = 2,
    Random      = 3
};

struct BlindsSettings {
    BlindsOrientation orientation = BlindsOrientation::Horizontal;
    BlindsTravelMode travelMode = BlindsTravelMode::Alternating;
    float stripThicknessPx = 48.0f; // 16..160 px
    float travelDistancePx = 520.0f;// 80..1400 px fade-out travel distance
    float stagger = 0.35f;          // 0.00..2.00 (0%..200%) per-strip timing stagger
    bool slamShake = true;          // Impact shake when blinds slam into place
    bool glowingEdges = true;       // Hot glowing cut seams that cool on settle
    uint32_t glowColor = 0xFF7414u; // RGB 0xRRGGBB (default molten orange)
    float glowSizePx = 10.0f;       // 2..36 px
    float glowCoolTime = 0.24f;     // 0.08..0.55 fraction of transition spent cooling
};

enum class ClothMode : int {
    PinchToAnchor   = 0, // 4-corner pull forces with random corner release offsets
    CurtainDrop     = 1, // Falls & pools on window-bottom floor; Open pulls top corners up
    WindBlow        = 2, // Left side anchored: rolls up / unrolls like a 3D scroll banner
    TableclothYank  = 3, // Single-point yank on Close; air-cushioned rug lay on Open
    Random          = 4
};

struct ClothSimSettings {
    ClothMode mode = ClothMode::PinchToAnchor;
    float airDrag = 1.0f;       // 0.00..2.50 aerodynamic normal drag / air resistance
    float windStrength = 1.0f;  // 0.00..2.50 aerodynamic wind gusts
    float gravity = 1.0f;       // 0.00..2.50 fabric weight / gravity
    float stiffness = 0.75f;    // 0.20..1.00 stretch resistance (silk <-> linen)
    float sheen = 1.0f;         // 0.00..2.00 3D fold shading & silk sheen
};

struct PortalSettings {
    float twist = 1.5f;         // 0.20..6.00 vortex strength
    float startSpin = 0.15f;    // 0.00..2.50 rotation speed when full-size
    float endSpin = 1.60f;      // 0.00..4.00 rotation speed when small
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
    bool enableTileEffect = false;
    bool enableBlinds = false;
    bool enableClothSim = false;
    bool enablePortalWormhole = false;
    bool enableFireBurn = false;

    bool genieForMinRestore = false;  // Optional hybrid mode: keep Genie for Minimize/Restore
    float durationSec = 0.40f;        // Balanced default (400ms), supports 0.10s .. 4.00s

    GenieSettings genie{};
    TileEffectSettings tile{};
    BlindsSettings blinds{};
    ClothSimSettings cloth{};
    PortalSettings portal{};
    FireBurnSettings fire{};
    ElasticMorphSettings morph{};

    std::vector<EffectKind> EnabledPrimaryEffects() const {
        std::vector<EffectKind> list;
        list.reserve(6);
        if (enableGenie) list.push_back(EffectKind::Genie);
        if (enableTileEffect) list.push_back(EffectKind::TileEffect);
        if (enableBlinds) list.push_back(EffectKind::Blinds);
        if (enableClothSim) list.push_back(EffectKind::ClothSim);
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
        return enableGenie || enableTileEffect || enableBlinds || enableClothSim ||
               enablePortalWormhole || enableFireBurn;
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
