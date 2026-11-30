#include "KeymapEngine.h"

#include <algorithm>
#include <cmath>

namespace pcm::input {

namespace {

float ClampNorm(float v) {
    return (std::max)(0.002f, (std::min)(0.998f, v));
}

constexpr float kMouseFlushIntervalSec = 0.009f;     // ~110 Hz rapid camera coalesce synced to iOS XPC
constexpr float kHidMouseFlushIntervalSec = 0.0f;    // Immediate (~0ms) HID dispatch per input frame
constexpr float kDirectHidFlushIntervalSec = 0.008333f;
constexpr float kDirectWdaFlushIntervalSec = 0.012f;
constexpr float kHoldPulseIntervalSec = 0.160f;      // Lightweight keepalive; HID mode holds continuously
constexpr float kMinLookSwipeNorm = 0.0075f;         // Safely above 4.5pt pan threshold in WDA mode
constexpr float kHidSafeMin = 0.04f;
constexpr float kHidSafeMax = 0.96f;
constexpr float kLookSafeMinX = 0.55f;               // Strictly right of Free Fire's left-half [0.00..0.50) D-pad zone
constexpr float kLookSafeMaxX = 0.96f;               // Clears curved right bezel edge
constexpr float kLookSafeMinY = 0.045f;              // Clears iOS Notification pull-down while maximizing upward kéo tâm headroom
constexpr float kLookSafeMaxY = 0.88f;               // Clears iOS Home indicator while maximizing downward anchor runway
constexpr float kMinResetDwellSec = 0.008f;          // Minimum lifetime before lifting a newly dropped finger again (120Hz frame)
constexpr float kHidResetCooldownSec = 0.012f;       // Legacy Fire->Look single-finger handoff separation
constexpr float kFireHoldWarmupSec = 0.004f;         // Single 240Hz tick (~4ms) ensures Fire Down lands before Move without 18ms burst freeze
constexpr float kMinHidMoveNormX = 0.00010f;         // ~6.5 HID units out of 65535: zero stair-stepping at 800..25600 DPI
constexpr float kMinHidMoveNormY = 0.00010f;
constexpr float kMaxLookOverflow = 16.0f;            // Retain 100% of fast 360/720° flicks without discarding delta
constexpr float kMaxResetOverflow = 16.0f;
constexpr float kLookStopDecaySec = 0.036f;          // Stops dead cleanly on hand stop with zero drift
constexpr float kLookIdleReleaseSec = 0.450f;        // Silently re-center idle virtual finger only after off-center pause (0 slop on micro-aim)
constexpr float kWasdRampFrame1Sec = 0.018f;         // > 16.6ms Unity frame so TouchBegan anchors joystick center
constexpr float kWasdRampFrame2Sec = 0.014f;

// Verified 52-knot natural cubic spline extracted from BlueStacks 5.12.120.6303 (HD-Player.exe @ 0x1401b2756)
// compensating Free Fire's distance-dependent touch swipe acceleration curve on X.
class BlueStacksFreeFireSpline {
public:
    static const BlueStacksFreeFireSpline& Instance() {
        static const BlueStacksFreeFireSpline inst;
        return inst;
    }

    double EvalPx(double x) const {
        if (x <= 0.0) return 0.0;
        if (x <= xs_[0]) return x; // Linear 1:1 on [0..1 px] so origin & slope stay exact at 0
        const int last = kKnots - 1;
        if (x >= xs_[last]) {
            const double endSlope = b_[last - 1] + 2.0 * c_[last - 1] * (xs_[last] - xs_[last - 1])
                                    + 3.0 * d_[last - 1] * (xs_[last] - xs_[last - 1]) * (xs_[last] - xs_[last - 1]);
            return ys_[last] + endSlope * (x - xs_[last]);
        }
        int lo = 0;
        int hi = last - 1;
        while (lo < hi) {
            const int mid = (lo + hi + 1) / 2;
            if (xs_[mid] <= x) lo = mid;
            else hi = mid - 1;
        }
        const double t = x - xs_[lo];
        return ys_[lo] + b_[lo] * t + c_[lo] * t * t + d_[lo] * t * t * t;
    }

    double InversePx(double y) const {
        if (y <= 0.0) return 0.0;
        if (y <= xs_[0]) return y;
        double lo = 0.0;
        double hi = xs_[kKnots - 1];
        if (y >= ys_[kKnots - 1]) {
            hi = xs_[kKnots - 1] + (y - ys_[kKnots - 1]) * 25.0;
        }
        for (int iter = 0; iter < 52; ++iter) {
            const double mid = 0.5 * (lo + hi);
            if (EvalPx(mid) < y) lo = mid;
            else hi = mid;
        }
        return 0.5 * (lo + hi);
    }

private:
    static constexpr int kKnots = 52;
    double xs_[kKnots] = {
        1.0, 5.192307692, 10.5885, 16.2857, 22.5, 49.09, 80.4807, 116.5909,
        135.0, 270.0, 405.0, 540.0, 675.0, 810.0, 945.0, 1080.0,
        1215.0, 1350.0, 1485.0, 1620.0, 1755.0, 1890.0, 2025.0, 2160.0,
        2295.0, 2430.0, 2565.0, 2700.0, 2835.0, 2970.0, 3105.0, 3240.0,
        6480.0, 9720.0, 12960.0, 16200.0, 19440.0, 22680.0, 25920.0, 29160.0,
        32400.0, 35640.0, 38880.0, 42120.0, 45360.0, 48600.0, 51840.0, 55080.0,
        58320.0, 61560.0, 64800.0, 68040.0
    };
    double ys_[kKnots] = {
        1.0, 5.0, 10.0, 15.0, 20.0, 40.0, 60.0, 80.0,
        85.9, 145.9, 189.9, 226.9, 263.9, 295.9, 324.9, 351.9,
        377.9, 402.9, 425.9, 448.9, 469.9, 489.9, 509.9, 529.9,
        547.9, 565.9, 583.9, 599.9, 616.9, 633.9, 648.9, 671.3,
        987.3, 1234.3, 1445.3, 1628.3, 1798.3, 1950.3, 2098.3, 2233.3,
        2373.3, 2539.3, 2643.2, 2765.2, 2880.2, 2991.2, 3096.2, 3197.2,
        3297.2, 3391.2, 3487.2, 3577.2
    };
    double b_[kKnots - 1]{};
    double c_[kKnots]{};
    double d_[kKnots - 1]{};

