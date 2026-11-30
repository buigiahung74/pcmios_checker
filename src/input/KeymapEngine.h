#pragma once

#include "KeymapTypes.h"
#include "../protocol/StreamProtocol.h"

#include <array>
#include <cstdint>
#include <vector>

namespace pcm::input {

// Pure state machine translating PC key presses and raw mouse deltas into multi-touch packets.
class KeymapEngine {
public:
    KeymapEngine();

    void SetProfile(const KeymapProfile& profile);
    const KeymapProfile& Profile() const { return profile_; }
    KeymapProfile& MutableProfile() { return profile_; }

    void SetMouseLocked(bool locked, std::vector<protocol::TouchPacket>& outEvents);
    bool IsMouseLocked() const { return mouseLocked_; }

    void SetContinuousHidMode(bool enabled);
    void SetContinuousHidMode(bool enabled, std::vector<protocol::TouchPacket>& outEvents);
    bool IsContinuousHidMode() const { return continuousHidMode_; }

    void SetAllowKeysWhenUnlocked(bool allow) { allowKeysWhenUnlocked_ = allow; }
    bool AllowKeysWhenUnlocked() const { return allowKeysWhenUnlocked_; }
    bool IsBoundKeyboardVk(uint32_t vk) const;
    bool IsWasdActive() const { return wasdActive_; }
    bool IsFireActive() const { return fireActive_; }
    bool IsFreeLookActive() const { return freeLookHeld_; }
    bool IsTapVkActive(uint32_t vk) const { return FindTapSlotByVk(vk) >= 0; }

    void SetLandscapeHint(bool isLandscape) {
        orientation_ = isLandscape ? protocol::VideoOrientation::LandscapeRight : protocol::VideoOrientation::Portrait;
    }
    void SetVideoOrientation(protocol::VideoOrientation orientation) { orientation_ = orientation; }
    void SetViewportDimensions(uint32_t width, uint32_t height) {
        if (width >= 2u && height >= 2u) {
            viewportSpanXPt_ = static_cast<float>(width);
            viewportSpanYPt_ = static_cast<float>(height);
        }
    }

    void OnKeyEvent(uint32_t vk, bool pressed, std::vector<protocol::TouchPacket>& outEvents);
    void OnRawMouseDelta(int32_t dx, int32_t dy);
    void Tick(float dtSeconds, std::vector<protocol::TouchPacket>& outEvents);
    void OnDirectTouch(protocol::TouchAction action, float xNorm, float yNorm, std::vector<protocol::TouchPacket>& outEvents);
    void ReleaseAll(std::vector<protocol::TouchPacket>& outEvents);

    static constexpr float kBlueStacksLookSensUnit = 0.00135f;
    static constexpr float kBlueStacksSplineRefW = 1920.0f;
    static float ToBlueStacksSens(float normPerCount) { return normPerCount / kBlueStacksLookSensUnit; }
    static float FromBlueStacksSens(float bsValue) { return bsValue * kBlueStacksLookSensUnit; }
    static float EvalBlueStacksFreeFireCurveNorm(float linearNorm);
    static float InverseBlueStacksFreeFireCurveNorm(float curvedNorm);
    static float EvalK7xdResistanceStepX(
        float curXNorm,
        float anchorXNorm,
        float dxNorm,
        float resistanceRatio,
        float dtSeconds,
        float& outConsumedFrac);

    static KeymapProfile MakeDefaultFreeFireProfile();

    // Aspect-aware HUD Exclusion Signed Distance Field & Safe Spawn solver (usable by Engine + Edit Mode UI).
    struct HudObstacle {
        float x = 0.0f;
        float y = 0.0f;
        float radiusX = 0.0f;
        float radiusY = 0.0f;
    };
    static void ResolveAspectScale(
        protocol::VideoOrientation orientation,
        float& outRxPerMinDim,
        float& outRyPerMinDim);
    static std::vector<HudObstacle> BuildHudObstacles(
        const KeymapProfile& profile,
        protocol::VideoOrientation orientation,
        bool includeLeftWasdWall = true,
        bool includeFireButton = true,
        bool includeFreeLook = true);
    static float SignedHudClearance(
        float xNorm,
        float yNorm,
        const KeymapProfile& profile,
        protocol::VideoOrientation orientation,
        const std::vector<HudObstacle>& obstacles);
    static void FindSafeLookSpawn(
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
        float& outY);

private:
    static constexpr uint8_t kFingerWasd = 0;
    static constexpr uint8_t kFingerLook = 1;
    static constexpr uint8_t kFingerFire = 2;
    static constexpr uint8_t kFingerTapStart = 3;
    static constexpr uint8_t kFingerTapEnd = 8; // inclusive (6 simultaneous tap/swipe/zoom slots)
    static constexpr uint8_t kFingerDirect = 9;
    static constexpr uint8_t kFingerLookAlt = 9; // Serialized Ping-Pong partner while mouseLocked_ (never down alongside slot 1)

