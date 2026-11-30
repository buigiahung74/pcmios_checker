#pragma once

#include "../app/AppController.h"
#include "../video/D3D11Renderer.h"

#include <imgui.h>
#include <cstdint>
#include <string>

namespace pcm::ui {

struct ViewportRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    bool hovered = false;
};

struct PerformanceState {
    bool unlockMaxFps = false; // Event-driven <0.05ms wakeup avoids CPU starvation of USB HID bridge
    int targetLoopFps = 0;
    double measuredLoopFps = 0.0;
    double measuredRenderFps = 0.0;
};

class OverlayUI {
public:
    static void ApplyBlueStacksTheme();

    void Render(
        app::AppController& app,
        const video::D3D11Renderer& renderer,
        bool& mouseLocked,
        bool& editMode,
        bool& vsync,
        PerformanceState* perf = nullptr);

    const ViewportRect& LastViewport() const { return lastViewport_; }
    int VideoRotateMode() const { return videoRotateMode_; } // 0=Auto, 1=0deg, 2=90CW, 3=180, 4=270(90CCW)
    int TouchOrientMode() const { return touchOrientMode_; } // 0=Auto, 1=Portrait, 2=Land-R, 3=Land-L, 4=UpsideDown
    float Sharpness() const { return sharpness_; }
    bool IsRebindingKey() const { return rebindTarget_ != RebindTarget::None; }
    void HandleRebindKey(app::AppController& app, uint32_t vk);
    void NotifyDirectTouch(float xNorm, float yNorm);

private:
    enum class RebindTarget {
        None = 0,
        TapButton,
        SwipeControl,
        WasdUp,
        WasdDown,
        WasdLeft,
        WasdRight,
        MouseLockToggle,
        FireButton,
        FreeLookHold,
        ZoomIn,
        ZoomOut,
    };

    enum class SelectionKind {
        None = 0,
        Wasd,
        AimLook,
        Fire,
        FreeLook,
        Zoom,
        TapButton,
        SwipeControl,
    };

    void RenderTopToolbar(
        app::AppController& app,
        const app::RuntimeStats& stats,
        const video::D3D11Renderer& renderer,
        bool& mouseLocked,
        bool& editMode,
        const PerformanceState* perf);
    void RenderSettingsDrawer(
        app::AppController& app,
        const app::RuntimeStats& stats,
        const video::D3D11Renderer& renderer,
        bool& vsync,
        PerformanceState* perf);
    void RenderControlsEditorDrawer(app::AppController& app);
    void DrawKeymapOverlay(app::AppController& app, const ViewportRect& vp, bool editMode);
    void SpawnPaletteControlAt(app::AppController& app, int paletteKind, float nx, float ny);

    ViewportRect lastViewport_;
    std::string statusBanner_;
    bool showSettingsDrawer_ = false;
    bool showOnScreenControls_ = true;
    bool showWdaCrosshair_ = false;
    bool showHudExclusionRings_ = true;
    float overlayOpacity_ = 0.78f;

    int videoRotateMode_ = 0;
    int touchOrientMode_ = 0;
    float sharpness_ = 0.65f;
    float lastTouchX_ = -1.0f;
    float lastTouchY_ = -1.0f;
    double lastTouchTimestamp_ = -10.0;

    int dragTargetType_ = 0; // 0=none, 1=wasd, 2=look, 3=fire, 4=tap, 5=freelook, 6=zoom, 7=swipeStart, 8=swipeEnd, 9=wasdRadius, 10=fireRadius, 11=tapRadius
    int dragTargetIndex_ = -1;

    SelectionKind selectedKind_ = SelectionKind::None;
    int selectedIndex_ = -1;
    RebindTarget rebindTarget_ = RebindTarget::None;
    int rebindIndex_ = -1;

    char newSchemeName_[48] = "custom_scheme";
};

} // namespace pcm::ui