    BlueStacksFreeFireSpline() {
        constexpr int n = kKnots - 1;
        double h[n]{};
        double alpha[n]{};
        for (int i = 0; i < n; ++i) {
            h[i] = xs_[i + 1] - xs_[i];
        }
        for (int i = 1; i < n; ++i) {
            alpha[i] = (3.0 / h[i]) * (ys_[i + 1] - ys_[i]) - (3.0 / h[i - 1]) * (ys_[i] - ys_[i - 1]);
        }
        double l[kKnots]{};
        double mu[kKnots]{};
        double z[kKnots]{};
        l[0] = 1.0;
        for (int i = 1; i < n; ++i) {
            l[i] = 2.0 * (xs_[i + 1] - xs_[i - 1]) - h[i - 1] * mu[i - 1];
            mu[i] = h[i] / l[i];
            z[i] = (alpha[i] - h[i - 1] * z[i - 1]) / l[i];
        }
        l[n] = 1.0;
        for (int j = n - 1; j >= 0; --j) {
            c_[j] = z[j] - mu[j] * c_[j + 1];
            b_[j] = (ys_[j + 1] - ys_[j]) / h[j] - h[j] * (c_[j + 1] + 2.0 * c_[j]) / 3.0;
            d_[j] = (c_[j + 1] - c_[j]) / (3.0 * h[j]);
        }
    }
};

} // namespace

float KeymapEngine::EvalBlueStacksFreeFireCurveNorm(float linearNorm) {
    if (std::fabs(linearNorm) < 1e-8f) return 0.0f;
    const double sign = (linearNorm >= 0.0f) ? 1.0 : -1.0;
    const double px = static_cast<double>(std::fabs(linearNorm)) * static_cast<double>(kBlueStacksSplineRefW);
    return static_cast<float>(sign * BlueStacksFreeFireSpline::Instance().EvalPx(px) / static_cast<double>(kBlueStacksSplineRefW));
}

float KeymapEngine::InverseBlueStacksFreeFireCurveNorm(float curvedNorm) {
    if (std::fabs(curvedNorm) < 1e-8f) return 0.0f;
    const double sign = (curvedNorm >= 0.0f) ? 1.0 : -1.0;
    const double px = static_cast<double>(std::fabs(curvedNorm)) * static_cast<double>(kBlueStacksSplineRefW);
    return static_cast<float>(sign * BlueStacksFreeFireSpline::Instance().InversePx(px) / static_cast<double>(kBlueStacksSplineRefW));
}

float KeymapEngine::EvalK7xdResistanceStepX(
    float curXNorm,
    float anchorXNorm,
    float dxNorm,
    float resistanceRatio,
    float dtSeconds,
    float& outConsumedFrac) {
    outConsumedFrac = 1.0f;
    if (resistanceRatio <= 0.0f || std::fabs(dxNorm) < 1e-8f) {
        return curXNorm + dxNorm;
    }
    // Port of K7XD Lite Engine a.o() (a.java:1742-1767):
    // Q0 = 30 / resistanceRatio, R0 * px = physical_inches * (978 / 300).
    // Scaled by iPhone XS landscape width (~2436 / 458 ≈ 5.3188 inches).
    constexpr float kLandscapePhysicalInches = 2436.0f / 458.0f;
    constexpr float kInchesScale = kLandscapePhysicalInches * (978.0f / 300.0f);
    const float q0 = 30.0f / (std::max)(1.0f, resistanceRatio);
    const float dtMs = (std::max)(0.001f, dtSeconds) * 1000.0f;
    const int substeps = (std::max)(1, (std::min)(32, static_cast<int>(std::lround(dtMs))));
    const float subDx = dxNorm / static_cast<float>(substeps);
    float x = curXNorm;
    for (int s = 0; s < substeps; ++s) {
        const float distNorm = std::fabs(x - anchorXNorm);
        const float effDist = (distNorm + std::fabs(subDx) * 0.5f) * kInchesScale;
        const float gain = (std::max)(0.0f, (std::min)(1.0f, q0 / (effDist + 1.0f)));
        x += subDx * gain;
    }
    return x;
}

KeymapEngine::KeymapEngine() : profile_(MakeDefaultFreeFireProfile()) {}

KeymapProfile KeymapEngine::MakeDefaultFreeFireProfile() {
    KeymapProfile p;
    p.profileName = "Free Fire - iPhone XS (BlueStacks Scheme)";
    p.vkToggleMouseLock = 0x70; // F1
    p.vkToggleEditMode = 0x71;  // F2

    p.wasd = WasdConfig{};
    p.mouseLook = MouseLookConfig{};
    p.fireDrag = FireDragConfig{};
    p.freeLook = FreeLookConfig{};
    p.zoom = ZoomControl{};

    p.tapButtons = {
        {"Scope", 0x02, 0.90f, 0.48f, 0.048f, false, 8.0f},
        {"Jump", 0x20, 0.93f, 0.62f, 0.048f, false, 8.0f},
        {"Crouch", 'C', 0.92f, 0.85f, 0.048f, false, 8.0f},
        {"Prone", 'Z', 0.83f, 0.89f, 0.048f, false, 8.0f},
        {"Reload", 'R', 0.77f, 0.14f, 0.048f, false, 8.0f},
        {"Weapon1", '1', 0.79f, 0.10f, 0.045f, false, 8.0f},
        {"Weapon2", '2', 0.87f, 0.10f, 0.045f, false, 8.0f},
        {"GlooWall", 'G', 0.18f, 0.86f, 0.048f, false, 8.0f},
        {"Medkit", 'H', 0.11f, 0.86f, 0.048f, false, 8.0f},
        {"Interact", 'F', 0.66f, 0.57f, 0.048f, false, 8.0f},
        {"Backpack", 0x09, 0.07f, 0.56f, 0.048f, false, 8.0f},
        {"Sprint", 0x10, 0.16f, 0.47f, 0.048f, false, 8.0f},
    };
    return p;
}

void KeymapEngine::ResolveAspectScale(
    protocol::VideoOrientation orientation,
    float& outRxPerMinDim,
    float& outRyPerMinDim) {
    // iPhone XS logical aspect is 375 x 812 pt; keep HUD hitboxes circular in screen points.
    constexpr float kShortOverLong = 375.0f / 812.0f;
    if (orientation == protocol::VideoOrientation::LandscapeRight ||
        orientation == protocol::VideoOrientation::LandscapeLeft) {
        outRxPerMinDim = kShortOverLong;
        outRyPerMinDim = 1.0f;
    } else {
        outRxPerMinDim = 1.0f;
        outRyPerMinDim = kShortOverLong;
    }
}

std::vector<KeymapEngine::HudObstacle> KeymapEngine::BuildHudObstacles(
    const KeymapProfile& profile,
    protocol::VideoOrientation orientation,
    bool includeLeftWasdWall,
    bool includeFireButton,
    bool includeFreeLook) {
    std::vector<HudObstacle> obs;
    float rxScale = 1.0f, ryScale = 1.0f;
    ResolveAspectScale(orientation, rxScale, ryScale);
    const float margin = (std::max)(0.0f, (std::min)(0.08f, profile.mouseLook.hudSafetyMargin));

    auto addIsoCircle = [&](float x, float y, float radius) {
        const float r = (std::max)(0.01f, radius) + margin;
        obs.push_back({x, y, r * rxScale, r * ryScale});
    };

    if (includeLeftWasdWall && profile.wasd.enabled) {
        const float rx = (std::max)(profile.wasd.radiusX, 0.06f) + margin * rxScale + 0.04f;
        const float ry = (std::max)(profile.wasd.radiusY, 0.10f) + margin * ryScale + 0.06f;
        obs.push_back({profile.wasd.centerX, profile.wasd.centerY, rx, ry});
    }
    if (includeFireButton && profile.fireDrag.enabled) {
        addIsoCircle(profile.fireDrag.x, profile.fireDrag.y, profile.fireDrag.hitRadius);
    }
    if (includeFreeLook && profile.freeLook.enabled) {
        addIsoCircle(profile.freeLook.anchorX, profile.freeLook.anchorY, 0.050f);
    }
    if (profile.zoom.enabled) {
        addIsoCircle(profile.zoom.centerX, profile.zoom.centerY, 0.045f);
    }
    for (const auto& tb : profile.tapButtons) {
        addIsoCircle(tb.x, tb.y, tb.hitRadius);
    }
    for (const auto& sw : profile.swipeControls) {
        addIsoCircle(sw.startX, sw.startY, 0.045f);
        addIsoCircle(sw.endX, sw.endY, 0.045f);
    }
    return obs;
}

float KeymapEngine::SignedHudClearance(
    float xNorm,
    float yNorm,
    const KeymapProfile& profile,
    protocol::VideoOrientation orientation,
    const std::vector<HudObstacle>& obstacles) {
    float rxScale = 1.0f, ryScale = 1.0f;
    ResolveAspectScale(orientation, rxScale, ryScale);

    // Respect iOS gesture edges & strictly clear Free Fire's left-half [0.00..0.50) D-pad capture zone.
    const float minSafeX = profile.wasd.enabled
                               ? (std::max)(kLookSafeMinX, profile.mouseLook.safeRunwayMinX)
                               : kLookSafeMinX;
    float bestClearance = (xNorm - minSafeX) / rxScale;
    bestClearance = (std::min)(bestClearance, (kLookSafeMaxX - xNorm) / rxScale);
    bestClearance = (std::min)(bestClearance, (yNorm - kLookSafeMinY) / ryScale);
    bestClearance = (std::min)(bestClearance, (kLookSafeMaxY - yNorm) / ryScale);

    for (const auto& o : obstacles) {
        const float nx = (xNorm - o.x) / (std::max)(0.005f, o.radiusX);
        const float ny = (yNorm - o.y) / (std::max)(0.005f, o.radiusY);
        const float normDist = std::hypot(nx, ny);
        const float avgR = 0.5f * (o.radiusX / rxScale + o.radiusY / ryScale);
        const float d = (normDist - 1.0f) * avgR;
        bestClearance = (std::min)(bestClearance, d);
    }
    return bestClearance;
}

void KeymapEngine::FindSafeLookSpawn(
    const KeymapProfile& profile,
    protocol::VideoOrientation orientation,
    float preferX,
    float preferY,
    float minX,
    float maxX,
    float minY,
    float maxY,
    int biasDirX,
    int biasDirY,
    float& outX,
    float& outY) {
    const float loX = ClampNorm((std::min)(minX, maxX));
    const float hiX = ClampNorm((std::max)(minX, maxX));
    const float loY = ClampNorm((std::min)(minY, maxY));
    const float hiY = ClampNorm((std::max)(minY, maxY));

    preferX = (std::max)(loX, (std::min)(hiX, preferX));
    preferY = (std::max)(loY, (std::min)(hiY, preferY));

    if (!profile.mouseLook.hudExclusionEnabled) {
        outX = preferX;
        outY = preferY;
        return;
    }

    const auto obstacles = BuildHudObstacles(profile, orientation, true, true, false);
    const float prefClear = SignedHudClearance(preferX, preferY, profile, orientation, obstacles);
    if (prefClear >= 0.004f) {
        outX = preferX;
        outY = preferY;
        return;
    }

    const float spanX = (std::max)(0.01f, hiX - loX);
    const float spanY = (std::max)(0.01f, hiY - loY);

    float bestScore = -1e9f;
    float bestClear = -1e9f;
    float bestX = preferX;
    float bestY = preferY;

    constexpr int kCols = 17;
    constexpr int kRows = 13;
    for (int ix = 0; ix < kCols; ++ix) {
        const float tx = static_cast<float>(ix) / static_cast<float>(kCols - 1);
        const float cx = loX + tx * spanX;
        for (int iy = 0; iy < kRows; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(kRows - 1);
            const float cy = loY + ty * spanY;
            const float c = SignedHudClearance(cx, cy, profile, orientation, obstacles);

            float dirBonus = 0.0f;
            if (biasDirX > 0) dirBonus += (1.0f - tx) * 0.25f;
            else if (biasDirX < 0) dirBonus += tx * 0.25f;
            if (biasDirY < 0) dirBonus += ty * 0.22f;
            else if (biasDirY > 0) dirBonus += (1.0f - ty) * 0.22f;

            const float distPref = std::hypot((cx - preferX) / spanX, (cy - preferY) / spanY);
            const float score = (c >= 0.004f ? (100.0f + (std::min)(c, 0.12f) * 2.0f + dirBonus - distPref * 0.18f)
                                             : (c * 100.0f - distPref * 0.05f));
            if (score > bestScore || (std::fabs(score - bestScore) < 1e-5f && c > bestClear)) {
                bestScore = score;
                bestClear = c;
                bestX = cx;
                bestY = cy;
            }
        }
    }

    outX = bestX;
    outY = bestY;
}

protocol::TouchPacket KeymapEngine::MakeOrientedPacket(
    uint8_t fingerId,
    protocol::TouchAction action,
    float xNorm,
    float yNorm) const {
    auto pkt = protocol::MakeTouchPacket(fingerId, action, xNorm, yNorm);
    pkt.reserved = static_cast<uint16_t>(orientation_) & 0x3u;
    return pkt;
}

void KeymapEngine::SetProfile(const KeymapProfile& profile) {
    profile_ = profile;
}

void KeymapEngine::SetContinuousHidMode(bool enabled) {
    std::vector<protocol::TouchPacket> ignored;
    SetContinuousHidMode(enabled, ignored);
}

void KeymapEngine::SetContinuousHidMode(bool enabled, std::vector<protocol::TouchPacket>& outEvents) {
    if (continuousHidMode_ == enabled) return;
    continuousHidMode_ = enabled;
    lookAccumX_ = 0.0f;
    lookAccumY_ = 0.0f;
    lookIdleTime_ = 0.0f;
    holdPulseAccum_ = 0.0f;
    mouseFilterDt_ = 0.0f;
    if (!continuousHidMode_) {
        ReleaseLook(outEvents);
    } else if (mouseLocked_ && freeLookHeld_ && profile_.freeLook.enabled) {
        EnsureContinuousLookDown(outEvents);
    }
}

float KeymapEngine::LookDpiScale() const {
    const float dpi = (std::max)(100.0f, (std::min)(25600.0f, profile_.mouseLook.mouseDpi));
    return 800.0f / dpi;
}

float KeymapEngine::HidMouseFlushIntervalSec() const {
    const int hz = profile_.mouseLook.mousePollingRateHz;
    if (hz <= 0) {
        return kHidMouseFlushIntervalSec;
    }
    const int clampedHz = (std::max)(60, (std::min)(2000, hz));
    return 1.0f / static_cast<float>(clampedHz);
}

void KeymapEngine::ApplyEuroMouseFilter(
    float rawStepX,
    float rawStepY,
    float dtSeconds,
    bool hasInput,
    float& outX,
    float& outY) {
    const float s = (std::max)(0.0f, (std::min)(1.0f, profile_.mouseLook.aimSmoothing));
    if (s <= 0.005f) {
        outX = rawStepX + smoothRemX_;
        outY = rawStepY + smoothRemY_;
        smoothRemX_ = 0.0f;
        smoothRemY_ = 0.0f;
        return;
    }

    const float dt = (std::max)(0.00004f, (std::min)(0.05f, dtSeconds));
    constexpr float kTwoPi = 6.28318530718f;
    // Estimate smoothed mouse velocity using Casiez et al. (2012) 1-Euro derivative filter.
    const float alphaD = dt / (dt + 1.0f / kTwoPi);
    euroDerivX_ += alphaD * ((rawStepX / dt) - euroDerivX_);
    euroDerivY_ += alphaD * ((rawStepY / dt) - euroDerivY_);

    const float speed = std::hypot(euroDerivX_, euroDerivY_);
    const float minCutoff = 35.0f - s * 29.0f;
    const float beta = 25.0f + (1.0f - s) * 60.0f;
    const float cutoff = minCutoff + beta * speed;
    const float alpha = dt / (dt + 1.0f / (kTwoPi * cutoff));

    smoothRemX_ += rawStepX;
    smoothRemY_ += rawStepY;
    outX = smoothRemX_ * alpha;
    outY = smoothRemY_ * alpha;
    smoothRemX_ -= outX;
    smoothRemY_ -= outY;

    if (!hasInput && std::hypot(smoothRemX_, smoothRemY_) < 0.002f) {
        outX += smoothRemX_;
        outY += smoothRemY_;
        smoothRemX_ = 0.0f;
        smoothRemY_ = 0.0f;
    }
}

void KeymapEngine::ComputeLookBounds(
    bool useFreeLook,
    float& outAnchorX,
    float& outAnchorY,
    float& outMinX,
    float& outMaxX,
    float& outMinY,
    float& outMaxY) const {
    const float rawX = ClampNorm(useFreeLook ? profile_.freeLook.anchorX : profile_.mouseLook.anchorX);
    const float rawY = ClampNorm(useFreeLook ? profile_.freeLook.anchorY : profile_.mouseLook.anchorY);
    if (useFreeLook) {
        outAnchorX = (std::max)(kHidSafeMin + 0.04f, (std::min)(kHidSafeMax - 0.04f, rawX));
        outAnchorY = (std::max)(kHidSafeMin + 0.04f, (std::min)(kHidSafeMax - 0.04f, rawY));
        const float r = (std::max)(0.08f, (std::min)(0.40f, profile_.freeLook.maxRadius));
        outMinX = (std::max)(kHidSafeMin, outAnchorX - r);
        outMaxX = (std::min)(kHidSafeMax, outAnchorX + r);
        outMinY = (std::max)(kHidSafeMin, outAnchorY - r);
        outMaxY = (std::min)(kHidSafeMax, outAnchorY + r);
        return;
    }

    outAnchorX = (std::max)(kLookSafeMinX + 0.04f, (std::min)(0.84f, rawX));
    outAnchorY = (std::max)(0.28f, (std::min)(0.72f, rawY));
    const float baseR = (std::max)(0.14f, (std::min)(0.48f, profile_.mouseLook.maxRadius));
    const float rx = (std::min)(0.48f, baseR * 1.15f);
    const float ry = (std::min)(0.48f, baseR * 1.55f);
    const float rightFireClearX =
        (profile_.fireDrag.enabled && profile_.fireDrag.x >= 0.45f)
            ? (profile_.fireDrag.x - (std::max)(0.09f, profile_.fireDrag.hitRadius + profile_.mouseLook.hudSafetyMargin))
            : kLookSafeMaxX;
    const float runwayCeilX =
        profile_.mouseLook.hudExclusionEnabled
            ? (std::min)(kLookSafeMaxX, (std::min)(profile_.mouseLook.safeRunwayMaxX, rightFireClearX))
            : kLookSafeMaxX;
    const float safeMinXBound = profile_.mouseLook.hudExclusionEnabled
                                    ? (std::max)(kLookSafeMinX, profile_.mouseLook.safeRunwayMinX)
                                    : kLookSafeMinX;
    const float safeMaxXBound = (std::max)(safeMinXBound + 0.16f, runwayCeilX);
    outMinX = (std::max)(safeMinXBound, outAnchorX - rx);
    outMaxX = (std::min)(safeMaxXBound, outAnchorX + rx);
    if (outMaxX - outMinX < 0.22f) {
        outMinX = safeMinXBound;
        outMaxX = safeMaxXBound;
    }
    outMinY = (std::max)(kLookSafeMinY, outAnchorY - ry);
    outMaxY = (std::min)(kLookSafeMaxY, outAnchorY + ry);

    // BlueStacks Case 2: Keep camera Down corridor clear of Right Fire when anchor shares Fire's X column.
    if (profile_.fireDrag.enabled && profile_.fireDrag.x >= 0.45f) {
        const float fireGuardX = (std::max)(0.14f, profile_.fireDrag.hitRadius + profile_.mouseLook.hudSafetyMargin + 0.04f);
        if (outAnchorY < profile_.fireDrag.y - 0.06f &&
            std::fabs(outAnchorX - profile_.fireDrag.x) < fireGuardX) {
            const float fireGuardDistY = (std::max)(0.065f, profile_.fireDrag.hitRadius + profile_.mouseLook.hudSafetyMargin * 0.5f);
            const float fireGuardMaxY = (std::max)(outAnchorY + 0.04f, profile_.fireDrag.y - fireGuardDistY);
            outMaxY = (std::min)(outMaxY, fireGuardMaxY);
        }
    }
}

void KeymapEngine::EnsureContinuousLookDown(std::vector<protocol::TouchPacket>& outEvents, bool allowDuringFire) {
    if (!continuousHidMode_ || !mouseLocked_ || lookResetCooldown_ > 0.0f) return;
    if (!allowDuringFire && fireActive_) return;
    const bool useFreeLook = freeLookHeld_ && profile_.freeLook.enabled;
    if (!useFreeLook && !profile_.mouseLook.enabled) {
        ReleaseLook(outEvents);
        return;
    }
    if (lookActive_ && lookFreeActive_ != useFreeLook) {
        ReleaseLook(outEvents);
    }
    if (!lookActive_) {
        lookFreeActive_ = useFreeLook;
        float anchorX = 0.0f, anchorY = 0.0f, minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
        ComputeLookBounds(useFreeLook, anchorX, anchorY, minX, maxX, minY, maxY);
        const bool rightFire = (profile_.fireDrag.enabled && profile_.fireDrag.x >= 0.45f);
        const float fireClearX = rightFire
                                     ? (profile_.fireDrag.x - (std::max)(0.09f, profile_.fireDrag.hitRadius + profile_.mouseLook.hudSafetyMargin))
                                     : maxX;
        const float safeFloorX = useFreeLook ? minX : (std::max)(minX, kLookSafeMinX);
        const float runwayMinX = (!useFreeLook && profile_.mouseLook.hudExclusionEnabled)
                                     ? (std::max)(safeFloorX, profile_.mouseLook.safeRunwayMinX)
                                     : safeFloorX;
        const float runwayMaxX = (!useFreeLook && profile_.mouseLook.hudExclusionEnabled)
                                     ? (std::min)(maxX, (std::min)(profile_.mouseLook.safeRunwayMaxX, fireClearX))
                                     : (std::min)(maxX, fireClearX);
        const float effSpawnMinX = (runwayMinX < runwayMaxX - 0.04f) ? runwayMinX : safeFloorX;
        const float effSpawnMaxX = (runwayMinX < runwayMaxX - 0.04f) ? runwayMaxX : maxX;

        int biasX = 0;
        int biasY = 0;
        if (lookHasPanReset_ && !useFreeLook) {
            // Re-anchor cleanly on opposite corridor side strictly right of 0.50 while clear of Right Fire / HUD buttons.
            const float oppMinX = (std::max)(kLookSafeMinX + 0.01f, effSpawnMinX + 0.02f);
            const float safeOppMaxX = rightFire
                                          ? (std::min)(effSpawnMaxX - 0.02f, profile_.fireDrag.x - 0.09f)
                                          : (effSpawnMaxX - 0.02f);
            const float safeNonFireMaxX = rightFire
                                              ? (std::min)(effSpawnMaxX - 0.02f, profile_.fireDrag.x - 0.14f)
                                              : (effSpawnMaxX - 0.02f);
            const float safeMinY = (std::max)(minY + 0.03f, 0.16f);
            const float safeMaxY = (std::min)(maxY - 0.04f, 0.82f);
            biasX = lookResetDirX_;
            biasY = lookResetDirY_;

            if (lookResetDirX_ > 0) {
                anchorX = oppMinX;
            } else if (lookResetDirX_ < 0) {
                anchorX = (std::max)(oppMinX + 0.04f, safeOppMaxX);
            } else {
                anchorX = (std::max)(oppMinX + 0.02f, (std::min)(safeNonFireMaxX, lookResetKeepX_));
            }
            if (lookResetDirY_ < 0) {
                if (lookResetDirX_ <= 0) {
                    anchorX = (std::max)(oppMinX + 0.02f, (std::min)(anchorX, safeNonFireMaxX));
                }
                anchorY = safeMaxY;
            } else if (lookResetDirY_ > 0) {
                anchorY = safeMinY;
            } else {
                anchorY = (std::max)(safeMinY, (std::min)(safeMaxY, lookResetKeepY_));
                if (rightFire && std::fabs(anchorX - profile_.fireDrag.x) < 0.14f) {
                    anchorY = (std::min)(anchorY, (std::max)(safeMinY, profile_.fireDrag.y - 0.07f));
                }
            }
            if (profile_.mouseLook.hudExclusionEnabled) {
                FindSafeLookSpawn(
                    profile_, orientation_,
                    anchorX, anchorY,
                    effSpawnMinX, effSpawnMaxX,
                    safeMinY, safeMaxY,
                    biasX, biasY,
                    anchorX, anchorY);
            }
        } else if (!useFreeLook && profile_.mouseLook.hudExclusionEnabled) {
            FindSafeLookSpawn(
                profile_, orientation_,
                anchorX, anchorY,
                effSpawnMinX, effSpawnMaxX,
                (std::max)(minY + 0.02f, 0.12f), (std::min)(maxY - 0.03f, 0.82f),
                0, 0,
                anchorX, anchorY);
        }

        lookHasPanReset_ = false;
        lookResetDirX_ = 0;
        lookResetDirY_ = 0;
        lookResetKeepX_ = anchorX;
        lookResetKeepY_ = anchorY;
        lookStrokeAnchorX_ = anchorX;
        lookLinearX_ = 0.0f;
        lookCurX_ = anchorX;
        lookCurY_ = anchorY;
        lookFingerAliveSec_ = 0.0f;
        lookPendingEdgeReset_ = false;
        lookActive_ = true;
        lookStopIdle_ = 0.0f;
        deferLookAfterFireSec_ = 0.0f;
        outEvents.push_back(MakeOrientedPacket(
            lookSlotFinger_, protocol::TouchAction::Down, lookCurX_, lookCurY_));
    }
}

void KeymapEngine::ResetLookSlotAndAnchor(std::vector<protocol::TouchPacket>& outEvents) {
    if (!lookActive_) return;
    outEvents.push_back(MakeOrientedPacket(
        lookSlotFinger_, protocol::TouchAction::Up, lookCurX_, lookCurY_));
    lookSlotFinger_ = (lookSlotFinger_ == kFingerLook) ? kFingerLookAlt : kFingerLook;
    lookHasPanReset_ = true;
    lookNeedsResetSlopPrestep_ = (profile_.mouseLook.touchSlopPrestepPt > 0.01f);
    lookActive_ = false;
    lookLinearX_ = 0.0f;
    lookFingerAliveSec_ = 0.0f;
    lookPendingEdgeReset_ = false;
    EnsureContinuousLookDown(outEvents, true);
}

void KeymapEngine::AdvanceContinuousLook(
    float dxNorm,
    float dyNorm,
    float dtSeconds,
    std::vector<protocol::TouchPacket>& outEvents) {
    if (lookResetCooldown_ > 0.0f) {
        if (dxNorm * lookOverflowX_ < -1e-6f) lookOverflowX_ = 0.0f;
        if (dyNorm * lookOverflowY_ < -1e-6f) lookOverflowY_ = 0.0f;
        lookOverflowX_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, lookOverflowX_ + dxNorm));
        lookOverflowY_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, lookOverflowY_ + dyNorm));
        return;
    }

    if (!lookActive_) {
        EnsureContinuousLookDown(outEvents, true);
        if (!lookActive_) return;
    }

    // Cancel stale overflow immediately if the user reverses direction.
    if (dxNorm * lookOverflowX_ < -1e-6f) lookOverflowX_ = 0.0f;
    if (dyNorm * lookOverflowY_ < -1e-6f) lookOverflowY_ = 0.0f;

    if (lookPendingEdgeReset_) {
        const bool revX = (lookResetDirX_ != 0 && dxNorm * static_cast<float>(lookResetDirX_) < -1e-6f);
        const bool revY = (lookResetDirY_ != 0 && dyNorm * static_cast<float>(lookResetDirY_) < -1e-6f);
        if (revX || revY) {
            lookPendingEdgeReset_ = false;
            if (revX) lookOverflowX_ = 0.0f;
            if (revY) lookOverflowY_ = 0.0f;
            lookResetDirX_ = 0;
            lookResetDirY_ = 0;
        } else if (lookFingerAliveSec_ < kMinResetDwellSec) {
            lookOverflowX_ = (std::max)(-kMaxLookOverflow, (std::min)(kMaxLookOverflow, lookOverflowX_ + dxNorm));
            lookOverflowY_ = (std::max)(-kMaxLookOverflow, (std::min)(kMaxLookOverflow, lookOverflowY_ + dyNorm));
            return;
        } else {
            ResetLookSlotAndAnchor(outEvents);
            if (!lookActive_) return;
        }
    }

    float remX = dxNorm + lookOverflowX_ + lookSubX_;
    float remY = dyNorm + lookOverflowY_ + lookSubY_;
    lookOverflowX_ = 0.0f;
    lookOverflowY_ = 0.0f;
    lookSubX_ = 0.0f;
    lookSubY_ = 0.0f;
    if (std::fabs(remX) < 1e-6f && std::fabs(remY) < 1e-6f) return;

    float anchorX = 0.0f, anchorY = 0.0f, minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
    ComputeLookBounds(lookFreeActive_, anchorX, anchorY, minX, maxX, minY, maxY);

    // Up to 2 passes per flush: edge hits after >= kMinResetDwellSec swap slots in 0ms and apply remaining delta cleanly.
    for (int pass = 0; pass < 2; ++pass) {
        // Optional iOS TouchSlop pre-compensation applied once on the first Move immediately after an edge reset.
        if (lookNeedsResetSlopPrestep_ && lookFingerAliveSec_ < 0.050f && profile_.mouseLook.touchSlopPrestepPt > 0.01f) {
            const float mag = std::hypot(remX, remY);
            if (mag > 1e-6f) {
                const float prePt = (std::min)(12.0f, profile_.mouseLook.touchSlopPrestepPt);
                const float spanXPt = (std::max)(200.0f, viewportSpanXPt_);
                const float spanYPt = (std::max)(200.0f, viewportSpanYPt_);
                remX += (remX / mag) * (prePt / spanXPt);
                remY += (remY / mag) * (prePt / spanYPt);
                lookNeedsResetSlopPrestep_ = false;
            }
        }
        const float prevX = lookCurX_;
        const float prevY = lookCurY_;
        const bool applyK7xdResist = !lookFreeActive_ && profile_.mouseLook.k7xdResistanceRatio > 0.0f;
        const bool applySpline = !lookFreeActive_ && !applyK7xdResist && profile_.mouseLook.linearizeFreeFireAccel;
        if (applyK7xdResist && std::fabs(lookCurX_ - lookStrokeAnchorX_) > 0.02f &&
            remX * (lookCurX_ - lookStrokeAnchorX_) < -1e-6f) {
            lookStrokeAnchorX_ = prevX;
        } else if (applySpline && std::fabs(lookLinearX_) > 0.03f && remX * lookLinearX_ < -1e-6f) {
            lookStrokeAnchorX_ = prevX;
            lookLinearX_ = 0.0f;
        }
        const float candLinearX = lookLinearX_ + remX;
        float unusedFrac = 1.0f;
        const float candX = applyK7xdResist
                                ? EvalK7xdResistanceStepX(
                                      prevX, lookStrokeAnchorX_, remX,
                                      profile_.mouseLook.k7xdResistanceRatio, dtSeconds, unusedFrac)
                                : (applySpline
                                       ? (lookStrokeAnchorX_ + EvalBlueStacksFreeFireCurveNorm(candLinearX))
                                       : (prevX + remX));
        const float candY = prevY + remY;
        const float activeMinY = (prevY < minY) ? (std::max)(0.020f, prevY) : minY;
        const float activeMaxY = (prevY > maxY) ? (std::min)(0.960f, prevY) : maxY;
        const float clampX = (std::max)(minX, (std::min)(maxX, candX));
        const float clampY = (std::max)(activeMinY, (std::min)(activeMaxY, candY));

        const float deltaMoveX = clampX - prevX;
        const float deltaMoveY = clampY - prevY;
        const float overX = candX - clampX;
        const float overY = candY - clampY;
        const bool hitEdge = (std::fabs(overX) >= 1e-5f || std::fabs(overY) >= 1e-5f);
        const bool aboveTouchFloor =
            (std::fabs(deltaMoveX) >= kMinHidMoveNormX || std::fabs(deltaMoveY) >= kMinHidMoveNormY);

        if (!hitEdge && !aboveTouchFloor) {
            lookSubX_ = remX;
            lookSubY_ = remY;
            break;
        }

        float nextLinearX = candLinearX;
        float unconsumedLinearX = overX;
        if (std::fabs(overX) >= 1e-5f && applyK7xdResist) {
            const float fullStepX = candX - prevX;
            const float frac = (std::fabs(fullStepX) > 1e-7f)
                                   ? (std::max)(0.0f, (std::min)(1.0f, deltaMoveX / fullStepX))
                                   : 0.0f;
            unconsumedLinearX = remX * (1.0f - frac);
        } else if (std::fabs(overX) >= 1e-5f && applySpline) {
            nextLinearX = InverseBlueStacksFreeFireCurveNorm(clampX - lookStrokeAnchorX_);
            unconsumedLinearX = candLinearX - nextLinearX;
        }

        if (std::fabs(deltaMoveX) > 1e-6f || std::fabs(deltaMoveY) > 1e-6f) {
            lookCurX_ = clampX;
            lookCurY_ = clampY;
            lookLinearX_ = nextLinearX;
            outEvents.push_back(MakeOrientedPacket(
                lookSlotFinger_, protocol::TouchAction::Move, lookCurX_, lookCurY_));
        } else if (applySpline && std::fabs(overX) >= 1e-5f) {
            lookLinearX_ = nextLinearX;
        }

        if (!hitEdge) {
            break;
        }

        lookResetDirX_ = (overX > 1e-5f) ? 1 : ((overX < -1e-5f) ? -1 : 0);
        lookResetDirY_ = (overY > 1e-5f) ? 1 : ((overY < -1e-5f) ? -1 : 0);
        lookResetKeepX_ = lookCurX_;
        lookResetKeepY_ = lookCurY_;

        if (pass == 0 && lookFingerAliveSec_ >= kMinResetDwellSec) {
            ResetLookSlotAndAnchor(outEvents);
            if (!lookActive_) {
                lookOverflowX_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, unconsumedLinearX));
                lookOverflowY_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, overY));
                break;
            }
            ComputeLookBounds(lookFreeActive_, anchorX, anchorY, minX, maxX, minY, maxY);
            remX = unconsumedLinearX;
            remY = overY;
            if (std::fabs(remX) < 1e-6f && std::fabs(remY) < 1e-6f) {
                break;
            }
            continue;
        }

        // Finger was just placed this frame (< kMinResetDwellSec): hold full overflow until next Unity frame.
        lookOverflowX_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, unconsumedLinearX));
        lookOverflowY_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, overY));
        lookPendingEdgeReset_ = true;
        break;
    }
    (void)anchorX;
    (void)anchorY;
}

