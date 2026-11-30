#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pcm::input {

struct WasdConfig {
    bool enabled = true;
    float centerX = 0.16f;
    float centerY = 0.72f;
    float radiusX = 0.065f;
    float radiusY = 0.115f;
    uint32_t vkUp = 'W';
    uint32_t vkDown = 'S';
    uint32_t vkLeft = 'A';
    uint32_t vkRight = 'D';
};

struct MouseLookConfig {
    bool enabled = true;
    float anchorX = 0.68f;
    float anchorY = 0.48f;
    float maxRadius = 0.28f;
    // Calibrated BlueStacks 1.00-scale normalized screen units per raw mouse count (at 800 DPI reference).
    float sensX = 0.00135f;
    float sensY = 0.00110f;
    float mouseDpi = 800.0f;     // Physical/Reference DPI scaling (effective scale = 800 / mouseDpi)
    int mousePollingRateHz = 240; // Harmonic 120/240/480Hz pacer (0=No Limit 0ms, 120, 240, 480, 1000 Hz)
    float aimSmoothing = 0.0f;   // 1-Euro adaptive jitter filter [0.0=Raw 1:1 Linear .. 1.0=Max Smooth]
    bool linearizeFreeFireAccel = false; // True 1:1 linear default for iOS; optional BlueStacks 52-knot Android curve
    float k7xdResistanceRatio = 0.0f;    // K7XD X-axis distance resistance (0=Pure 1:1 Linear, 80=K7XD Free Fire default)
    bool keepIdleLookDown = true;        // K7XD FPS hold: keep Look finger Down across pauses (0 touch-slop stutter)
    bool hudExclusionEnabled = true;     // SDF exclusion map prevents Look Down/Reset from touching HUD buttons/D-pad
    float safeRunwayMinX = 0.55f;        // Strictly right of Free Fire's left-half [0.00..0.50) D-pad capture zone
    float safeRunwayMaxX = 0.80f;        // Clears right Fire/Scope/Jump cluster
    float hudSafetyMargin = 0.015f;      // Extra clearance buffer around button exclusion circles
    float touchSlopPrestepPt = 0.0f;     // Optional post-reset TouchSlop pre-step (0 = pure 1:1 linear over HID)
    bool centerCrosshair = true;         // Draw centered aim-lock crosshair when mouse lock is active
    float crosshairSize = 12.0f;         // Crosshair half-arm size in pixels
};

struct FireDragConfig {
    bool enabled = true;
    float x = 0.87f;
    float y = 0.72f;
    float hitRadius = 0.070f;            // Normalized button radius for HUD Exclusion SDF & F2 calibration ring
    uint32_t vkFire = 0x01; // VK_LBUTTON
    float dragSensX = 0.00045f;
    float dragSensY = 0.00095f;
    float autoDragUpPerSec = 0.0f;
    float minY = 0.06f;
    float maxY = 0.95f;
    bool keepLookActiveOnFire = false;   // false = Single-Finger Right Fire (nhac Look, nut Ban keo 100% muot khong khoa tam FF iOS)
    bool hybridFireDrag = false;         // true = Fire pulls Y + Look steers X when keepLookActiveOnFire=true
    bool syncDragSensWithLook = true;    // Syncs Fire X/Y sensitivity to Look X/Y across DPI changes
    float dragSensYScale = 1.0f;         // Multiplier relative to Look Y when syncDragSensWithLook is enabled
};

struct TapButton {
    std::string name;
    uint32_t vk = 0;
    float x = 0.5f;
    float y = 0.5f;
    float hitRadius = 0.048f;            // Normalized hitbox radius shown & calibrated in Edit Mode F2
    bool repeated = false;
    float repeatRateHz = 8.0f;
};

struct SwipeControl {
    std::string name;
    uint32_t vk = 0;
    float startX = 0.5f;
    float startY = 0.65f;
    float endX = 0.5f;
    float endY = 0.35f;
};

struct FreeLookConfig {
    bool enabled = false;
    uint32_t vkHold = 'V';
    float anchorX = 0.74f;
    float anchorY = 0.28f;
    float maxRadius = 0.24f;
    float sensX = 0.00135f;
    float sensY = 0.00110f;
};

struct ZoomControl {
    bool enabled = false;
    uint32_t vkZoomIn = 0xBB;  // VK_OEM_PLUS ('=')
    uint32_t vkZoomOut = 0xBD; // VK_OEM_MINUS ('-')
    float centerX = 0.50f;
    float centerY = 0.50f;
    float span = 0.16f;
};

struct KeymapProfile {
    std::string profileName = "Free Fire - iPhone XS (BlueStacks Scheme)";
    uint32_t vkToggleMouseLock = 0x70; // VK_F1
    uint32_t vkToggleEditMode = 0x71;  // VK_F2
    WasdConfig wasd;
    MouseLookConfig mouseLook;
    FireDragConfig fireDrag;
    FreeLookConfig freeLook;
    ZoomControl zoom;
    std::vector<TapButton> tapButtons;
    std::vector<SwipeControl> swipeControls;
};

} // namespace pcm::input
