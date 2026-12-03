#pragma once

#include "common/Types.h"

#include <cstdint>
#include <vector>

namespace winvfx {

struct ClothVertex {
    float px, py, pz; // Virtual-desktop or monitor-local 3D world position (z=0 is screen plane)
    float nx, ny, nz; // Smooth 3D surface normal
    float u, v;       // Window texture UV [0..1]^2
};

class ClothSimulator {
public:
    static constexpr uint32_t kCols = 28;
    static constexpr uint32_t kRows = 20;
    static constexpr uint32_t kVertCols = kCols + 1;
    static constexpr uint32_t kVertRows = kRows + 1;
    static constexpr uint32_t kVertCount = kVertCols * kVertRows;
    static constexpr uint32_t kIndexCount = kCols * kRows * 6;

    void Init(const RectF& windowRect, const RectF& anchorRect,
              float direction, int resolvedMode, uint32_t seed,
              const ClothSimSettings& settings);

    // Advance Verlet simulation using real frame dt normalized to durationSec
    // so slow-motion (up to 4.0s) plays in true silky slow-motion!
    void Step(float dtSec, float progress, float durationSec, const ClothSimSettings& settings);

    // Fill monitor-local GPU vertex buffer (subtracting monitor origin ox, oy)
    void ExportVertices(float ox, float oy, float progress,
                        std::vector<ClothVertex>& outVerts,
                        float& outAlpha, float& outShadeBlend) const;

    bool IsInitialized() const { return initialized_; }

private:
    struct Vec3 {
        float x = 0.0f, y = 0.0f, z = 0.0f;
    };

    struct Particle {
        Vec3 pos{};
        Vec3 prev{};
        Vec3 rest{};
        Vec3 normal{ 0.0f, 0.0f, -1.0f };
        float u = 0.0f;
        float v = 0.0f;
        bool pinned = false;
    };

    void Substep(float h, float progress, const ClothSimSettings& settings);
    void ComputeNormals();
    void RelaxPair(uint32_t i0, uint32_t i1, float restLen, float stiffness);

    bool initialized_ = false;
    RectF winRect_{};
    RectF ancRect_{};
    float direction_ = 1.0f; // +1 Out, -1 In
    int mode_ = 0;           // 0=PinchToAnchor, 1=CurtainDrop, 2=FlagRoll, 3=Tablecloth
    uint32_t seed_ = 0;
    float cornerRelease_[4]{ 0.0f, 0.12f, 0.22f, 0.30f }; // Random corner release offsets (TL, TR, BL, BR)
    float grabU_ = 0.50f;    // Single-point tablecloth grab U
    float grabV_ = 0.42f;    // Single-point tablecloth grab V
    float yankDirX_ = 1.0f;  // Single-point tablecloth pull horizontal direction
    float dx_ = 10.0f;
    float dy_ = 10.0f;
    float diag_ = 14.14f;
    float charLen_ = 600.0f;
    float simTime_ = 0.0f;
    float accumDt_ = 0.0f;

    std::vector<Particle> particles_;
};

} // namespace winvfx
