#include "render/ClothSimulator.h"

#include <algorithm>
#include <cmath>

namespace winvfx {

namespace {

constexpr float kPi = 3.14159265f;

float Smooth01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

float Lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

float NextRand01(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<float>(s & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

} // namespace

void ClothSimulator::Init(const RectF& windowRect, const RectF& anchorRect,
                          float direction, int resolvedMode, uint32_t seed,
                          const ClothSimSettings& settings) {
    winRect_ = windowRect;
    ancRect_ = anchorRect;
    direction_ = (direction >= 0.0f) ? 1.0f : -1.0f;
    mode_ = std::clamp(resolvedMode, 0, 3);
    seed_ = seed ? seed : 0x5EED1234u;
    simTime_ = 0.0f;
    accumDt_ = 0.0f;

    // Derive per-transition random corner release offsets & tablecloth grab point
    uint32_t rng = seed_;
    float r0 = NextRand01(rng);
    float r1 = NextRand01(rng);
    float r2 = NextRand01(rng);
    float r3 = NextRand01(rng);
    // Ensure at least one corner releases immediately (min = 0) while others stagger organically up to ~0.34
    float minR = std::min(std::min(r0, r1), std::min(r2, r3));
    cornerRelease_[0] = std::clamp((r0 - minR) * 0.42f, 0.0f, 0.34f);
    cornerRelease_[1] = std::clamp((r1 - minR) * 0.42f, 0.0f, 0.34f);
    cornerRelease_[2] = std::clamp((r2 - minR) * 0.42f, 0.0f, 0.34f);
    cornerRelease_[3] = std::clamp((r3 - minR) * 0.42f, 0.0f, 0.34f);

    grabU_ = 0.32f + 0.36f * NextRand01(rng);
    grabV_ = 0.28f + 0.36f * NextRand01(rng);
    yankDirX_ = (NextRand01(rng) > 0.5f) ? 1.0f : -1.0f;

    float w = std::max(16.0f, winRect_.Width());
    float h = std::max(16.0f, winRect_.Height());
    dx_ = w / static_cast<float>(kCols);
    dy_ = h / static_cast<float>(kRows);
    diag_ = std::sqrt(dx_ * dx_ + dy_ * dy_);
    charLen_ = std::clamp(std::sqrt(w * h), 340.0f, 1250.0f);

    particles_.resize(kVertCount);
    for (uint32_t y = 0; y < kVertRows; ++y) {
        float v = static_cast<float>(y) / static_cast<float>(kRows);
        for (uint32_t x = 0; x < kVertCols; ++x) {
            float u = static_cast<float>(x) / static_cast<float>(kCols);
            Particle& pt = particles_[y * kVertCols + x];
            pt.u = u;
            pt.v = v;
            pt.rest = { winRect_.left + u * w, winRect_.top + v * h, 0.0f };
            pt.pos = pt.rest;
            pt.prev = pt.rest;
            pt.normal = { 0.0f, 0.0f, -1.0f };
            pt.pinned = false;
        }
    }

    // For Open / Restore (Direction < 0, Progress starts at 1.0 -> 0.0):
    // Initialize in a physically authentic starting pose matching each mode!
    if (direction_ < 0.0f) {
        float ancCx = ancRect_.CenterX();
        float ancCy = ancRect_.CenterY();

        for (auto& pt : particles_) {
            if (mode_ == 0) {
                // Pinch & Yank Open: gathered tightly near AnchorRect ready for all 4 corners to yank open!
                float foldZ = -std::sin(pt.u * kPi * 3.0f) * std::sin(pt.v * kPi * 2.0f) * 65.0f - 35.0f;
                pt.pos.x = Lerp(ancCx, pt.rest.x, 0.14f) + std::sin(pt.v * 7.0f) * 12.0f;
                pt.pos.y = Lerp(ancCy, pt.rest.y, 0.14f) - 18.0f * (1.0f - pt.v);
                pt.pos.z = foldZ;
            } else if (mode_ == 1) {
                // Curtain Open: start higher & mostly flat (preserving rest spacing so zero scrunch!),
                // with top corners drooping slightly so top-corner pull forces yank them into place
                // while the curtain body drops naturally under gravity!
                float cornerDroop = (1.0f - pt.v) * (0.45f + 0.55f * std::fabs(pt.u - 0.5f) * 2.0f);
                float softWaveZ = std::sin(pt.u * kPi * 2.0f) * 26.0f * (0.25f + 0.75f * pt.v);
                pt.pos.x = Lerp(winRect_.CenterX(), pt.rest.x, 0.94f - 0.08f * (1.0f - pt.v));
                pt.pos.y = pt.rest.y - h * 0.14f + h * 0.12f * cornerDroop;
                pt.pos.z = softWaveZ;
            } else if (mode_ == 2) {
                // Flag / Scroll Open: tightly rolled into a 3D cylinder along the pinned left edge!
                float rollR0 = std::clamp(w * 0.052f, 20.0f, 50.0f);
                float arcLen = pt.u * w;
                float r = rollR0 + pt.u * 14.0f;
                float theta = arcLen / std::max(14.0f, rollR0);
                pt.pos.x = winRect_.left + std::sin(theta) * r;
                pt.pos.y = pt.rest.y;
                pt.pos.z = -r + std::cos(theta) * r;
            } else {
                // Tablecloth / Rug Lay Open: gathered along the bottom edge ready to whip forward & lay down!
                float foldDist = (1.0f - pt.v);
                pt.pos.x = Lerp(winRect_.CenterX(), pt.rest.x, 0.88f);
                pt.pos.y = winRect_.bottom - std::min(h * 0.14f, 60.0f) * foldDist;
                pt.pos.z = -foldDist * 130.0f - std::sin(pt.u * kPi * 3.0f) * 30.0f * foldDist;
            }
            pt.prev = pt.pos;
        }
        // Gentle warm-start for Pinch & Tablecloth; keep Curtain Open & Flag Scroll crisp & un-scrunched
        if (mode_ == 0 || mode_ == 3) {
            for (int i = 0; i < 6; ++i) {
                Substep(1.0f / 120.0f, 0.97f, settings);
            }
        }
    }

    ComputeNormals();
    initialized_ = true;
}

void ClothSimulator::RelaxPair(uint32_t i0, uint32_t i1, float restLen, float stiffness) {
    Particle& a = particles_[i0];
    Particle& b = particles_[i1];
    if (a.pinned && b.pinned) return;

    float dx = b.pos.x - a.pos.x;
    float dy = b.pos.y - a.pos.y;
    float dz = b.pos.z - a.pos.z;
    float distSq = dx * dx + dy * dy + dz * dz;
    if (distSq < 1e-6f) return;

    float dist = std::sqrt(distSq);
    float diff = ((dist - restLen) / dist) * stiffness;

    if (a.pinned) {
        b.pos.x -= dx * diff;
        b.pos.y -= dy * diff;
        b.pos.z -= dz * diff;
    } else if (b.pinned) {
        a.pos.x += dx * diff;
        a.pos.y += dy * diff;
        a.pos.z += dz * diff;
    } else {
        float half = diff * 0.5f;
        a.pos.x += dx * half;
        a.pos.y += dy * half;
        a.pos.z += dz * half;
        b.pos.x -= dx * half;
        b.pos.y -= dy * half;
        b.pos.z -= dz * half;
    }
}

void ClothSimulator::ComputeNormals() {
    for (auto& pt : particles_) {
        pt.normal = { 0.0f, 0.0f, 0.0f };
    }

    for (uint32_t y = 0; y < kRows; ++y) {
        for (uint32_t x = 0; x < kCols; ++x) {
            uint32_t i0 = y * kVertCols + x;
            uint32_t i1 = i0 + 1;
            uint32_t i2 = i0 + kVertCols;
            uint32_t i3 = i2 + 1;

            auto addTri = [&](uint32_t ia, uint32_t ib, uint32_t ic) {
                const Vec3& p0 = particles_[ia].pos;
                const Vec3& p1 = particles_[ib].pos;
                const Vec3& p2 = particles_[ic].pos;
                float ex1 = p1.x - p0.x, ey1 = p1.y - p0.y, ez1 = p1.z - p0.z;
                float ex2 = p2.x - p0.x, ey2 = p2.y - p0.y, ez2 = p2.z - p0.z;
                float nx = ey2 * ez1 - ez2 * ey1;
                float ny = ez2 * ex1 - ex2 * ez1;
                float nz = ex2 * ey1 - ey2 * ex1;
                particles_[ia].normal.x += nx; particles_[ia].normal.y += ny; particles_[ia].normal.z += nz;
                particles_[ib].normal.x += nx; particles_[ib].normal.y += ny; particles_[ib].normal.z += nz;
                particles_[ic].normal.x += nx; particles_[ic].normal.y += ny; particles_[ic].normal.z += nz;
            };
            addTri(i0, i1, i2);
            addTri(i1, i3, i2);
        }
    }

    for (auto& pt : particles_) {
        float lenSq = pt.normal.x * pt.normal.x + pt.normal.y * pt.normal.y + pt.normal.z * pt.normal.z;
        if (lenSq > 1e-8f) {
            float inv = 1.0f / std::sqrt(lenSq);
            pt.normal.x *= inv;
            pt.normal.y *= inv;
            pt.normal.z *= inv;
        } else {
            pt.normal = { 0.0f, 0.0f, -1.0f };
        }
    }
}

void ClothSimulator::Substep(float h, float progress, const ClothSimSettings& settings) {
    simTime_ += h;
    float p = std::clamp(progress, 0.0f, 1.0f);
    float h2 = h * h;
    float invH = 1.0f / std::max(1e-5f, h);

    float w = std::max(16.0f, winRect_.Width());
    float gravScale = std::clamp(settings.gravity, 0.0f, 2.5f);
    float windScale = std::clamp(settings.windStrength, 0.0f, 2.5f);
    float dragScale = std::clamp(settings.airDrag, 0.0f, 2.5f);
    float stiff = std::clamp(settings.stiffness, 0.20f, 1.0f);

    float ancCx = ancRect_.CenterX();
    float ancCy = ancRect_.CenterY();

    // Aerodynamic air-resistance helper:
    // Applies normal-aligned parachute/sail pressure drag + subtle tangential viscous drag
    // against relative air velocity (v - wind), clamped cleanly for unconditional stability!
    auto applyAirResistance = [&](const Particle& pt, float vx, float vy, float vz,
                                  float windX, float windY, float windZ,
                                  float& fx, float& fy, float& fz) {
        if (dragScale <= 1e-4f) return;
        float rvx = vx - windX;
        float rvy = vy - windY;
        float rvz = vz - windZ;
        float vn = rvx * pt.normal.x + rvy * pt.normal.y + rvz * pt.normal.z;

        // Normal aerodynamic pressure drag (strongest when fabric moves face-on through air -> billowing!)
        float kNorm = 9.5f * dragScale;
        float kTang = 1.6f * dragScale;
        float dfx = -kNorm * vn * pt.normal.x - kTang * rvx;
        float dfy = -kNorm * vn * pt.normal.y - kTang * rvy;
        float dfz = -kNorm * vn * pt.normal.z - kTang * rvz;

        // Clamp delta-v so drag never overshoots or reverses relative velocity in one substep
        float maxDecel = 0.55f * invH;
        float relSpeed = std::sqrt(rvx * rvx + rvy * rvy + rvz * rvz);
        float dMag = std::sqrt(dfx * dfx + dfy * dfy + dfz * dfz);
        float cap = relSpeed * maxDecel;
        if (dMag > cap && dMag > 1e-5f) {
            float s = cap / dMag;
            dfx *= s; dfy *= s; dfz *= s;
        }
        fx += dfx;
        fy += dfy;
        fz += dfz;
    };

    for (auto& pt : particles_) pt.pinned = false;

    // ==================== MODE 2: FLAG / SCROLL ROLL (Left side stays anchored!) ====================
    if (mode_ == 2) {
        // Left side stays pinned along x == winRect_.left!
        // Close/Min (p: 0 -> 1): rolls up right-to-left into a 3D cylindrical scroll on the left edge!
        // Open/Restore (p: 1 -> 0): unrolls left-to-right from the scroll and flutters flat!
        float rollFrontU = 1.0f - Smooth01(p / 0.90f);
        float rollX = winRect_.left + rollFrontU * w;
        float baseR = std::clamp(w * 0.052f, 20.0f, 50.0f);
        float damping = (direction_ < 0.0f) ? Lerp(0.96f, 0.88f, 1.0f - p) : 0.975f;

        for (uint32_t y = 0; y < kVertRows; ++y) {
            for (uint32_t x = 0; x < kVertCols; ++x) {
                Particle& pt = particles_[y * kVertCols + x];

                // Keep left edge anchored cleanly in place!
                if (x == 0) {
                    pt.pinned = true;
                    pt.pos = pt.rest;
                    pt.prev = pt.rest;
                    continue;
                }

                float vx = (pt.pos.x - pt.prev.x) * invH;
                float vy = (pt.pos.y - pt.prev.y) * invH;
                float vz = (pt.pos.z - pt.prev.z) * invH;

                float fx = 0.0f, fy = 0.0f, fz = 0.0f;

                if (pt.u >= rollFrontU) {
                    // Rolled portion: spiral-wrap smoothly around the moving 3D scroll cylinder!
                    float rolledFrac = pt.u - rollFrontU;
                    float arcLen = rolledFrac * w;
                    float r = baseR + rolledFrac * 15.0f;
                    float theta = arcLen / std::max(14.0f, baseR);

                    float tx = rollX + std::sin(theta) * r;
                    float ty = pt.rest.y;
                    float tz = -r + std::cos(theta) * r;

                    // Tight spring pulls cloth smoothly onto the rolling cylinder with natural inertia
                    float kRoll = 620.0f;
                    fx += (tx - pt.pos.x) * kRoll;
                    fy += (ty - pt.pos.y) * kRoll;
                    fz += (tz - pt.pos.z) * kRoll;
                    // Damp perpendicular velocity so the roll stays crisp and doesn't jitter
                    fx -= vx * 24.0f;
                    fy -= vy * 24.0f;
                    fz -= vz * 24.0f;
                } else {
                    // Unrolled flat/fluttering cloth section anchored on the left
                    float flutterEnv = (direction_ < 0.0f)
                        ? (1.0f - Smooth01((1.0f - p) / 0.88f))
                        : Smooth01(p / 0.18f);
                    float waveZ = std::sin(pt.u * 10.0f - simTime_ * 14.0f + pt.v * 3.0f)
                                  * charLen_ * 1.4f * windScale * flutterEnv;
                    float windX = charLen_ * 0.45f * windScale * flutterEnv;
                    float windZ = waveZ * 0.35f;

                    float kFlat = (direction_ < 0.0f) ? Lerp(45.0f, 210.0f, (1.0f - p) * (1.0f - p)) : 38.0f;
                    fx += (pt.rest.x - pt.pos.x) * kFlat;
                    fy += (pt.rest.y - pt.pos.y) * kFlat + charLen_ * 0.45f * gravScale * flutterEnv;
                    fz += (pt.rest.z - pt.pos.z) * kFlat + waveZ;
                    applyAirResistance(pt, vx, vy, vz, windX, 0.0f, windZ, fx, fy, fz);
                }

                float nvx = (pt.pos.x - pt.prev.x) * damping;
                float nvy = (pt.pos.y - pt.prev.y) * damping;
                float nvz = (pt.pos.z - pt.prev.z) * damping;
                pt.prev = pt.pos;
                pt.pos.x += nvx + fx * h2;
                pt.pos.y += nvy + fy * h2;
                pt.pos.z += nvz + fz * h2;
            }
        }
    } else if (direction_ > 0.0f) {
        // ==================== OUT (Close / Minimize: Progress 0 -> 1) ====================
        float baseGrav = charLen_ * 3.8f * gravScale;
        float damping = 0.988f;

        for (uint32_t y = 0; y < kVertRows; ++y) {
            for (uint32_t x = 0; x < kVertCols; ++x) {
                Particle& pt = particles_[y * kVertCols + x];
                float vx = (pt.pos.x - pt.prev.x) * invH;
                float vy = (pt.pos.y - pt.prev.y) * invH;
                float vz = (pt.pos.z - pt.prev.z) * invH;

                float fx = 0.0f;
                float fy = baseGrav;
                float fz = 0.0f;

                float gustWave = std::sin(pt.u * 8.5f - simTime_ * 12.0f + pt.v * 3.5f);
                float crossWave = std::cos(pt.v * 7.0f - simTime_ * 9.0f + pt.u * 4.0f);
                float windX = (0.4f + 0.6f * crossWave) * charLen_ * 0.65f * windScale;
                float windY = 0.0f;
                float windZ = gustWave * charLen_ * 0.95f * windScale;

                if (mode_ == 0) {
                    // PINCH & YANK OUT: forces on all 4 corners pull to taskbar,
                    // with per-corner random release offsets!
                    fy = baseGrav * 0.40f;

                    // Corner weights (TL=0, TR=1, BL=2, BR=3)
                    float dTL = std::sqrt(pt.u * pt.u + pt.v * pt.v);
                    float dTR = std::sqrt((1.0f - pt.u) * (1.0f - pt.u) + pt.v * pt.v);
                    float dBL = std::sqrt(pt.u * pt.u + (1.0f - pt.v) * (1.0f - pt.v));
                    float dBR = std::sqrt((1.0f - pt.u) * (1.0f - pt.u) + (1.0f - pt.v) * (1.0f - pt.v));
                    float cDist[4] = { dTL, dTR, dBL, dBR };

                    for (int c = 0; c < 4; ++c) {
                        if (cDist[c] < 0.28f) {
                            float cw = Smooth01(1.0f - cDist[c] / 0.28f);
                            if (p < cornerRelease_[c]) {
                                // Corner still held at open corner until its random release offset triggers!
                                float kHold = 460.0f * cw;
                                fx += (pt.rest.x - pt.pos.x) * kHold;
                                fy += (pt.rest.y - pt.pos.y) * kHold;
                                fz += (0.0f - pt.pos.z) * kHold;
                            } else {
                                // Corner released -> high-energy pull force straight toward taskbar AnchorRect!
                                float pullT = Smooth01((p - cornerRelease_[c]) / std::max(0.22f, 0.82f - cornerRelease_[c]));
                                float kPull = Lerp(220.0f, 520.0f, pullT) * cw;
                                float liftZ = -std::sin(pullT * kPi) * 180.0f;
                                fx += (ancCx - pt.pos.x) * kPull;
                                fy += (ancCy - pt.pos.y) * kPull;
                                fz += (liftZ - pt.pos.z) * (kPull * 0.72f);
                            }
                        }
                    }

                    // Strong late gather so center fabric finishes snapping cleanly into AnchorRect
                    if (p > 0.42f) {
                        float gather = Smooth01((p - 0.42f) / 0.58f) * 95.0f;
                        fx += (ancCx - pt.pos.x) * gather;
                        fy += (ancCy - pt.pos.y) * gather;
                        fz += (0.0f - pt.pos.z) * gather * 0.55f;
                    }
                    applyAirResistance(pt, vx, vy, vz, windX, windY, windZ, fx, fy, fz);
                } else if (mode_ == 1) {
                    // CURTAIN DROP OUT: top pins pop loose sequentially, silk drops onto the
                    // window-bottom floor plane, crumples into folds, and fades!
                    if (y == 0) {
                        float releaseAt = pt.u * 0.26f;
                        if (p < releaseAt) {
                            pt.pinned = true;
                            pt.pos = pt.rest;
                            pt.prev = pt.rest;
                            continue;
                        }
                    }
                    fy = baseGrav * 1.45f;
                    // Subtle initial Z flutter so curtain folds naturally when landing on the floor
                    fz += gustWave * charLen_ * 0.85f * std::max(0.35f, windScale) * (1.0f - Smooth01((p - 0.55f) / 0.45f));
                    applyAirResistance(pt, vx, vy, vz, windX * 0.6f, 0.0f, windZ * 0.9f, fx, fy, fz);
                } else {
                    // TABLECLOTH OUT (mode == 3): HARD high-energy snatch from ONE SINGLE POINT!
                    fy = baseGrav * 0.48f;
                    float du = pt.u - grabU_;
                    float dv = pt.v - grabV_;
                    float dGrab = std::sqrt(du * du + dv * dv);
                    if (dGrab < 0.14f) {
                        float gw = Smooth01(1.0f - dGrab / 0.14f);
                        float whipP = std::pow(Smooth01(p / 0.85f), 0.78f);
                        float targetX = (winRect_.left + grabU_ * w) + yankDirX_ * whipP * (charLen_ * 2.55f);
                        float targetY = (winRect_.top + grabV_ * winRect_.Height())
                                        - std::sin(whipP * kPi) * charLen_ * 0.55f - whipP * charLen_ * 0.45f;
                        float targetZ = -std::sin(whipP * kPi) * 340.0f;
                        float kPoint = 1250.0f * gw;
                        fx += (targetX - pt.pos.x) * kPoint;
                        fy += (targetY - pt.pos.y) * kPoint;
                        fz += (targetZ - pt.pos.z) * kPoint;
                    }
                    applyAirResistance(pt, vx, vy, vz, windX, windY, windZ, fx, fy, fz);
                }

                float nvx = (pt.pos.x - pt.prev.x) * damping;
                float nvy = (pt.pos.y - pt.prev.y) * damping;
                float nvz = (pt.pos.z - pt.prev.z) * damping;

                pt.prev = pt.pos;
                pt.pos.x += nvx + fx * h2;
                pt.pos.y += nvy + fy * h2;
                pt.pos.z += nvz + fz * h2;

                // CURTAIN DROP FLOOR COLLISION: treat window bottom as a solid floor!
                if (mode_ == 1 && pt.pos.y > winRect_.bottom) {
                    pt.pos.y = winRect_.bottom;
                    // Floor friction + organic silk buckling fold in Z as fabric piles onto floor
                    float horizVx = pt.pos.x - pt.prev.x;
                    pt.prev.x = pt.pos.x - horizVx * 0.62f;
                    pt.prev.y = winRect_.bottom;
                    float buckleZ = std::sin(pt.u * 14.0f + pt.v * 9.0f) * 1.6f;
                    pt.pos.z += buckleZ;
                }
            }
        }
    } else {
        // ==================== IN (Open / Restore: Progress 1.0 -> 0.0) ====================
        float arriveT = 1.0f - p; // 0 at start -> 1 at flat arrival
        float damping = Lerp(0.972f, 0.87f, arriveT);
        float baseGrav = charLen_ * 1.4f * gravScale;

        for (uint32_t y = 0; y < kVertRows; ++y) {
            for (uint32_t x = 0; x < kVertCols; ++x) {
                Particle& pt = particles_[y * kVertCols + x];
                float vx = (pt.pos.x - pt.prev.x) * invH;
                float vy = (pt.pos.y - pt.prev.y) * invH;
                float vz = (pt.pos.z - pt.prev.z) * invH;

                float fx = 0.0f;
                float fy = baseGrav * (1.0f - Smooth01(arriveT / 0.85f));
                float fz = 0.0f;

                float windFade = (1.0f - Smooth01(arriveT / 0.80f)) * windScale;
                float gustZ = std::sin(pt.u * 8.0f - simTime_ * 13.0f + pt.v * 4.0f) * charLen_ * 0.85f * windFade;

                if (mode_ == 0) {
                    // PINCH & YANK OPEN: high-force pull on ALL 4 CORNERS snapping cloth open into WindowRect!
                    float dTL = std::sqrt(pt.u * pt.u + pt.v * pt.v);
                    float dTR = std::sqrt((1.0f - pt.u) * (1.0f - pt.u) + pt.v * pt.v);
                    float dBL = std::sqrt(pt.u * pt.u + (1.0f - pt.v) * (1.0f - pt.v));
                    float dBR = std::sqrt((1.0f - pt.u) * (1.0f - pt.u) + (1.0f - pt.v) * (1.0f - pt.v));
                    float minCornerD = std::min(std::min(dTL, dTR), std::min(dBL, dBR));
                    float cornerW = Smooth01(1.0f - minCornerD / 0.30f);

                    float kCorner = Lerp(320.0f, 680.0f, arriveT) * cornerW;
                    float kSettle = Smooth01((arriveT - 0.50f) / 0.50f) * 190.0f;
                    float k = kCorner + kSettle;
                    fx += (pt.rest.x - pt.pos.x) * k;
                    fy += (pt.rest.y - pt.pos.y) * k;
                    fz += (pt.rest.z - pt.pos.z) * (k * 1.15f);
                    applyAirResistance(pt, vx, vy, vz, 0.0f, 0.0f, gustZ, fx, fy, fz);
                } else if (mode_ == 1) {
                    // CURTAIN OPEN: starts elevated & flat; gravity lets the body drop naturally while
                    // strong forces pull the TOP TWO CORNERS cleanly into place & let it settle!
                    float dTL = std::sqrt(pt.u * pt.u + pt.v * pt.v);
                    float dTR = std::sqrt((1.0f - pt.u) * (1.0f - pt.u) + pt.v * pt.v);
                    float topCornerW = Smooth01(1.0f - std::min(dTL, dTR) / 0.28f);
                    float topEdgeW = Smooth01(1.0f - pt.v / 0.12f) * Smooth01((arriveT - 0.25f) / 0.40f);

                    float kTop = Lerp(320.0f, 580.0f, arriveT) * std::max(topCornerW, topEdgeW * 0.72f);
                    float kSettle = Smooth01((arriveT - 0.65f) / 0.35f) * 145.0f;
                    float k = kTop + kSettle;
                    fy = charLen_ * 2.5f * gravScale * (1.0f - Smooth01(arriveT / 0.80f));
                    fx += (pt.rest.x - pt.pos.x) * k;
                    fy += (pt.rest.y - pt.pos.y) * k;
                    fz += (pt.rest.z - pt.pos.z) * (k * 1.1f);
                    applyAirResistance(pt, vx, vy, vz, 0.0f, 0.0f, gustZ, fx, fy, fz);
                } else {
                    // TABLECLOTH OPEN (mode == 3): LAYING OUT A RUG!
                    // Bottom edge anchors down first; a sweeping billowing throw wave lays the cloth
                    // smoothly from bottom (v=1) to top (v=0) over a cushion of air!
                    float layWave = Smooth01((arriveT - (1.0f - pt.v) * 0.48f) / 0.52f);
                    float archZ = -std::sin(layWave * kPi) * 185.0f * (1.0f - 0.55f * pt.v);
                    float kLay = Lerp(22.0f, 240.0f, layWave * layWave);

                    fx += (pt.rest.x - pt.pos.x) * kLay;
                    fy += (pt.rest.y - pt.pos.y) * kLay;
                    fz += ((pt.rest.z + archZ) - pt.pos.z) * (kLay * 0.95f);
                    applyAirResistance(pt, vx, vy, vz, 0.0f, -charLen_ * 0.3f * (1.0f - arriveT), gustZ, fx, fy, fz);
                }

                float nvx = (pt.pos.x - pt.prev.x) * damping;
                float nvy = (pt.pos.y - pt.prev.y) * damping;
                float nvz = (pt.pos.z - pt.prev.z) * damping;

                pt.prev = pt.pos;
                pt.pos.x += nvx + fx * h2;
                pt.pos.y += nvy + fy * h2;
                pt.pos.z += nvz + fz * h2;

                // Floor plane remains active during Curtain Open while silk lifts off the floor!
                if (mode_ == 1 && pt.pos.y > winRect_.bottom) {
                    pt.pos.y = winRect_.bottom;
                    pt.prev.y = winRect_.bottom;
                }
            }
        }
    }

    // 6 iterations of Structural + Shear + 2-hop Bending constraint relaxation
    float structK = 0.55f + 0.45f * stiff;
    float shearK  = 0.35f + 0.40f * stiff;
    float bendK   = 0.14f + 0.22f * stiff;
    constexpr int kIters = 6;

    for (int iter = 0; iter < kIters; ++iter) {
        for (uint32_t y = 0; y < kVertRows; ++y) {
            for (uint32_t x = 0; x < kVertCols; ++x) {
                uint32_t i = y * kVertCols + x;
                if (x + 1 < kVertCols) RelaxPair(i, i + 1, dx_, structK);
                if (y + 1 < kVertRows) RelaxPair(i, i + kVertCols, dy_, structK);
                if (x + 1 < kVertCols && y + 1 < kVertRows) {
                    RelaxPair(i, i + kVertCols + 1, diag_, shearK);
                    RelaxPair(i + 1, i + kVertCols, diag_, shearK);
                }
                if (x + 2 < kVertCols) RelaxPair(i, i + 2, dx_ * 2.0f, bendK);
                if (y + 2 < kVertRows) RelaxPair(i, i + 2 * kVertCols, dy_ * 2.0f, bendK);
            }
        }
    }

    // Re-enforce floor clamp after constraint relaxation for Curtain Drop
    if (mode_ == 1) {
        for (auto& pt : particles_) {
            if (pt.pos.y > winRect_.bottom) {
                pt.pos.y = winRect_.bottom;
            }
        }
    }

    for (auto& pt : particles_) {
        pt.pos.z = std::clamp(pt.pos.z, -520.0f, 520.0f);
    }

    ComputeNormals();
}

void ClothSimulator::Step(float dtSec, float progress, float durationSec, const ClothSimSettings& settings) {
    if (!initialized_) return;

    float refDuration = 0.52f;
    float timeScale = refDuration / std::max(0.20f, durationSec);
    float scaledDt = std::clamp(dtSec * timeScale, 0.0f, 0.045f);

    accumDt_ += scaledDt;
    constexpr float kSubDt = 1.0f / 120.0f;
    int substeps = 0;
    while (accumDt_ >= kSubDt && substeps < 6) {
        Substep(kSubDt, progress, settings);
        accumDt_ -= kSubDt;
        substeps++;
    }
    if (substeps == 0 && scaledDt > 1e-5f) {
        Substep(scaledDt, progress, settings);
        accumDt_ = 0.0f;
    }
}

void ClothSimulator::ExportVertices(float ox, float oy, float progress,
                                    std::vector<ClothVertex>& outVerts,
                                    float& outAlpha, float& outShadeBlend) const {
    outVerts.resize(kVertCount);
    float p = std::clamp(progress, 0.0f, 1.0f);

    // Final settle lock near p == 0 guarantees exact 1:1 flat pixel alignment & zero blink!
    float posBlend = (p <= 1e-4f) ? 0.0f : Smooth01(p / 0.14f);
    outShadeBlend = (p <= 1e-4f) ? 0.0f : Smooth01(p / 0.14f);

    // Curtain Drop & Flag Roll fade smoothly right at the end (on the floor / rolled on the left edge)
    float fadeStart = (mode_ == 1 || mode_ == 2) ? 0.72f : 0.78f;
    outAlpha = 1.0f - Smooth01((p - fadeStart) / (1.0f - fadeStart));

    for (uint32_t i = 0; i < kVertCount; ++i) {
        const Particle& pt = particles_[i];
        float px = Lerp(pt.rest.x, pt.pos.x, posBlend) - ox;
        float py = Lerp(pt.rest.y, pt.pos.y, posBlend) - oy;
        float pz = Lerp(0.0f, pt.pos.z, posBlend);

        float nx = Lerp(0.0f, pt.normal.x, posBlend);
        float ny = Lerp(0.0f, pt.normal.y, posBlend);
        float nz = Lerp(-1.0f, pt.normal.z, posBlend);
        float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nLen > 1e-6f) {
            nx /= nLen; ny /= nLen; nz /= nLen;
        } else {
            nx = 0.0f; ny = 0.0f; nz = -1.0f;
        }

        outVerts[i] = ClothVertex{ px, py, pz, nx, ny, nz, pt.u, pt.v };
    }
}

} // namespace winvfx