void KeymapEngine::SetMouseLocked(bool locked, std::vector<protocol::TouchPacket>& outEvents) {
    if (mouseLocked_ == locked) return;
    ReleaseAll(outEvents);
    mouseLocked_ = locked;
    if (mouseLocked_ && freeLookHeld_ && profile_.freeLook.enabled) {
        EnsureContinuousLookDown(outEvents);
    }
}

void KeymapEngine::ReleaseLook(std::vector<protocol::TouchPacket>& outEvents) {
    lookAccumX_ = 0.0f;
    lookAccumY_ = 0.0f;
    lookIdleTime_ = 0.0f;
    lookResetCooldown_ = 0.0f;
    lookOverflowX_ = 0.0f;
    lookOverflowY_ = 0.0f;
    lookEdgeBlockedX_ = 0.0f;
    lookEdgeBlockedY_ = 0.0f;
    lookSubX_ = 0.0f;
    lookSubY_ = 0.0f;
    lookStopIdle_ = 0.0f;
    lookFingerAliveSec_ = 0.0f;
    lookPendingEdgeReset_ = false;
    mouseFilterDt_ = 0.0f;
    smoothRemX_ = 0.0f;
    smoothRemY_ = 0.0f;
    euroDerivX_ = 0.0f;
    euroDerivY_ = 0.0f;
    lookFreeActive_ = false;
    lookHasPanReset_ = false;
    lookNeedsResetSlopPrestep_ = false;
    deferLookAfterFireSec_ = 0.0f;
    lookResetDirX_ = 0;
    lookResetDirY_ = 0;
    lookResetKeepX_ = 0.0f;
    lookResetKeepY_ = 0.0f;
    lookStrokeAnchorX_ = 0.0f;
    lookLinearX_ = 0.0f;
    if (lookActive_) {
        outEvents.push_back(MakeOrientedPacket(lookSlotFinger_, protocol::TouchAction::Up, lookCurX_, lookCurY_));
        lookActive_ = false;
    }
    lookSlotFinger_ = kFingerLook;
}