    protocol::TouchPacket MakeOrientedPacket(uint8_t fingerId, protocol::TouchAction action, float xNorm, float yNorm) const;
    void UpdateWasd(std::vector<protocol::TouchPacket>& outEvents);
    void EnsureContinuousLookDown(std::vector<protocol::TouchPacket>& outEvents, bool allowDuringFire = false);
    void ComputeLookBounds(
        bool useFreeLook,
        float& outAnchorX,
        float& outAnchorY,
        float& outMinX,
        float& outMaxX,
        float& outMinY,
        float& outMaxY) const;
    float LookDpiScale() const;
    float HidMouseFlushIntervalSec() const;
    void ApplyEuroMouseFilter(
        float rawStepX,
        float rawStepY,
        float dtSeconds,
        bool hasInput,
        float& outX,
        float& outY);
    void AdvanceContinuousLook(
        float dxNorm,
        float dyNorm,
        float dtSeconds,
        std::vector<protocol::TouchPacket>& outEvents);
    void ResetLookSlotAndAnchor(std::vector<protocol::TouchPacket>& outEvents);
    void ProcessContinuousHidStep(float dtSeconds, std::vector<protocol::TouchPacket>& outEvents);
    void AdvanceContinuousLookIdle(float dtSeconds, std::vector<protocol::TouchPacket>& outEvents);
    void ReleaseLook(std::vector<protocol::TouchPacket>& outEvents);
    void ReleaseFire(std::vector<protocol::TouchPacket>& outEvents);
    int FindOrAllocateTapSlot(uint32_t vk);
    int FindTapSlotByVk(uint32_t vk) const;

    KeymapProfile profile_;
    bool continuousHidMode_ = false;
    bool mouseLocked_ = false;
    bool allowKeysWhenUnlocked_ = true;
    protocol::VideoOrientation orientation_ = protocol::VideoOrientation::LandscapeRight;
    float viewportSpanXPt_ = 812.0f;
    float viewportSpanYPt_ = 375.0f;

    int32_t pendingDx_ = 0;
    int32_t pendingDy_ = 0;
    float mouseFlushAccum_ = 0.0f;
    float holdPulseAccum_ = 0.0f;

    bool keyUp_ = false;
    bool keyDown_ = false;
    bool keyLeft_ = false;
    bool keyRight_ = false;
    bool wasdActive_ = false;
    uint8_t wasdRampStage_ = 0; // 0=settled, 1=awaiting mid-pull, 2=awaiting full-pull
    float wasdRampAccum_ = 0.0f;
    float wasdCurX_ = 0.0f;
    float wasdCurY_ = 0.0f;
    float wasdTargetX_ = 0.0f;
    float wasdTargetY_ = 0.0f;

    bool lookActive_ = false;
    bool lookFreeActive_ = false;
    bool lookHasPanReset_ = false;
    bool lookNeedsResetSlopPrestep_ = false;
    uint8_t lookSlotFinger_ = kFingerLook;
    int8_t lookResetDirX_ = 0;
    int8_t lookResetDirY_ = 0;
    float lookResetKeepX_ = 0.0f;
    float lookResetKeepY_ = 0.0f;
    float lookStrokeAnchorX_ = 0.0f;
    float lookLinearX_ = 0.0f;
    float lookCurX_ = 0.0f;
    float lookCurY_ = 0.0f;
    float lookAccumX_ = 0.0f;
    float lookAccumY_ = 0.0f;
    float lookIdleTime_ = 0.0f;
    float lookResetCooldown_ = 0.0f;
    float deferLookAfterFireSec_ = 0.0f;
    float lookOverflowX_ = 0.0f;
    float lookOverflowY_ = 0.0f;
    float lookEdgeBlockedX_ = 0.0f;
    float lookEdgeBlockedY_ = 0.0f;
    float lookSubX_ = 0.0f;
    float lookSubY_ = 0.0f;
    float lookStopIdle_ = 0.0f;
    float lookFingerAliveSec_ = 0.0f;
    bool lookPendingEdgeReset_ = false;
    float mouseFilterDt_ = 0.0f;
    float smoothRemX_ = 0.0f;
    float smoothRemY_ = 0.0f;
    float euroDerivX_ = 0.0f;
    float euroDerivY_ = 0.0f;

    bool fireActive_ = false;
    float fireWarmupSec_ = 0.0f;
    float fireCurX_ = 0.0f;
    float fireCurY_ = 0.0f;
    float fireOverflowX_ = 0.0f;
    float fireOverflowY_ = 0.0f;
    float fireSubX_ = 0.0f;
    float fireSubY_ = 0.0f;

    bool freeLookHeld_ = false;

    std::array<uint32_t, (kFingerTapEnd - kFingerTapStart + 1)> tapSlotVk_{};
    std::array<float, (kFingerTapEnd - kFingerTapStart + 1)> tapRepeatAccum_{};

    bool directActive_ = false;
    bool directHasPendingMove_ = false;
    float directDownX_ = 0.0f;
    float directDownY_ = 0.0f;
    float directPendingX_ = 0.0f;
    float directPendingY_ = 0.0f;
    float directMoveAccum_ = 0.0f;
};

} // namespace pcm::input
