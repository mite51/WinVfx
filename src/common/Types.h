#pragma once

#include <windows.h>
#include <dwmapi.h>
#include <cstdint>
#include <string>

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
    VoxelTeleport,  // 3D textured voxel chunks flying out of / into icon
    ElasticMorph    // Dual-texture spring morph (ideal for Maximize/Unmaximize)
};

enum class EffectPreset {
    GenieAll,         // Genie for Open/Close/Min/Restore, ElasticMorph for Max/Unmax
    VoxelTeleportAll, // Voxel Teleport for Open/Close/Min/Restore, ElasticMorph for Max/Unmax
    Hybrid            // Genie for Minimize/Restore, Voxel Teleport for Open/Close, ElasticMorph for Max/Unmax
};

struct AppConfig {
    bool enabled = true;
    bool pauseOnFullscreen = true;
    bool animateOpen = true;
    bool animateClose = true;
    bool animateMinimize = true;
    bool animateRestore = true;
    bool animateMaximize = true;

    EffectPreset preset = EffectPreset::Hybrid;
    float durationSec = 0.36f;        // Snappy everyday default (360ms)
    int voxelCols = 32;
    int voxelRows = 20;
    float voxelSwirl = 1.0f;

    EffectKind EffectFor(TransitionType type) const {
        if (type == TransitionType::Maximize || type == TransitionType::Unmaximize) {
            return EffectKind::ElasticMorph;
        }
        switch (preset) {
        case EffectPreset::GenieAll:
            return EffectKind::Genie;
        case EffectPreset::VoxelTeleportAll:
            return EffectKind::VoxelTeleport;
        case EffectPreset::Hybrid:
        default:
            if (type == TransitionType::Open || type == TransitionType::Close) {
                return EffectKind::VoxelTeleport;
            }
            return EffectKind::Genie;
        }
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