void KeymapEngine::ReleaseFire(std::vector<protocol::TouchPacket>& outEvents) {
    fireWarmupSec_ = 0.0f;
    fireOverflowX_ = 0.0f;
    fireOverflowY_ = 0.0f;
    fireSubX_ = 0.0f;
    fireSubY_ = 0.0f;
    if (fireActive_) {
        outEvents.push_back(MakeOrientedPacket(kFingerFire, protocol::TouchAction::Up, fireCurX_, fireCurY_));
        fireActive_ = false;
    }
}

void KeymapEngine::ReleaseAll(std::vector<protocol::TouchPacket>& outEvents) {
    const bool hadAny =
        wasdActive_ || lookActive_ || fireActive_ || directActive_ || freeLookHeld_ ||
        std::any_of(tapSlotVk_.begin(), tapSlotVk_.end(), [](uint32_t v) { return v != 0; });

    pendingDx_ = 0;
    pendingDy_ = 0;
    mouseFlushAccum_ = 0.0f;
    holdPulseAccum_ = 0.0f;
    lookAccumX_ = 0.0f;
    lookAccumY_ = 0.0f;
    lookIdleTime_ = 0.0f;
    lookResetCooldown_ = 0.0f;
    lookOverflowX_ = 0.0f;
    lookOverflowY_ = 0.0f;
    lookEdgeBlockedX_ = 0.0f;
    lookEdgeBlockedY_ = 0.0f;
    lookSubX_ = 0.0f;
    lookSubY_ = 0.0f;
    lookStopIdle_ = 0.0f;
    lookFingerAliveSec_ = 0.0f;
    lookPendingEdgeReset_ = false;
    mouseFilterDt_ = 0.0f;
    smoothRemX_ = 0.0f;
    smoothRemY_ = 0.0f;
    euroDerivX_ = 0.0f;
    euroDerivY_ = 0.0f;
    keyUp_ = keyDown_ = keyLeft_ = keyRight_ = false;
    wasdActive_ = false;
    wasdRampStage_ = 0;
    wasdRampAccum_ = 0.0f;
    wasdTargetX_ = 0.0f;
    wasdTargetY_ = 0.0f;
    lookActive_ = false;
    lookFreeActive_ = false;
    lookHasPanReset_ = false;
    lookNeedsResetSlopPrestep_ = false;
    lookSlotFinger_ = kFingerLook;
    deferLookAfterFireSec_ = 0.0f;
    lookResetDirX_ = 0;
    lookResetDirY_ = 0;
    lookResetKeepX_ = 0.0f;
    lookResetKeepY_ = 0.0f;
    lookStrokeAnchorX_ = 0.0f;
    lookLinearX_ = 0.0f;
    fireActive_ = false;
    fireWarmupSec_ = 0.0f;
    fireOverflowX_ = 0.0f;
    fireOverflowY_ = 0.0f;
    fireSubX_ = 0.0f;
    fireSubY_ = 0.0f;
    freeLookHeld_ = false;
    directActive_ = false;
    directHasPendingMove_ = false;
    directMoveAccum_ = 0.0f;
    tapSlotVk_.fill(0);
    tapRepeatAccum_.fill(0.0f);

    if (hadAny) {
        outEvents.push_back(MakeOrientedPacket(0, protocol::TouchAction::ReleaseAll, 0.0f, 0.0f));
    }
}

void KeymapEngine::UpdateWasd(std::vector<protocol::TouchPacket>& outEvents) {
    if (!profile_.wasd.enabled) return;

    float dx = 0.0f;
    float dy = 0.0f;
    if (keyLeft_) dx -= 1.0f;
    if (keyRight_) dx += 1.0f;
    if (keyUp_) dy -= 1.0f;
    if (keyDown_) dy += 1.0f;

    if (dx == 0.0f && dy == 0.0f) {
        if (wasdActive_) {
            outEvents.push_back(MakeOrientedPacket(kFingerWasd, protocol::TouchAction::Up, wasdCurX_, wasdCurY_));
            wasdActive_ = false;
            wasdRampStage_ = 0;
            wasdRampAccum_ = 0.0f;
        }
        return;
    }

    const float len = std::sqrt(dx * dx + dy * dy);
    dx /= len;
    dy /= len;

    const float centerX = ClampNorm(profile_.wasd.centerX);
    const float centerY = ClampNorm(profile_.wasd.centerY);
    const float targetX = ClampNorm(centerX + dx * profile_.wasd.radiusX);
    const float targetY = ClampNorm(centerY + dy * profile_.wasd.radiusY);

    if (!wasdActive_) {
        outEvents.push_back(MakeOrientedPacket(
            kFingerWasd, protocol::TouchAction::Down, centerX, centerY));
        wasdActive_ = true;
        holdPulseAccum_ = 0.0f;
        if (continuousHidMode_) {
            // Delay the outward drag onto subsequent Unity frames so dynamic joysticks lock at center first.
            wasdCurX_ = centerX;
            wasdCurY_ = centerY;
            wasdTargetX_ = targetX;
            wasdTargetY_ = targetY;
            wasdRampStage_ = 1;
            wasdRampAccum_ = 0.0f;
        } else {
            outEvents.push_back(MakeOrientedPacket(
                kFingerWasd, protocol::TouchAction::Move, targetX, targetY));
            wasdCurX_ = targetX;
            wasdCurY_ = targetY;
            wasdRampStage_ = 0;
        }
        return;
    }

    wasdTargetX_ = targetX;
    wasdTargetY_ = targetY;
    if (wasdRampStage_ == 0 &&
        (std::fabs(targetX - wasdCurX_) > 0.0005f || std::fabs(targetY - wasdCurY_) > 0.0005f)) {
        outEvents.push_back(MakeOrientedPacket(
            kFingerWasd, protocol::TouchAction::Move, targetX, targetY));
        wasdCurX_ = targetX;
        wasdCurY_ = targetY;
        holdPulseAccum_ = 0.0f;
    }
}

int KeymapEngine::FindTapSlotByVk(uint32_t vk) const {
    for (size_t i = 0; i < tapSlotVk_.size(); ++i) {
        if (tapSlotVk_[i] == vk) return static_cast<int>(i);
    }
    return -1;
}

int KeymapEngine::FindOrAllocateTapSlot(uint32_t vk) {
    int existing = FindTapSlotByVk(vk);
    if (existing >= 0) return existing;
    for (size_t i = 0; i < tapSlotVk_.size(); ++i) {
        if (tapSlotVk_[i] == 0) {
            tapSlotVk_[i] = vk;
            tapRepeatAccum_[i] = 0.0f;
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool KeymapEngine::IsBoundKeyboardVk(uint32_t vk) const {
    if (vk == 0 || vk == 0x01 || vk == 0x02 || vk == 0x04 || vk == 0x05 || vk == 0x06) return false;
    if (profile_.wasd.enabled &&
        (vk == profile_.wasd.vkUp || vk == profile_.wasd.vkDown ||
         vk == profile_.wasd.vkLeft || vk == profile_.wasd.vkRight)) {
        return true;
    }
    if (profile_.fireDrag.enabled && vk == profile_.fireDrag.vkFire) {
        return true;
    }
    if (profile_.freeLook.enabled && vk == profile_.freeLook.vkHold) {
        return true;
    }
    if (profile_.zoom.enabled && (vk == profile_.zoom.vkZoomIn || vk == profile_.zoom.vkZoomOut)) {
        return true;
    }
    for (const auto& btn : profile_.tapButtons) {
        if (btn.vk == vk) return true;
    }
    for (const auto& sw : profile_.swipeControls) {
        if (sw.vk == vk) return true;
    }
    return false;
}

void KeymapEngine::OnKeyEvent(uint32_t vk, bool pressed, std::vector<protocol::TouchPacket>& outEvents) {
    if (vk == 0) return;
    const bool isMouseButton = (vk == 0x01 || vk == 0x02 || vk == 0x04 || vk == 0x05 || vk == 0x06);
    if (isMouseButton && !mouseLocked_) return;
    if (!mouseLocked_ && !allowKeysWhenUnlocked_) return;

    // 1) WASD cluster
    bool isWasd = false;
    if (vk == profile_.wasd.vkUp) { keyUp_ = pressed; isWasd = true; }
    else if (vk == profile_.wasd.vkDown) { keyDown_ = pressed; isWasd = true; }
    else if (vk == profile_.wasd.vkLeft) { keyLeft_ = pressed; isWasd = true; }
    else if (vk == profile_.wasd.vkRight) { keyRight_ = pressed; isWasd = true; }
    if (isWasd) {
        UpdateWasd(outEvents);
        return;
    }

    // 2) Free look hold modifier
    if (profile_.freeLook.enabled && vk == profile_.freeLook.vkHold) {
        freeLookHeld_ = pressed;
        if (pressed) {
            EnsureContinuousLookDown(outEvents);
        } else if (lookActive_ && lookFreeActive_) {
            ReleaseLook(outEvents);
        }
        return;
    }

    // 3) Fire + Drag ("kéo tâm") button
    if (profile_.fireDrag.enabled && vk == profile_.fireDrag.vkFire) {
        const bool rightSideFire = (profile_.fireDrag.x >= 0.45f);
        const bool simultaneousPanOnFire = continuousHidMode_ && (profile_.fireDrag.keepLookActiveOnFire || !rightSideFire);
        if (pressed) {
            if (!fireActive_) {
                if (!simultaneousPanOnFire) {
                    // Single-finger Right Fire mode: lift Look cleanly so Fire owns unified X+Y drag without 2-finger FF lock.
                    ReleaseLook(outEvents);
                } else if (rightSideFire && !lookActive_ && profile_.mouseLook.enabled) {
                    // Emit Fire Down FIRST so Free Fire never drops shooting; stage Look Down >=18ms later on next frame.
                    lookResetCooldown_ = 0.0f;
                    deferLookAfterFireSec_ = kFireHoldWarmupSec;
                }
                fireCurX_ = ClampNorm(profile_.fireDrag.x);
                fireCurY_ = ClampNorm(profile_.fireDrag.y);
                fireActive_ = true;
                fireOverflowX_ = 0.0f;
                fireOverflowY_ = 0.0f;
                fireSubX_ = 0.0f;
                fireSubY_ = 0.0f;
                fireWarmupSec_ = (continuousHidMode_ && (!simultaneousPanOnFire || (profile_.fireDrag.hybridFireDrag && rightSideFire)))
                                     ? kFireHoldWarmupSec
                                     : 0.0f;
                if (!simultaneousPanOnFire) {
                    mouseFlushAccum_ = 0.0f;
                }
                outEvents.push_back(MakeOrientedPacket(
                    kFingerFire, protocol::TouchAction::Down, fireCurX_, fireCurY_));
            }
        } else {
            deferLookAfterFireSec_ = 0.0f;
            ReleaseFire(outEvents);
            if (continuousHidMode_ && mouseLocked_ && !simultaneousPanOnFire && !lookActive_) {
                // Separate Fire Up and next Look Down cleanly in single-finger mode.
                lookResetCooldown_ = kHidResetCooldownSec;
            }
        }
        return;
    }

    // 4) Zoom pinch in / out (uses slots 4 & 5 cleanly as 2 simultaneous fingers)
    if (profile_.zoom.enabled && (vk == profile_.zoom.vkZoomIn || vk == profile_.zoom.vkZoomOut)) {
        if (pressed) {
            const float cx = ClampNorm(profile_.zoom.centerX);
            const float cy = ClampNorm(profile_.zoom.centerY);
            const float s = (std::max)(0.04f, (std::min)(0.35f, profile_.zoom.span));
            const bool zoomIn = (vk == profile_.zoom.vkZoomIn);
            const float r0 = zoomIn ? (s * 0.25f) : s;
            const float r1 = zoomIn ? s : (s * 0.25f);
            outEvents.push_back(MakeOrientedPacket(kFingerTapStart + 4, protocol::TouchAction::Down, ClampNorm(cx - r0), cy));
            outEvents.push_back(MakeOrientedPacket(kFingerTapStart + 5, protocol::TouchAction::Down, ClampNorm(cx + r0), cy));
            outEvents.push_back(MakeOrientedPacket(kFingerTapStart + 4, protocol::TouchAction::Up, ClampNorm(cx - r1), cy));
            outEvents.push_back(MakeOrientedPacket(kFingerTapStart + 5, protocol::TouchAction::Up, ClampNorm(cx + r1), cy));
        }
        return;
    }

    // 5) Directional Swipe controls
    for (const auto& sw : profile_.swipeControls) {
        if (sw.vk == vk) {
            if (pressed) {
                int slot = FindOrAllocateTapSlot(vk);
                if (slot >= 0) {
                    const uint8_t fid = static_cast<uint8_t>(kFingerTapStart + slot);
                    outEvents.push_back(MakeOrientedPacket(fid, protocol::TouchAction::Down, ClampNorm(sw.startX), ClampNorm(sw.startY)));
                    outEvents.push_back(MakeOrientedPacket(fid, protocol::TouchAction::Up, ClampNorm(sw.endX), ClampNorm(sw.endY)));
                }
            } else {
                int slot = FindTapSlotByVk(vk);
                if (slot >= 0) tapSlotVk_[static_cast<size_t>(slot)] = 0;
            }
            return;
        }
    }

    // 6) Tap / Repeated Tap buttons
    for (const auto& btn : profile_.tapButtons) {
        if (btn.vk == vk) {
            if (pressed) {
                if (FindTapSlotByVk(vk) >= 0) return;
                int slot = FindOrAllocateTapSlot(vk);
                if (slot >= 0) {
                    const uint8_t fid = static_cast<uint8_t>(kFingerTapStart + slot);
                    outEvents.push_back(MakeOrientedPacket(
                        fid, protocol::TouchAction::Down, ClampNorm(btn.x), ClampNorm(btn.y)));
                }
            } else {
                int slot = FindTapSlotByVk(vk);
                if (slot >= 0) {
                    const uint8_t fid = static_cast<uint8_t>(kFingerTapStart + slot);
                    tapSlotVk_[static_cast<size_t>(slot)] = 0;
                    tapRepeatAccum_[static_cast<size_t>(slot)] = 0.0f;
                    outEvents.push_back(MakeOrientedPacket(
                        fid, protocol::TouchAction::Up, ClampNorm(btn.x), ClampNorm(btn.y)));
                }
            }
            return;
        }
    }
}

void KeymapEngine::OnRawMouseDelta(int32_t dx, int32_t dy) {
    if (!mouseLocked_) return;
    pendingDx_ += dx;
    pendingDy_ += dy;
}

void KeymapEngine::Tick(float dtSeconds, std::vector<protocol::TouchPacket>& outEvents) {
    if (dtSeconds <= 0.0f) return;

    // Repeated tap buttons pulse while held regardless of mouseLocked
    for (size_t i = 0; i < tapSlotVk_.size(); ++i) {
        const uint32_t vk = tapSlotVk_[i];
        if (vk == 0) continue;
        for (const auto& btn : profile_.tapButtons) {
            if (btn.vk == vk && btn.repeated) {
                const float hz = (std::max)(2.0f, (std::min)(25.0f, btn.repeatRateHz));
                const float period = 1.0f / hz;
                tapRepeatAccum_[i] += dtSeconds;
                if (tapRepeatAccum_[i] >= period) {
                    tapRepeatAccum_[i] = 0.0f;
                    const uint8_t fid = static_cast<uint8_t>(kFingerTapStart + i);
                    outEvents.push_back(MakeOrientedPacket(
                        fid, protocol::TouchAction::Up, ClampNorm(btn.x), ClampNorm(btn.y)));
                    outEvents.push_back(MakeOrientedPacket(
                        fid, protocol::TouchAction::Down, ClampNorm(btn.x), ClampNorm(btn.y)));
                }
                break;
            }
        }
    }

    if (!mouseLocked_ && !wasdActive_ && !fireActive_ && !directActive_) return;

    if (directActive_) {
        directMoveAccum_ += dtSeconds;
        const float directInterval = continuousHidMode_ ? kDirectHidFlushIntervalSec : kDirectWdaFlushIntervalSec;
        if (directHasPendingMove_ && directMoveAccum_ >= directInterval) {
            directMoveAccum_ = 0.0f;
            directHasPendingMove_ = false;
            directDownX_ = directPendingX_;
            directDownY_ = directPendingY_;
            outEvents.push_back(MakeOrientedPacket(
                kFingerDirect, protocol::TouchAction::Move, directDownX_, directDownY_));
        }
        if (!mouseLocked_ && !wasdActive_ && !fireActive_) return;
    }

    // 1) Multi-frame WASD initial joystick pull (Frame N: Down center -> Frame N+1: 55% -> Frame N+2: 100%)
    if (wasdActive_ && wasdRampStage_ > 0) {
        wasdRampAccum_ += dtSeconds;
        if (wasdRampStage_ == 1 && wasdRampAccum_ >= kWasdRampFrame1Sec) {
            wasdRampAccum_ = 0.0f;
            wasdRampStage_ = 2;
            const float cx = ClampNorm(profile_.wasd.centerX);
            const float cy = ClampNorm(profile_.wasd.centerY);
            wasdCurX_ = ClampNorm(cx + (wasdTargetX_ - cx) * 0.55f);
            wasdCurY_ = ClampNorm(cy + (wasdTargetY_ - cy) * 0.55f);
            outEvents.push_back(MakeOrientedPacket(
                kFingerWasd, protocol::TouchAction::Move, wasdCurX_, wasdCurY_));
        } else if (wasdRampStage_ == 2 && wasdRampAccum_ >= kWasdRampFrame2Sec) {
            wasdRampAccum_ = 0.0f;
            wasdRampStage_ = 0;
            wasdCurX_ = wasdTargetX_;
            wasdCurY_ = wasdTargetY_;
            outEvents.push_back(MakeOrientedPacket(
                kFingerWasd, protocol::TouchAction::Move, wasdCurX_, wasdCurY_));
        }
    }

    mouseFlushAccum_ += dtSeconds;
    holdPulseAccum_ += dtSeconds;

    if (fireActive_ && fireWarmupSec_ > 0.0f) {
        fireWarmupSec_ = (std::max)(0.0f, fireWarmupSec_ - dtSeconds);
    }

    if (continuousHidMode_) {
        if (lookActive_) {
            lookFingerAliveSec_ += dtSeconds;
        }
        mouseFilterDt_ += dtSeconds;

        if (lookResetCooldown_ > 0.0f) {
            lookResetCooldown_ -= dtSeconds;
            if (lookResetCooldown_ <= 0.0f) {
                lookResetCooldown_ = 0.0f;
                if (mouseLocked_ && (profile_.fireDrag.keepLookActiveOnFire || !fireActive_) &&
                    (lookHasPanReset_ || freeLookHeld_)) {
                    EnsureContinuousLookDown(outEvents, true);
                }
            }
        }

        if (deferLookAfterFireSec_ > 0.0f) {
            deferLookAfterFireSec_ = (std::max)(0.0f, deferLookAfterFireSec_ - dtSeconds);
            if (deferLookAfterFireSec_ <= 0.0f && mouseLocked_ && fireActive_ && !lookActive_ &&
                profile_.mouseLook.enabled && (profile_.fireDrag.keepLookActiveOnFire || profile_.fireDrag.x < 0.45f)) {
                EnsureContinuousLookDown(outEvents, true);
            }
        }

        const bool hasPendingDelta = (mouseLocked_ && (pendingDx_ != 0 || pendingDy_ != 0));
        const bool hasFilterRem = (std::fabs(smoothRemX_) > 1e-5f || std::fabs(smoothRemY_) > 1e-5f);
        const bool hasOverflow = (std::fabs(lookOverflowX_) > 1e-5f || std::fabs(lookOverflowY_) > 1e-5f ||
                                  std::fabs(fireOverflowX_) > 1e-5f || std::fabs(fireOverflowY_) > 1e-5f);
        const bool hasAutoDrag = (fireActive_ && profile_.fireDrag.autoDragUpPerSec > 0.0f);
        const bool canCompleteDwell = lookPendingEdgeReset_ && (lookFingerAliveSec_ >= kMinResetDwellSec);
        const bool shouldDispatch =
            hasPendingDelta || hasFilterRem || canCompleteDwell || hasAutoDrag ||
            (!lookPendingEdgeReset_ && hasOverflow);

        const float flushInterval = HidMouseFlushIntervalSec();
        // Harmonic cadence lock: wake at 0ms only from true rest (>= 2 * interval); steady motion stays phase-locked.
        const bool firstOrPostPauseFlick =
            hasPendingDelta && (!lookActive_ || lookStopIdle_ >= (std::max)(flushInterval * 2.0f, 0.012f));
        const bool readyCadence =
            (flushInterval <= 0.0f) || (mouseFlushAccum_ >= flushInterval) || canCompleteDwell || firstOrPostPauseFlick;

        if (shouldDispatch && readyCadence) {
            mouseFlushAccum_ = (flushInterval > 0.0f && !firstOrPostPauseFlick && !canCompleteDwell)
                                   ? std::fmod(mouseFlushAccum_, flushInterval)
                                   : 0.0f;
            const float stepDt = mouseFilterDt_;
            mouseFilterDt_ = 0.0f;
            ProcessContinuousHidStep(stepDt, outEvents);
        } else if (!hasPendingDelta && lookActive_ && !lookPendingEdgeReset_) {
            if (flushInterval > 0.0f) {
                mouseFlushAccum_ = (std::min)(mouseFlushAccum_, flushInterval);
            } else {
                mouseFlushAccum_ = 0.0f;
            }
            AdvanceContinuousLookIdle(dtSeconds, outEvents);
        } else {
            if (flushInterval > 0.0f) {
                mouseFlushAccum_ = (std::min)(mouseFlushAccum_, flushInterval * 2.0f);
            } else {
                mouseFlushAccum_ = 0.0f;
            }
            if (mouseLocked_ && freeLookHeld_ && profile_.freeLook.enabled && !lookActive_ &&
                lookResetCooldown_ <= 0.0f) {
                EnsureContinuousLookDown(outEvents, true);
            }
        }
    } else {
        const float flushInterval = kMouseFlushIntervalSec;
        if (mouseFlushAccum_ >= flushInterval) {
            const float flushDt = mouseFlushAccum_;
            mouseFlushAccum_ = std::fmod(mouseFlushAccum_, flushInterval);
            const float fireAutoDeltaY = (fireActive_ && profile_.fireDrag.autoDragUpPerSec > 0.0f)
                                             ? (-profile_.fireDrag.autoDragUpPerSec * flushDt)
                                             : 0.0f;
            const int32_t dx = mouseLocked_ ? pendingDx_ : 0;
            const int32_t dy = mouseLocked_ ? pendingDy_ : 0;
            pendingDx_ = 0;
            pendingDy_ = 0;

            const bool legacyFireDrag = (mouseLocked_ && fireActive_);
            if (legacyFireDrag) {
                lookAccumX_ = 0.0f;
                lookAccumY_ = 0.0f;
                lookIdleTime_ = 0.0f;
                const float fireSx = (profile_.fireDrag.dragSensX > 0.0f ? profile_.fireDrag.dragSensX : profile_.mouseLook.sensX);
                const float fireSy = (profile_.fireDrag.dragSensY > 0.0f ? profile_.fireDrag.dragSensY : profile_.mouseLook.sensY);
                const float stepX = static_cast<float>(dx) * fireSx + fireOverflowX_ + fireSubX_;
                const float stepY = static_cast<float>(dy) * fireSy + fireAutoDeltaY + fireOverflowY_ + fireSubY_;
                fireOverflowX_ = 0.0f;
                fireOverflowY_ = 0.0f;
                fireSubX_ = 0.0f;
                fireSubY_ = 0.0f;
                if (std::fabs(stepX) > 1e-5f || std::fabs(stepY) > 1e-5f) {
                    const float minFireX = 0.52f;
                    const float maxFireX = 0.960f;
                    const float prevFx = fireCurX_;
                    const float prevFy = fireCurY_;
                    fireCurX_ = (std::max)(minFireX, (std::min)(maxFireX, prevFx + stepX));
                    fireCurY_ = (std::max)(profile_.fireDrag.minY, (std::min)(profile_.fireDrag.maxY, prevFy + stepY));
                    if (std::fabs(fireCurX_ - prevFx) > 1e-5f || std::fabs(fireCurY_ - prevFy) > 1e-5f) {
                        outEvents.push_back(MakeOrientedPacket(
                            kFingerFire, protocol::TouchAction::Move, fireCurX_, fireCurY_));
                    }
                }
            } else if (mouseLocked_ && ((freeLookHeld_ && profile_.freeLook.enabled) || profile_.mouseLook.enabled)) {
                const bool useFreeLook = !fireActive_ && freeLookHeld_ && profile_.freeLook.enabled;
                const float startX = ClampNorm(useFreeLook ? profile_.freeLook.anchorX : profile_.mouseLook.anchorX);
                const float startY = ClampNorm(useFreeLook ? profile_.freeLook.anchorY : profile_.mouseLook.anchorY);
                const float dpiScale = LookDpiScale();
                const float sx = (useFreeLook ? profile_.freeLook.sensX : profile_.mouseLook.sensX) * dpiScale;
                const float sy = (useFreeLook ? profile_.freeLook.sensY : profile_.mouseLook.sensY) * dpiScale;
                const float maxR = (std::max)(0.04f, useFreeLook ? profile_.freeLook.maxRadius : profile_.mouseLook.maxRadius);

                if (dx != 0 || dy != 0) {
                    lookIdleTime_ = 0.0f;
                    lookAccumX_ = (std::max)(-4.0f, (std::min)(4.0f, lookAccumX_ + static_cast<float>(dx) * sx));
                    lookAccumY_ = (std::max)(-4.0f, (std::min)(4.0f, lookAccumY_ + static_cast<float>(dy) * sy));
                } else {
                    lookIdleTime_ += flushDt;
                    if (lookIdleTime_ >= 0.16f) {
                        lookAccumX_ = 0.0f;
                        lookAccumY_ = 0.0f;
                    }
                }

                const float accumMag = std::sqrt(lookAccumX_ * lookAccumX_ + lookAccumY_ * lookAccumY_);
                if (accumMag >= kMinLookSwipeNorm) {
                    float stepX = lookAccumX_;
                    float stepY = lookAccumY_;
                    if (accumMag > maxR) {
                        const float scale = maxR / accumMag;
                        stepX *= scale;
                        stepY *= scale;
                    }

                    const float endX = ClampNorm(startX + stepX);
                    const float endY = ClampNorm(startY + stepY);
                    const float appliedX = endX - startX;
                    const float appliedY = endY - startY;
                    const float appliedMag = std::sqrt(appliedX * appliedX + appliedY * appliedY);

                    // Subtract only what was actually dispatched; unapplied overflow stays queued smoothly.
                    lookAccumX_ -= stepX;
                    lookAccumY_ -= stepY;

                    if (appliedMag >= kMinLookSwipeNorm) {
                        lookCurX_ = endX;
                        lookCurY_ = endY;
                        lookActive_ = true;
                        outEvents.push_back(MakeOrientedPacket(
                            kFingerLook, protocol::TouchAction::Down, startX, startY));
                        outEvents.push_back(MakeOrientedPacket(
                            kFingerLook, protocol::TouchAction::Up, lookCurX_, lookCurY_));
                        lookActive_ = false;
                    }
                }
            }
        }
    }

    if (holdPulseAccum_ >= kHoldPulseIntervalSec) {
        holdPulseAccum_ = 0.0f;
        if (!continuousHidMode_ && wasdActive_) {
            outEvents.push_back(MakeOrientedPacket(
                kFingerWasd, protocol::TouchAction::Move, wasdCurX_, wasdCurY_));
        }
    }
}

void KeymapEngine::AdvanceContinuousLookIdle(float dtSeconds, std::vector<protocol::TouchPacket>& outEvents) {
    if (!lookActive_ || lookResetCooldown_ > 0.0f) return;
    lookStopIdle_ += dtSeconds;
    if (lookStopIdle_ >= kLookStopDecaySec) {
        lookOverflowX_ = 0.0f;
        lookOverflowY_ = 0.0f;
        lookEdgeBlockedX_ = 0.0f;
        lookEdgeBlockedY_ = 0.0f;
        if (lookStopIdle_ >= 0.080f) {
            smoothRemX_ = 0.0f;
            smoothRemY_ = 0.0f;
            euroDerivX_ = 0.0f;
            euroDerivY_ = 0.0f;
        }
        if (lookStopIdle_ >= 0.095f && !lookFreeActive_ &&
            ((profile_.mouseLook.linearizeFreeFireAccel && std::fabs(lookLinearX_) > 1e-5f) ||
             (profile_.mouseLook.k7xdResistanceRatio > 0.0f && std::fabs(lookCurX_ - lookStrokeAnchorX_) > 1e-5f))) {
            // Silently re-anchor origin after a short pause without lifting the finger.
            lookStrokeAnchorX_ = lookCurX_;
            lookLinearX_ = 0.0f;
        }
    }
    if (!profile_.mouseLook.keepIdleLookDown &&
        mouseLocked_ && !fireActive_ && !freeLookHeld_ &&
        profile_.mouseLook.enabled && lookActive_ && lookStopIdle_ >= kLookIdleReleaseSec) {
        float idleAnchorX = 0.0f, idleAnchorY = 0.0f, u0 = 0.0f, u1 = 0.0f, u2 = 0.0f, u3 = 0.0f;
        ComputeLookBounds(false, idleAnchorX, idleAnchorY, u0, u1, u2, u3);
        const bool farFromAnchor =
            (std::fabs(lookCurX_ - idleAnchorX) > 0.14f || std::fabs(lookCurY_ - idleAnchorY) > 0.12f);
        if (farFromAnchor) {
            // Only lift & re-center after a long off-center pause so micro-aim near center suffers 0 touch-slop.
            lookOverflowX_ = 0.0f;
            lookOverflowY_ = 0.0f;
            lookEdgeBlockedX_ = 0.0f;
            lookEdgeBlockedY_ = 0.0f;
            lookSubX_ = 0.0f;
            lookSubY_ = 0.0f;
            smoothRemX_ = 0.0f;
            smoothRemY_ = 0.0f;
            lookStrokeAnchorX_ = 0.0f;
            lookLinearX_ = 0.0f;
            lookFingerAliveSec_ = 0.0f;
            lookPendingEdgeReset_ = false;
            outEvents.push_back(MakeOrientedPacket(
                lookSlotFinger_, protocol::TouchAction::Up, lookCurX_, lookCurY_));
            lookSlotFinger_ = (lookSlotFinger_ == kFingerLook) ? kFingerLookAlt : kFingerLook;
            lookActive_ = false;
        }
    }
}

void KeymapEngine::ProcessContinuousHidStep(float dtSeconds, std::vector<protocol::TouchPacket>& outEvents) {
    const float fireAutoDeltaY = (fireActive_ && profile_.fireDrag.autoDragUpPerSec > 0.0f)
                                     ? (-profile_.fireDrag.autoDragUpPerSec * dtSeconds)
                                     : 0.0f;
    const int32_t dx = mouseLocked_ ? pendingDx_ : 0;
    const int32_t dy = mouseLocked_ ? pendingDy_ : 0;
    pendingDx_ = 0;
    pendingDy_ = 0;

    const bool hasMouseDelta = (dx != 0 || dy != 0);
    if (hasMouseDelta) {
        lookStopIdle_ = 0.0f;
    }

    const bool legacyFireDrag =
        (mouseLocked_ && fireActive_ && !profile_.fireDrag.keepLookActiveOnFire && profile_.fireDrag.x >= 0.45f);
    if (legacyFireDrag) {
        if (fireWarmupSec_ > 0.0f) {
            // Keep TouchBegan stationary on Right Fire for 1 Unity frame; preserve mouse deltas cleanly.
            pendingDx_ += dx;
            pendingDy_ += dy;
            return;
        }
        lookAccumX_ = 0.0f;
        lookAccumY_ = 0.0f;
        lookIdleTime_ = 0.0f;
        const float dpiScale = LookDpiScale();
        const float baseFireSx = profile_.fireDrag.syncDragSensWithLook
                                     ? profile_.mouseLook.sensX
                                     : (profile_.fireDrag.dragSensX > 0.0f ? profile_.fireDrag.dragSensX : profile_.mouseLook.sensX);
        const float fireSx = baseFireSx * dpiScale;
        const float baseFireSy = profile_.fireDrag.syncDragSensWithLook
                                     ? (profile_.mouseLook.sensY * (std::max)(0.10f, (std::min)(4.0f, profile_.fireDrag.dragSensYScale)))
                                     : (profile_.fireDrag.dragSensY > 0.0f ? profile_.fireDrag.dragSensY : profile_.mouseLook.sensY);
        const float fireSy = baseFireSy * dpiScale;
        float stepX = static_cast<float>(dx) * fireSx + fireOverflowX_ + fireSubX_;
        float stepY = static_cast<float>(dy) * fireSy + fireAutoDeltaY + fireOverflowY_ + fireSubY_;
        fireOverflowX_ = 0.0f;
        fireOverflowY_ = 0.0f;
        fireSubX_ = 0.0f;
        fireSubY_ = 0.0f;
        float filteredX = 0.0f;
        float filteredY = 0.0f;
        const bool activeMotion = hasMouseDelta || std::fabs(fireAutoDeltaY) > 1e-5f;
        ApplyEuroMouseFilter(stepX, stepY, dtSeconds, activeMotion, filteredX, filteredY);
        stepX = filteredX;
        stepY = filteredY;
        if (std::fabs(stepX) > 1e-6f || std::fabs(stepY) > 1e-6f) {
            const float minFireX = 0.55f;
            const float maxFireX = 0.960f;
            const float effMinY = (std::min)(profile_.fireDrag.minY, 0.055f);
            const float prevFx = fireCurX_;
            const float prevFy = fireCurY_;
            const float candFx = prevFx + stepX;
            const float candFy = prevFy + stepY;
            const float nextFx = (std::max)(minFireX, (std::min)(maxFireX, candFx));
            const float nextFy = (std::max)(effMinY, (std::min)(profile_.fireDrag.maxY, candFy));
            const bool hitXWall = (std::fabs(candFx - nextFx) >= 1e-5f);
            const bool hitYWall = (std::fabs(candFy - nextFy) >= 1e-5f);
            const bool aboveFireFloor =
                (std::fabs(nextFx - prevFx) >= kMinHidMoveNormX || std::fabs(nextFy - prevFy) >= kMinHidMoveNormY);

            if (!hitYWall && !aboveFireFloor) {
                fireSubX_ = hitXWall ? 0.0f : stepX;
                fireSubY_ = stepY;
            } else {
                fireCurX_ = nextFx;
                fireCurY_ = nextFy;
                if (std::fabs(fireCurX_ - prevFx) > 1e-6f || std::fabs(fireCurY_ - prevFy) > 1e-6f) {
                    outEvents.push_back(MakeOrientedPacket(
                        kFingerFire, protocol::TouchAction::Move, fireCurX_, fireCurY_));
                }
            }
        }
        return;
    }

    if (mouseLocked_ && ((freeLookHeld_ && profile_.freeLook.enabled) || profile_.mouseLook.enabled || fireActive_)) {
        const bool useFreeLook = !fireActive_ && freeLookHeld_ && profile_.freeLook.enabled;
        const bool hybridFire =
            fireActive_ && profile_.fireDrag.enabled && profile_.fireDrag.keepLookActiveOnFire &&
            profile_.fireDrag.hybridFireDrag && profile_.fireDrag.x >= 0.45f;
        const float dpiScale = LookDpiScale();
        const float baseSx = useFreeLook ? profile_.freeLook.sensX : profile_.mouseLook.sensX;
        const float syncedDragSy =
            profile_.fireDrag.syncDragSensWithLook
                ? (profile_.mouseLook.sensY * (std::max)(0.10f, (std::min)(4.0f, profile_.fireDrag.dragSensYScale)))
                : (profile_.fireDrag.dragSensY > 0.0f ? profile_.fireDrag.dragSensY : profile_.mouseLook.sensY);
        const float baseSy = (fireActive_ && (!profile_.fireDrag.keepLookActiveOnFire || hybridFire))
                                 ? syncedDragSy
                                 : (useFreeLook ? profile_.freeLook.sensY : profile_.mouseLook.sensY);
        const float sx = baseSx * dpiScale;
        const float sy = baseSy * dpiScale;

        float stepX = 0.0f;
        float stepY = 0.0f;
        const float rawX = static_cast<float>(dx) * sx;
        const float rawY = static_cast<float>(dy) * sy +
                           ((fireActive_ && (!profile_.fireDrag.keepLookActiveOnFire || hybridFire)) ? fireAutoDeltaY : 0.0f);
        const bool activeMotion = hasMouseDelta || std::fabs(rawY) > 1e-5f;
        ApplyEuroMouseFilter(rawX, rawY, dtSeconds, activeMotion, stepX, stepY);

        float lookStepY = stepY;
        if (hybridFire) {
            // Hybrid Fire-Drag: Fire stays strictly stationary for 18ms so shooting locks in,
            // then pulls vertical keo tam cleanly across [0.03..maxY] with zero edge-reset stutter.
            lookStepY = 0.0f;
            if (fireWarmupSec_ > 0.0f) {
                if (stepY * fireOverflowY_ < -1e-6f) fireOverflowY_ = 0.0f;
                fireOverflowY_ = (std::max)(-2.0f, (std::min)(2.0f, fireOverflowY_ + stepY));
            } else {
                const float totalFireY = stepY + fireOverflowY_ + fireSubY_;
                fireOverflowY_ = 0.0f;
                fireSubY_ = 0.0f;
                if (std::fabs(totalFireY) > 1e-6f) {
                    const float effMinY = (std::min)(profile_.fireDrag.minY, 0.055f);
                    const float prevFy = fireCurY_;
                    const float candFy = prevFy + totalFireY;
                    const float nextFy = (std::max)(effMinY, (std::min)(profile_.fireDrag.maxY, candFy));
                    const float overFy = candFy - nextFy;
                    const bool hitYWall = (std::fabs(overFy) >= 1e-5f);
                    const bool aboveFireFloor = (std::fabs(nextFy - prevFy) >= kMinHidMoveNormY);

                    if (!hitYWall && !aboveFireFloor) {
                        fireSubY_ = totalFireY;
                    } else {
                        if (std::fabs(nextFy - prevFy) > 1e-6f) {
                            fireCurY_ = nextFy;
                            outEvents.push_back(MakeOrientedPacket(
                                kFingerFire, protocol::TouchAction::Move, fireCurX_, fireCurY_));
                        }
                        if (hitYWall) {
                            lookStepY = overFy;
                        }
                    }
                }
            }
        } else if (fireActive_ && profile_.fireDrag.keepLookActiveOnFire && std::fabs(fireAutoDeltaY) > 1e-5f) {
            const float effMinY = (std::min)(profile_.fireDrag.minY, 0.030f);
            const float nextFy = (std::max)(effMinY, (std::min)(profile_.fireDrag.maxY, fireCurY_ + fireAutoDeltaY));
            if (std::fabs(nextFy - fireCurY_) > 1e-5f) {
                fireCurY_ = nextFy;
                outEvents.push_back(MakeOrientedPacket(
                    kFingerFire, protocol::TouchAction::Move, fireCurX_, fireCurY_));
            }
        }

        if (deferLookAfterFireSec_ > 0.0f && !lookActive_) {
            if (stepX * lookOverflowX_ < -1e-6f) lookOverflowX_ = 0.0f;
            if (lookStepY * lookOverflowY_ < -1e-6f) lookOverflowY_ = 0.0f;
            lookOverflowX_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, lookOverflowX_ + stepX));
            lookOverflowY_ = (std::max)(-kMaxResetOverflow, (std::min)(kMaxResetOverflow, lookOverflowY_ + lookStepY));
            return;
        }

        if (std::fabs(stepX) > 1e-6f || std::fabs(lookStepY) > 1e-6f ||
            lookPendingEdgeReset_ ||
            std::fabs(lookOverflowX_) > 1e-5f || std::fabs(lookOverflowY_) > 1e-5f) {
            AdvanceContinuousLook(stepX, lookStepY, dtSeconds, outEvents);
        } else if (useFreeLook) {
            EnsureContinuousLookDown(outEvents, true);
        } else if (lookActive_ && !lookPendingEdgeReset_) {
            AdvanceContinuousLookIdle(dtSeconds, outEvents);
        }
    }
}

void KeymapEngine::OnDirectTouch(
    protocol::TouchAction action,
    float xNorm,
    float yNorm,
    std::vector<protocol::TouchPacket>& outEvents) {
    if (mouseLocked_) return;

    const float cx = ClampNorm(xNorm);
    const float cy = ClampNorm(yNorm);
    const float moveEps = continuousHidMode_ ? 0.001f : 0.002f;
    const float directInterval = continuousHidMode_ ? kDirectHidFlushIntervalSec : kDirectWdaFlushIntervalSec;
    if (action == protocol::TouchAction::Down) {
        directActive_ = true;
        directHasPendingMove_ = false;
        directMoveAccum_ = 0.0f;
        directDownX_ = cx;
        directDownY_ = cy;
        directPendingX_ = cx;
        directPendingY_ = cy;
        outEvents.push_back(MakeOrientedPacket(kFingerDirect, protocol::TouchAction::Down, cx, cy));
    } else if (action == protocol::TouchAction::Move && directActive_) {
        if (std::fabs(cx - directDownX_) >= moveEps || std::fabs(cy - directDownY_) >= moveEps) {
            directPendingX_ = cx;
            directPendingY_ = cy;
            if (directMoveAccum_ >= directInterval) {
                directMoveAccum_ = 0.0f;
                directHasPendingMove_ = false;
                directDownX_ = cx;
                directDownY_ = cy;
                outEvents.push_back(MakeOrientedPacket(kFingerDirect, protocol::TouchAction::Move, cx, cy));
            } else {
                directHasPendingMove_ = true;
            }
        }
    } else if (action == protocol::TouchAction::Up && directActive_) {
        directActive_ = false;
        directHasPendingMove_ = false;
        directMoveAccum_ = 0.0f;
        directDownX_ = cx;
        directDownY_ = cy;
        outEvents.push_back(MakeOrientedPacket(kFingerDirect, protocol::TouchAction::Up, cx, cy));
    }
}

} // namespace pcm::input
