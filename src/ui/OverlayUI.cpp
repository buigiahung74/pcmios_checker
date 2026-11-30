#include "OverlayUI.h"
#include "../config/DeviceConfig.h"
#include "../input/KeymapSerializer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace pcm::ui {

namespace {

enum DragType {
    kDragNone = 0,
    kDragWasd = 1,
    kDragLook = 2,
    kDragFire = 3,
    kDragTap = 4,
    kDragFreeLook = 5,
    kDragZoom = 6,
    kDragSwipeStart = 7,
    kDragSwipeEnd = 8,
    kDragWasdRadius = 9,
    kDragFireRadius = 10,
    kDragTapRadius = 11,
};

void DrawExclusionEllipse(
    ImDrawList* dl,
    ImVec2 center,
    float rxPx,
    float ryPx,
    ImU32 fillCol,
    ImU32 borderCol,
    float thickness) {
    constexpr int kSegs = 32;
    ImVec2 pts[kSegs]{};
    for (int i = 0; i < kSegs; ++i) {
        const float a = (6.28318530718f * static_cast<float>(i)) / static_cast<float>(kSegs);
        pts[i] = ImVec2(center.x + std::cos(a) * rxPx, center.y + std::sin(a) * ryPx);
    }
    if ((fillCol >> IM_COL32_A_SHIFT) != 0) {
        dl->AddConvexPolyFilled(pts, kSegs, fillCol);
    }
    if ((borderCol >> IM_COL32_A_SHIFT) != 0) {
        dl->AddPolyline(pts, kSegs, borderCol, ImDrawFlags_Closed, thickness);
    }
}

void GetViewportExclusionScale(const ViewportRect& vp, float& outRxPerUnit, float& outRyPerUnit) {
    const float w = (std::max)(1.0f, vp.width);
    const float h = (std::max)(1.0f, vp.height);
    const float minDim = (std::min)(w, h);
    outRxPerUnit = minDim / w;
    outRyPerUnit = minDim / h;
}

enum PaletteKind {
    kPalTapSpot = 0,
    kPalRepeatedTap = 1,
    kPalDpad = 2,
    kPalAimPanShoot = 3,
    kPalFreeLook = 4,
    kPalSwipe = 5,
    kPalZoom = 6,
};

float Clamp01(float v) {
    return (std::max)(0.02f, (std::min)(0.98f, v));
}

bool HitTestCircle(ImVec2 mouse, ImVec2 center, float radius) {
    const float dx = mouse.x - center.x;
    const float dy = mouse.y - center.y;
    return (dx * dx + dy * dy) <= (radius * radius);
}

ImU32 ApplyAlpha(ImU32 col, float opacity) {
    const uint32_t a = static_cast<uint32_t>(
        (std::max)(0.0f, (std::min)(255.0f, static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFFu) * opacity)));
    return (col & ~(0xFFu << IM_COL32_A_SHIFT)) | (a << IM_COL32_A_SHIFT);
}

void RenderMouseTuningControls(input::KeymapProfile& prof, const char* idSuffix, bool includeResetRadius) {
    ImGui::PushID(idSuffix);
    ImGui::Text("Nhay chuot (X Ngang / Y Doc & DPI)");
    float bsX = input::KeymapEngine::ToBlueStacksSens(prof.mouseLook.sensX);
    float bsY = input::KeymapEngine::ToBlueStacksSens(prof.mouseLook.sensY);
    const float halfW = (std::max)(92.0f, (ImGui::GetContentRegionAvail().x - 8.0f) * 0.5f);
    ImGui::SetNextItemWidth(halfW - 22.0f);
    if (ImGui::DragFloat("X##BsX", &bsX, 0.05f, 0.10f, 20.00f, "%.2f")) {
        prof.mouseLook.sensX = input::KeymapEngine::FromBlueStacksSens(bsX);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(halfW - 22.0f);
    if (ImGui::DragFloat("Y##BsY", &bsY, 0.05f, 0.10f, 20.00f, "%.2f")) {
        prof.mouseLook.sensY = input::KeymapEngine::FromBlueStacksSens(bsY);
    }

    float dpiVal = prof.mouseLook.mouseDpi;
    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::InputFloat("Mouse DPI", &dpiVal, 100.0f, 400.0f, "%.0f")) {
        prof.mouseLook.mouseDpi = (std::max)(100.0f, (std::min)(25600.0f, dpiVal));
    }
    if (ImGui::SmallButton("800")) prof.mouseLook.mouseDpi = 800.0f;
    ImGui::SameLine();
    if (ImGui::SmallButton("1600")) prof.mouseLook.mouseDpi = 1600.0f;
    ImGui::SameLine();
    if (ImGui::SmallButton("3200")) prof.mouseLook.mouseDpi = 3200.0f;
    ImGui::SameLine();
    if (ImGui::SmallButton("6400")) prof.mouseLook.mouseDpi = 6400.0f;
    ImGui::SameLine();
    if (ImGui::SmallButton("12800")) prof.mouseLook.mouseDpi = 12800.0f;

    const float dpiScale = 800.0f / (std::max)(100.0f, (std::min)(25600.0f, prof.mouseLook.mouseDpi));
    const float effLookXPtPer100 = prof.mouseLook.sensX * dpiScale * 81200.0f;
    const float effDragYBase = prof.fireDrag.syncDragSensWithLook
                                   ? (prof.mouseLook.sensY * (std::max)(0.10f, (std::min)(4.0f, prof.fireDrag.dragSensYScale)))
                                   : prof.fireDrag.dragSensY;
    const float effLookYPtPer100 = prof.mouseLook.sensY * dpiScale * 37500.0f;
    const float effFirePtPer100 = (prof.fireDrag.keepLookActiveOnFire && !prof.fireDrag.hybridFireDrag)
                                      ? effLookYPtPer100
                                      : (effDragYBase * dpiScale * 37500.0f);
    const bool starvedProfile = (effLookXPtPer100 < 4.0f || effFirePtPer100 < 4.0f ||
                                 prof.mouseLook.linearizeFreeFireAccel || prof.mouseLook.safeRunwayMinX < 0.54f);
    ImGui::TextColored(starvedProfile ? ImVec4(1.0f, 0.72f, 0.28f, 1.0f) : ImVec4(0.55f, 0.85f, 0.72f, 1.0f),
                       "X: %.1f pt | Y: %.1f pt | Ban Y: %.1f pt (/100cts)",
                       effLookXPtPer100, effLookYPtPer100, effFirePtPer100);

    ImGui::Text("Tan so quet & Che do Keo Tam");
    const int pollRates[] = {120, 240, 480, 0};
    const char* pollLabels[] = {"120Hz", "240Hz", "480Hz", "0ms"};
    for (int pi = 0; pi < 4; ++pi) {
        if (pi > 0) ImGui::SameLine();
        const bool selRate = (prof.mouseLook.mousePollingRateHz == pollRates[pi]);
        if (selRate) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.52f, 0.95f, 1.0f));
        if (ImGui::SmallButton(pollLabels[pi])) prof.mouseLook.mousePollingRateHz = pollRates[pi];
        if (selRate) ImGui::PopStyleColor();
    }

    int fireMode = !prof.fireDrag.keepLookActiveOnFire ? 0 : (prof.fireDrag.hybridFireDrag ? 2 : 1);
    const char* fireModes[] = {
        "Single-Finger Fire (Khuyen dung FF iOS)",
        "Dual-Finger (Nut Ban im, Look X+Y)",
        "Hybrid Fire-Drag (Keo nut Ban + Look X)"
    };
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##FireMode", &fireMode, fireModes, IM_ARRAYSIZE(fireModes))) {
        if (fireMode == 0) {
            prof.fireDrag.keepLookActiveOnFire = false;
            prof.fireDrag.hybridFireDrag = false;
        } else if (fireMode == 1) {
            prof.fireDrag.keepLookActiveOnFire = true;
            prof.fireDrag.hybridFireDrag = false;
        } else {
            prof.fireDrag.keepLookActiveOnFire = true;
            prof.fireDrag.hybridFireDrag = true;
        }
    }

    if (!prof.fireDrag.keepLookActiveOnFire || prof.fireDrag.hybridFireDrag) {
        ImGui::Checkbox("Dong bo Keo Tam X/Y = Look", &prof.fireDrag.syncDragSensWithLook);
        if (prof.fireDrag.syncDragSensWithLook) {
            ImGui::SetNextItemWidth((std::max)(110.0f, ImGui::GetContentRegionAvail().x - 64.0f));
            ImGui::SliderFloat("Ty le Keo Y", &prof.fireDrag.dragSensYScale, 0.50f, 2.00f, "%.2fx");
            ImGui::SameLine();
            if (ImGui::SmallButton("1.0x")) prof.fireDrag.dragSensYScale = 1.0f;
        } else {
            ImGui::SliderFloat("Fire Keo Tam Y", &prof.fireDrag.dragSensY, 0.00010f, 0.0300f, "%.5f");
        }
    }

    ImGui::Checkbox("Tam Lock", &prof.mouseLook.centerCrosshair);
    if (prof.mouseLook.centerCrosshair) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(92.0f);
        ImGui::SliderFloat("##CrossSz", &prof.mouseLook.crosshairSize, 4.0f, 24.0f, "Sz %.0f");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset Chuan 1:1")) {
        prof.mouseLook.aimSmoothing = 0.0f;
        prof.mouseLook.mousePollingRateHz = 240;
        prof.mouseLook.k7xdResistanceRatio = 0.0f;
        prof.mouseLook.linearizeFreeFireAccel = false;
        prof.mouseLook.keepIdleLookDown = true;
        prof.mouseLook.hudExclusionEnabled = true;
        prof.mouseLook.safeRunwayMinX = 0.55f;
        prof.mouseLook.safeRunwayMaxX = 0.80f;
        prof.mouseLook.maxRadius = 0.24f;
        prof.mouseLook.touchSlopPrestepPt = 0.0f;
        prof.fireDrag.keepLookActiveOnFire = false;
        prof.fireDrag.hybridFireDrag = false;
        prof.fireDrag.syncDragSensWithLook = true;
        prof.fireDrag.dragSensYScale = 1.0f;
    }

    if (ImGui::CollapsingHeader("Nang cao (Cam giac & Vung xoay)")) {
        ImGui::SliderFloat("1-Euro Smooth", &prof.mouseLook.aimSmoothing, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("K7XD Resist X", &prof.mouseLook.k7xdResistanceRatio, 0.0f, 160.0f,
                           prof.mouseLook.k7xdResistanceRatio <= 0.5f ? "Off (1:1)" : "%.0f");
        ImGui::Checkbox("Keep Look Down", &prof.mouseLook.keepIdleLookDown);
        ImGui::SameLine();
        ImGui::Checkbox("HUD SDF Guard", &prof.mouseLook.hudExclusionEnabled);
        ImGui::Checkbox("FF Spline (Android)", &prof.mouseLook.linearizeFreeFireAccel);
        if (includeResetRadius) {
            ImGui::SliderFloat("Reset Radius", &prof.mouseLook.maxRadius, 0.14f, 0.42f, "%.2f");
            if (prof.mouseLook.hudExclusionEnabled) {
                ImGui::SliderFloat("Runway Min X", &prof.mouseLook.safeRunwayMinX, 0.55f, 0.68f, "%.2f");
                ImGui::SliderFloat("Runway Max X", &prof.mouseLook.safeRunwayMaxX, 0.66f, 0.90f, "%.2f");
                ImGui::SliderFloat("SDF Margin", &prof.mouseLook.hudSafetyMargin, 0.0f, 0.04f, "%.3f");
            }
            ImGui::SliderFloat("Reset Slop", &prof.mouseLook.touchSlopPrestepPt, 0.0f, 8.0f, "%.1f pt");
            if (!prof.fireDrag.keepLookActiveOnFire) {
                ImGui::SliderFloat("Fire Drag X", &prof.fireDrag.dragSensX, 0.00005f, 0.020f, "%.5f");
            }
            ImGui::SliderFloat("Auto Drag Up/s", &prof.fireDrag.autoDragUpPerSec, 0.0f, 0.60f, "%.2f");
        }
    }
    ImGui::PopID();
}

float KeyBadgeHalfWidth(const char* txt, float radius) {
    const ImVec2 ts = ImGui::CalcTextSize(txt);
    return (std::max)(radius, ts.x * 0.5f + 9.0f);
}

void DrawKeycapBadge(
    ImDrawList* dl,
    ImVec2 center,
    const char* label,
    float radius,
    bool selected,
    bool active,
    bool rebinding,
    float opacity,
    ImU32 accentFill = IM_COL32(28, 34, 46, 225),
    ImU32 accentBorder = IM_COL32(115, 195, 255, 220)) {

    ImU32 fill = active ? IM_COL32(36, 195, 115, 235) : accentFill;
    ImU32 border = rebinding ? IM_COL32(255, 200, 55, 255)
                             : (selected ? IM_COL32(255, 92, 68, 255)
                                         : (active ? IM_COL32(130, 255, 185, 255) : accentBorder));
    fill = ApplyAlpha(fill, opacity);
    border = ApplyAlpha(border, opacity);
    const ImU32 textCol = ApplyAlpha(IM_COL32(244, 247, 252, 245), (std::max)(opacity, 0.35f));

    const char* txt = rebinding ? "?" : label;
    const ImVec2 ts = ImGui::CalcTextSize(txt);
    const float halfW = (std::max)(radius, ts.x * 0.5f + 9.0f);
    const float thickness = (selected || active || rebinding) ? 2.2f : 1.5f;

    if (halfW > radius + 1.0f) {
        const ImVec2 tl(center.x - halfW, center.y - radius);
        const ImVec2 br(center.x + halfW, center.y + radius);
        dl->AddRectFilled(tl, br, fill, radius);
        dl->AddRect(tl, br, border, radius, 0, thickness);
    } else {
        dl->AddCircleFilled(center, radius, fill, 28);
        dl->AddCircle(center, radius, border, 28, thickness);
    }
    dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y - ts.y * 0.5f), textCol, txt);
}

ImVec2 SmallCloseBadgeCenter(ImVec2 center, float halfW, float radius) {
    return ImVec2(center.x + halfW * 0.85f, center.y - radius * 0.80f);
}

bool DrawSmallCloseBadge(ImDrawList* dl, ImVec2 center, float halfW, float radius, ImVec2 mouse) {
    const ImVec2 xCenter = SmallCloseBadgeCenter(center, halfW, radius);
    const bool hovered = HitTestCircle(mouse, xCenter, 8.0f);
    dl->AddCircleFilled(xCenter, 7.0f, hovered ? IM_COL32(235, 65, 55, 255) : IM_COL32(42, 48, 60, 235), 16);
    dl->AddCircle(xCenter, 7.0f, IM_COL32(210, 218, 230, 200), 16, 1.0f);
    dl->AddLine(ImVec2(xCenter.x - 2.6f, xCenter.y - 2.6f), ImVec2(xCenter.x + 2.6f, xCenter.y + 2.6f), IM_COL32(245, 245, 245, 255), 1.3f);
    dl->AddLine(ImVec2(xCenter.x + 2.6f, xCenter.y - 2.6f), ImVec2(xCenter.x - 2.6f, xCenter.y + 2.6f), IM_COL32(245, 245, 245, 255), 1.3f);
    return hovered;
}

} // namespace

void OverlayUI::ApplyBlueStacksTheme() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding = ImVec2(10.0f, 8.0f);
    s.FramePadding = ImVec2(9.0f, 5.0f);
    s.CellPadding = ImVec2(6.0f, 4.0f);
    s.ItemSpacing = ImVec2(8.0f, 6.0f);
    s.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    s.ScrollbarSize = 11.0f;
    s.GrabMinSize = 10.0f;

    s.WindowRounding = 0.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 5.0f;
    s.PopupRounding = 6.0f;
    s.ScrollbarRounding = 6.0f;
    s.GrabRounding = 4.0f;
    s.TabRounding = 5.0f;

    s.WindowBorderSize = 1.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 1.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.067f, 0.090f, 1.00f);       // surface.canvas #0E1117
    c[ImGuiCol_ChildBg] = ImVec4(0.082f, 0.098f, 0.133f, 1.00f);        // surface.panel  #151922
    c[ImGuiCol_PopupBg] = ImVec4(0.098f, 0.118f, 0.157f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.169f, 0.200f, 0.267f, 1.00f);         // border.subtle  #2B3344
    c[ImGuiCol_FrameBg] = ImVec4(0.114f, 0.137f, 0.188f, 1.00f);        // surface.raised #1D2330
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.155f, 0.188f, 0.255f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.176f, 0.216f, 0.294f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.137f, 0.165f, 0.224f, 1.00f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.188f, 0.231f, 0.314f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.141f, 0.459f, 0.875f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.176f, 0.549f, 1.000f, 0.35f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.176f, 0.549f, 1.000f, 0.55f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.176f, 0.549f, 1.000f, 0.75f);
    c[ImGuiCol_CheckMark] = ImVec4(0.231f, 0.616f, 1.000f, 1.00f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.231f, 0.616f, 1.000f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.392f, 0.710f, 1.000f, 1.00f);
    c[ImGuiCol_Separator] = ImVec4(0.169f, 0.200f, 0.267f, 1.00f);
    c[ImGuiCol_Text] = ImVec4(0.925f, 0.945f, 0.976f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.510f, 0.560f, 0.640f, 1.00f);
}

void OverlayUI::HandleRebindKey(app::AppController& app, uint32_t vk) {
    if (rebindTarget_ == RebindTarget::None || vk == 0) return;
    auto& prof = app.Keymap().MutableProfile();
    switch (rebindTarget_) {
        case RebindTarget::TapButton:
            if (rebindIndex_ >= 0 && rebindIndex_ < static_cast<int>(prof.tapButtons.size())) {
                auto& tb = prof.tapButtons[static_cast<size_t>(rebindIndex_)];
                tb.vk = vk;
                statusBanner_ = "Bound '" + tb.name + "' to [" + input::VkToDisplayName(vk) + "]";
            }
            break;
        case RebindTarget::SwipeControl:
            if (rebindIndex_ >= 0 && rebindIndex_ < static_cast<int>(prof.swipeControls.size())) {
                auto& sw = prof.swipeControls[static_cast<size_t>(rebindIndex_)];
                sw.vk = vk;
                statusBanner_ = "Bound '" + sw.name + "' to [" + input::VkToDisplayName(vk) + "]";
            }
            break;
        case RebindTarget::WasdUp:
            prof.wasd.vkUp = vk;
            statusBanner_ = "D-Pad Up -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::WasdDown:
            prof.wasd.vkDown = vk;
            statusBanner_ = "D-Pad Down -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::WasdLeft:
            prof.wasd.vkLeft = vk;
            statusBanner_ = "D-Pad Left -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::WasdRight:
            prof.wasd.vkRight = vk;
            statusBanner_ = "D-Pad Right -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::MouseLockToggle:
            prof.vkToggleMouseLock = vk;
            statusBanner_ = "Aim Lock toggle -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::FireButton:
            prof.fireDrag.vkFire = vk;
            statusBanner_ = "Fire Drag key -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::FreeLookHold:
            prof.freeLook.vkHold = vk;
            statusBanner_ = "Free Look hold -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::ZoomIn:
            prof.zoom.vkZoomIn = vk;
            statusBanner_ = "Zoom In -> [" + input::VkToDisplayName(vk) + "]";
            break;
        case RebindTarget::ZoomOut:
            prof.zoom.vkZoomOut = vk;
            statusBanner_ = "Zoom Out -> [" + input::VkToDisplayName(vk) + "]";
            break;
        default:
            break;
    }
    rebindTarget_ = RebindTarget::None;
    rebindIndex_ = -1;
}

void OverlayUI::NotifyDirectTouch(float xNorm, float yNorm) {
    lastTouchX_ = xNorm;
    lastTouchY_ = yNorm;
    lastTouchTimestamp_ = ImGui::GetTime();
}

void OverlayUI::SpawnPaletteControlAt(app::AppController& app, int paletteKind, float nx, float ny) {
    auto& prof = app.Keymap().MutableProfile();
    nx = Clamp01(nx);
    ny = Clamp01(ny);

    switch (paletteKind) {
        case kPalTapSpot: {
            input::TapButton btn;
            btn.name = "Tap " + std::to_string(prof.tapButtons.size() + 1);
            btn.vk = 'E';
            btn.x = nx;
            btn.y = ny;
            btn.repeated = false;
            prof.tapButtons.push_back(btn);
            selectedKind_ = SelectionKind::TapButton;
            selectedIndex_ = static_cast<int>(prof.tapButtons.size()) - 1;
            rebindTarget_ = RebindTarget::TapButton;
            rebindIndex_ = selectedIndex_;
            statusBanner_ = "Added Tap spot: press any key to assign...";
            break;
        }
        case kPalRepeatedTap: {
            input::TapButton btn;
            btn.name = "Burst " + std::to_string(prof.tapButtons.size() + 1);
            btn.vk = 'Q';
            btn.x = nx;
            btn.y = ny;
            btn.repeated = true;
            btn.repeatRateHz = 10.0f;
            prof.tapButtons.push_back(btn);
            selectedKind_ = SelectionKind::TapButton;
            selectedIndex_ = static_cast<int>(prof.tapButtons.size()) - 1;
            rebindTarget_ = RebindTarget::TapButton;
            rebindIndex_ = selectedIndex_;
            statusBanner_ = "Added Repeated tap (10/s): press a key to assign...";
            break;
        }
        case kPalDpad: {
            prof.wasd.enabled = true;
            prof.wasd.centerX = nx;
            prof.wasd.centerY = ny;
            selectedKind_ = SelectionKind::Wasd;
            selectedIndex_ = -1;
            statusBanner_ = "Placed D-pad (WASD). Drag edge handle to resize.";
            break;
        }
        case kPalAimPanShoot: {
            prof.mouseLook.enabled = true;
            prof.mouseLook.anchorX = nx;
            prof.mouseLook.anchorY = ny;
            prof.fireDrag.enabled = true;
            selectedKind_ = SelectionKind::AimLook;
            selectedIndex_ = -1;
            statusBanner_ = "Placed Aim, pan & shoot anchor.";
            break;
        }
        case kPalFreeLook: {
            prof.freeLook.enabled = true;
            prof.freeLook.anchorX = nx;
            prof.freeLook.anchorY = ny;
            selectedKind_ = SelectionKind::FreeLook;
            selectedIndex_ = -1;
            rebindTarget_ = RebindTarget::FreeLookHold;
            statusBanner_ = "Placed Free Look: press a key to bind hold key (default V).";
            break;
        }
        case kPalSwipe: {
            input::SwipeControl sw;
            sw.name = "Swipe " + std::to_string(prof.swipeControls.size() + 1);
            sw.vk = 'T';
            sw.startX = nx;
            sw.startY = Clamp01(ny + 0.08f);
            sw.endX = nx;
            sw.endY = Clamp01(ny - 0.14f);
            prof.swipeControls.push_back(sw);
            selectedKind_ = SelectionKind::SwipeControl;
            selectedIndex_ = static_cast<int>(prof.swipeControls.size()) - 1;
            rebindTarget_ = RebindTarget::SwipeControl;
            rebindIndex_ = selectedIndex_;
            statusBanner_ = "Added Swipe: press a key to assign, drag Start/End arrows.";
            break;
        }
        case kPalZoom: {
            prof.zoom.enabled = true;
            prof.zoom.centerX = nx;
            prof.zoom.centerY = ny;
            selectedKind_ = SelectionKind::Zoom;
            selectedIndex_ = -1;
            statusBanner_ = "Enabled Zoom (+ / -).";
            break;
        }
        default:
            break;
    }
}

void OverlayUI::Render(
    app::AppController& app,
    const video::D3D11Renderer& renderer,
    bool& mouseLocked,
    bool& editMode,
    bool& vsync,
    PerformanceState* perf) {

    const ImGuiViewport* mainVp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(mainVp->WorkPos);
    ImGui::SetNextWindowSize(mainVp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));

    const ImGuiWindowFlags rootFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

    if (ImGui::Begin("PCM iOS Root", nullptr, rootFlags)) {
        const auto stats = app.GetStats();
        RenderTopToolbar(app, stats, renderer, mouseLocked, editMode, perf);

        // Left settings drawer (open automatically while USB stream isn't running or toggled)
        const bool showLeftDrawer = showSettingsDrawer_;
        if (showLeftDrawer) {
            if (ImGui::BeginChild("SettingsDrawer", ImVec2(290.0f, 0.0f), ImGuiChildFlags_Borders)) {
                RenderSettingsDrawer(app, stats, renderer, vsync, perf);
            }
            ImGui::EndChild();
            ImGui::SameLine();
        }

        const float rightDrawerW = editMode ? 296.0f : 0.0f;
        const float canvasW = rightDrawerW > 0.0f ? (ImGui::GetContentRegionAvail().x - rightDrawerW - 8.0f) : 0.0f;

        if (ImGui::BeginChild("ScreenCanvas", ImVec2(canvasW, 0.0f), ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const ImVec2 origin = ImGui::GetCursorScreenPos();

            float aspect = 19.5f / 9.0f;
            if (renderer.VideoWidth() > 0 && renderer.VideoHeight() > 0) {
                aspect = static_cast<float>(renderer.VideoWidth()) / static_cast<float>(renderer.VideoHeight());
            }

            float drawW = avail.x;
            float drawH = drawW / aspect;
            if (drawH > avail.y) {
                drawH = avail.y;
                drawW = drawH * aspect;
            }
            const float drawX = origin.x + (avail.x - drawW) * 0.5f;
            const float drawY = origin.y + (avail.y - drawH) * 0.5f;

            lastViewport_ = {drawX, drawY, drawW, drawH, false};

            ImGui::SetCursorScreenPos(ImVec2(drawX, drawY));
            if (renderer.VideoSRV() != nullptr) {
                ImGui::Image(reinterpret_cast<ImTextureID>(renderer.VideoSRV()), ImVec2(drawW, drawH));
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRect(ImVec2(drawX - 1.0f, drawY - 1.0f),
                            ImVec2(drawX + drawW + 1.0f, drawY + drawH + 1.0f),
                            IM_COL32(48, 58, 78, 220), 2.0f, 0, 1.0f);
            } else {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(ImVec2(drawX, drawY), ImVec2(drawX + drawW, drawY + drawH),
                                  IM_COL32(16, 20, 28, 255), 10.0f);
                dl->AddRect(ImVec2(drawX, drawY), ImVec2(drawX + drawW, drawY + drawH),
                            IM_COL32(55, 70, 96, 255), 10.0f, 0, 1.5f);
                const char* msg = "Waiting for iPhone XS ReplayKit USB stream (port 8200)...\nClick 'Connect USB' in the top bar.";
                ImVec2 ts = ImGui::CalcTextSize(msg);
                dl->AddText(ImVec2(drawX + (drawW - ts.x) * 0.5f, drawY + (drawH - ts.y) * 0.5f),
                            IM_COL32(170, 185, 210, 255), msg);
                ImGui::InvisibleButton("VideoPlaceholder", ImVec2(drawW, drawH));
            }
            lastViewport_.hovered = ImGui::IsItemHovered();

            // Drag-and-drop spawn from BlueStacks Controls Editor palette onto mirrored screen
            if (editMode && ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("PCM_PALETTE_ITEM")) {
                    if (payload->DataSize == sizeof(int) && drawW > 1.0f && drawH > 1.0f) {
                        const int kind = *static_cast<const int*>(payload->Data);
                        const ImVec2 mp = ImGui::GetIO().MousePos;
                        SpawnPaletteControlAt(app, kind, (mp.x - drawX) / drawW, (mp.y - drawY) / drawH);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            if (showOnScreenControls_ || editMode) {
                DrawKeymapOverlay(app, lastViewport_, editMode);
            } else if (!mouseLocked && showWdaCrosshair_) {
                // Still show crisp direct touch cursor feedback even if HUD key badges are hidden.
                DrawKeymapOverlay(app, lastViewport_, false);
            }

            // BlueStacks-style center crosshair overlay while cursor lock is active.
            const auto& mouseCfg = app.Keymap().Profile().mouseLook;
            if (mouseLocked && !editMode && mouseCfg.centerCrosshair && drawW > 20.0f && drawH > 20.0f) {
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                const float cx = drawX + drawW * 0.5f;
                const float cy = drawY + drawH * 0.5f;
                const float arm = (std::max)(4.0f, (std::min)(36.0f, mouseCfg.crosshairSize));
                const float gap = (std::max)(2.0f, arm * 0.28f);
                const ImU32 shadowCol = IM_COL32(0, 0, 0, 195);
                const ImU32 crossCol = app.Keymap().IsFireActive()
                                           ? IM_COL32(255, 85, 85, 245)
                                           : IM_COL32(70, 245, 165, 240);
                cdl->AddLine(ImVec2(cx - arm, cy), ImVec2(cx - gap, cy), shadowCol, 3.0f);
                cdl->AddLine(ImVec2(cx + gap, cy), ImVec2(cx + arm, cy), shadowCol, 3.0f);
                cdl->AddLine(ImVec2(cx, cy - arm), ImVec2(cx, cy - gap), shadowCol, 3.0f);
                cdl->AddLine(ImVec2(cx, cy + gap), ImVec2(cx, cy + arm), shadowCol, 3.0f);
                cdl->AddLine(ImVec2(cx - arm, cy), ImVec2(cx - gap, cy), crossCol, 1.5f);
                cdl->AddLine(ImVec2(cx + gap, cy), ImVec2(cx + arm, cy), crossCol, 1.5f);
                cdl->AddLine(ImVec2(cx, cy - arm), ImVec2(cx, cy - gap), crossCol, 1.5f);
                cdl->AddLine(ImVec2(cx, cy + gap), ImVec2(cx, cy + arm), crossCol, 1.5f);
                cdl->AddCircleFilled(ImVec2(cx, cy), 1.8f, crossCol, 10);
            }
        }
        ImGui::EndChild();

        if (editMode) {
            ImGui::SameLine();
            if (ImGui::BeginChild("ControlsEditorDrawer", ImVec2(rightDrawerW, 0.0f), ImGuiChildFlags_Borders)) {
                RenderControlsEditorDrawer(app);
            }
            ImGui::EndChild();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void OverlayUI::RenderTopToolbar(
    app::AppController& app,
    const app::RuntimeStats& stats,
    const video::D3D11Renderer& renderer,
    bool& mouseLocked,
    bool& editMode,
    const PerformanceState* perf) {
    (void)renderer;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.075f, 0.088f, 0.122f, 1.0f));
    if (ImGui::BeginChild("TopBar", ImVec2(0.0f, 40.0f), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool allGood = stats.videoConnected && stats.touchConnected;
        const ImU32 dotCol = allGood ? IM_COL32(46, 204, 113, 255)
                                     : ((stats.videoConnected || stats.touchConnected)
                                            ? IM_COL32(243, 156, 18, 255)
                                            : IM_COL32(231, 76, 60, 255));
        dl->AddCircleFilled(ImVec2(pos.x + 6.0f, pos.y + 11.0f), 4.5f, dotCol, 16);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("PCM iOS");
        ImGui::SameLine();

        const auto devices = app.Devices();
        if (stats.videoConnected) {
            ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.55f, 1.0f), "| %.0f FPS", stats.videoFps);
        } else if (devices.empty()) {
            ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f), "| No USB");
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.35f, 1.0f), "| USB Ready");
        }
        (void)perf;
        ImGui::SameLine();

        if (!stats.videoConnected && !stats.touchConnected) {
            if (ImGui::Button("Connect USB")) {
                app.RefreshDevices();
                app.ConnectSelectedDevice();
            }
        } else {
            if (ImGui::Button("Disconnect")) {
                app.DisconnectAll();
            }
        }
        ImGui::SameLine();

        // BlueStacks quick toggle: On-screen controls + Opacity
        ImGui::Checkbox("HUD", &showOnScreenControls_);
        ImGui::SameLine();
        int opPct = static_cast<int>(overlayOpacity_ * 100.0f + 0.5f);
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::SliderInt("##HudOpacity", &opPct, 10, 100, "Op %d%%")) {
            overlayOpacity_ = static_cast<float>(opPct) / 100.0f;
        }
        ImGui::SameLine();

        // Compact link badge (verbose telemetry lives inside Settings -> Thong so & Debug)
        if (stats.touchConnected && stats.touchUsingHid) {
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.65f, 1.0f),
                               stats.touchUsingNativeDll ? "| HID Native" : "| HID OK");
            ImGui::SameLine();
        } else if (stats.touchConnected) {
            ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.98f, 1.0f), "| WDA OK");
            ImGui::SameLine();
        } else {
            ImGui::TextDisabled("| Wait HID");
            ImGui::SameLine();
        }

        // Right-aligned action buttons
        const float rightGroupW = 352.0f;
        const float availX = ImGui::GetContentRegionAvail().x;
        if (availX > rightGroupW) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + availX - rightGroupW);
        }

        const std::string aimKey = input::VkToDisplayName(app.Keymap().Profile().vkToggleMouseLock);
        const std::string aimLabel = std::string(mouseLocked ? "Aim Locked [" : "Aim Lock [") + aimKey + "]";
        ImGui::PushStyleColor(ImGuiCol_Button, mouseLocked ? ImVec4(0.16f, 0.52f, 0.95f, 1.0f) : ImVec4(0.14f, 0.17f, 0.23f, 1.0f));
        if (ImGui::Button(aimLabel.c_str(), ImVec2(118.0f, 0.0f))) {
            mouseLocked = !mouseLocked;
            if (mouseLocked) editMode = false;
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();

        const std::string editKey = input::VkToDisplayName(app.Keymap().Profile().vkToggleEditMode);
        const std::string editLabel = std::string(editMode ? "Close Editor [" : "Key Editor [") + editKey + "]";
        ImGui::PushStyleColor(ImGuiCol_Button, editMode ? ImVec4(0.90f, 0.30f, 0.22f, 1.0f) : ImVec4(0.14f, 0.17f, 0.23f, 1.0f));
        if (ImGui::Button(editLabel.c_str(), ImVec2(130.0f, 0.0f))) {
            editMode = !editMode;
            if (editMode) mouseLocked = false;
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();

        ImGui::PushStyleColor(ImGuiCol_Button, showSettingsDrawer_ ? ImVec4(0.22f, 0.42f, 0.72f, 1.0f) : ImVec4(0.14f, 0.17f, 0.23f, 1.0f));
        if (ImGui::Button("Display / USB", ImVec2(92.0f, 0.0f))) {
            showSettingsDrawer_ = !showSettingsDrawer_;
        }
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void OverlayUI::RenderSettingsDrawer(
    app::AppController& app,
    const app::RuntimeStats& stats,
    const video::D3D11Renderer& renderer,
    bool& vsync,
    PerformanceState* perf) {

    ImGui::Text("Device & Video Settings");
    ImGui::Separator();

    if (ImGui::Button("Refresh USB")) app.RefreshDevices();
    ImGui::SameLine();
    if (ImGui::Button("Connect USB")) app.ConnectSelectedDevice();
    ImGui::SameLine();
    if (ImGui::Button("Disconnect")) app.DisconnectAll();

    const auto devices = app.Devices();
    if (devices.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1.0f), "No iPhone detected via usbmuxd");
    } else {
        int sel = app.SelectedDeviceIndex();
        for (int i = 0; i < static_cast<int>(devices.size()); ++i) {
            const auto& d = devices[static_cast<size_t>(i)];
            char label[128]{};
            std::snprintf(label, sizeof(label), "ID %u | %s", d.deviceId, d.serialNumber.c_str());
            if (ImGui::Selectable(label, sel == i)) {
                app.SetSelectedDeviceIndex(i);
            }
        }
    }

    ImGui::Separator();
    ImGui::Checkbox("VSync (Tat = Do tre thap nhat)", &vsync);
    const char* rotItems[] = {"Auto", "0 deg (Portrait)", "90 CW", "180 deg", "270 / 90 CCW (Landscape)"};
    ImGui::Combo("Rotate", &videoRotateMode_, rotItems, IM_ARRAYSIZE(rotItems));
    const char* touchItems[] = {"Auto (Theo man hinh)", "Portrait", "Landscape-R", "Landscape-L", "UpsideDown"};
    ImGui::Combo("Touch Ori", &touchOrientMode_, touchItems, IM_ARRAYSIZE(touchItems));
    ImGui::SliderFloat("CAS Sharpness", &sharpness_, 0.0f, 1.0f, "%.2f");
    if (videoRotateMode_ != 0 || touchOrientMode_ != 0) {
        if (ImGui::Button("Reset Rotate & Touch to Auto")) {
            videoRotateMode_ = 0;
            touchOrientMode_ = 0;
        }
    }

    ImGui::Separator();
    auto& prof = app.Keymap().MutableProfile();
    RenderMouseTuningControls(prof, "QuickSettings", false);

    if (ImGui::CollapsingHeader("Thong so & Debug")) {
        ImGui::Text("Video: %s", stats.videoStatus.c_str());
        if (stats.videoWidth > 0) {
            ImGui::Text("Src: %ux%u -> Out: %ux%u | RawOri: %u",
                        stats.videoWidth, stats.videoHeight,
                        renderer.VideoWidth(), renderer.VideoHeight(),
                        static_cast<unsigned int>(stats.rawVideoOrientation));
        }
        ImGui::Text("Touch: %s (Pkts: %llu)", stats.touchStatus.c_str(), static_cast<unsigned long long>(stats.touchPacketsSent));
        ImGui::TextWrapped("Native DLL (Step 2): %s", stats.nativeDllStatus.c_str());
        ImGui::TextWrapped("Last Input: %s", stats.lastInputDebug.c_str());
        ImGui::TextWrapped("%s Ack: %s", stats.touchUsingHid ? "HID" : "WDA", stats.lastWdaAck.c_str());
        if (perf) {
            ImGui::TextColored(ImVec4(0.55f, 0.90f, 0.85f, 1.0f),
                               "PC Loop: %.0f FPS | GPU: %.0f FPS",
                               perf->measuredLoopFps, perf->measuredRenderFps);
            ImGui::Checkbox("Busy-Spin Max Loop", &perf->unlockMaxFps);
            ImGui::SliderInt("Loop Cap (0=Auto)", &perf->targetLoopFps, 0, 30000,
                             perf->targetLoopFps == 0 ? "Auto" : "%d FPS");
        }
        bool keysUnlocked = app.Keymap().AllowKeysWhenUnlocked();
        if (ImGui::Checkbox("Keys Active Without AimLock", &keysUnlocked)) {
            app.Keymap().SetAllowKeysWhenUnlocked(keysUnlocked);
        }
        ImGui::Checkbox("Show Ack Crosshair", &showWdaCrosshair_);
        ImGui::SameLine();
        ImGui::Checkbox("Show SDF Rings (F2)", &showHudExclusionRings_);
    }
}

void OverlayUI::RenderControlsEditorDrawer(app::AppController& app) {
    auto& prof = app.Keymap().MutableProfile();

    ImGui::TextColored(ImVec4(0.95f, 0.96f, 0.99f, 1.0f), "Controls Editor (BlueStacks Mode)");
    ImGui::Separator();

    // Scheme switcher
    const auto schemes = app.ListProfilePaths();
    ImGui::Text("Control scheme");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##SchemeCombo", app.ProfilePath().c_str())) {
        for (const auto& sp : schemes) {
            const bool isSel = (sp == app.ProfilePath());
            if (ImGui::Selectable(sp.c_str(), isSel)) {
                app.SetProfilePath(sp);
                std::string err;
                if (app.LoadDefaultProfile(err)) {
                    statusBanner_ = "Loaded scheme: " + sp;
                } else {
                    statusBanner_ = "Load failed: " + err;
                }
            }
        }
        ImGui::EndCombo();
    }

    const float thirdW = (ImGui::GetContentRegionAvail().x - 16.0f) / 3.0f;
    if (ImGui::Button("Save Scheme", ImVec2(thirdW, 0.0f))) {
        std::string err;
        if (app.SaveDefaultProfile(err)) statusBanner_ = "Saved " + app.ProfilePath();
        else statusBanner_ = "Save failed: " + err;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload", ImVec2(thirdW, 0.0f))) {
        std::string err;
        if (app.LoadDefaultProfile(err)) statusBanner_ = "Reloaded " + app.ProfilePath();
        else statusBanner_ = "Reload failed: " + err;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset", ImVec2(thirdW, 0.0f))) {
        app.ResetDefaultProfile();
        statusBanner_ = "Reset to Free Fire default scheme.";
    }

    const float availRowW = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(availRowW - 86.0f);
    ImGui::InputText("##NewScheme", newSchemeName_, sizeof(newSchemeName_));
    ImGui::SameLine();
    if (ImGui::Button("Save As", ImVec2(78.0f, 0.0f)) && newSchemeName_[0] != '\0') {
        std::string path = std::string("profiles/") + newSchemeName_;
        if (path.find(".json") == std::string::npos) path += ".json";
        app.SetProfilePath(path);
        std::string err;
        if (app.SaveDefaultProfile(err)) statusBanner_ = "Created " + path;
        else statusBanner_ = "Create failed: " + err;
    }

    ImGui::Separator();
    ImGui::Text("Add controls (Drag onto screen or click)");

    struct PalItem {
        const char* title;
        const char* hint;
        int kind;
    };
    const PalItem items[] = {
        {"Tap spot", "Single key press", kPalTapSpot},
        {"Repeated tap", "Auto-burst hold", kPalRepeatedTap},
        {"D-pad", "WASD joystick", kPalDpad},
        {"Aim, pan & shoot", "Mouse look + Fire", kPalAimPanShoot},
        {"Free look", "Hold eye peek", kPalFreeLook},
        {"Swipe", "Directional swipe", kPalSwipe},
        {"Zoom", "Pinch In/Out (+/-)", kPalZoom},
    };

    if (ImGui::BeginTable("PaletteGrid", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (int i = 0; i < IM_ARRAYSIZE(items); ++i) {
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.118f, 0.141f, 0.196f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.173f, 0.212f, 0.294f, 1.0f));
            if (ImGui::Button(items[i].title, ImVec2(-1.0f, 38.0f))) {
                SpawnPaletteControlAt(app, items[i].kind, 0.50f, 0.50f);
            }
            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                ImGui::SetDragDropPayload("PCM_PALETTE_ITEM", &items[i].kind, sizeof(int));
                ImGui::Text("Drop '%s' on screen", items[i].title);
                ImGui::EndDragDropSource();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", items[i].hint);
            }
            ImGui::PopStyleColor(2);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    if (rebindTarget_ != RebindTarget::None) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f), "Waiting for key/mouse press to bind...");
        ImGui::SameLine();
        if (ImGui::SmallButton("Cancel")) {
            rebindTarget_ = RebindTarget::None;
            rebindIndex_ = -1;
        }
    }

    // Selected Control Inspector
    ImGui::Text("Selected Control Properties");
    if (selectedKind_ == SelectionKind::TapButton &&
        selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(prof.tapButtons.size())) {
        auto& tb = prof.tapButtons[static_cast<size_t>(selectedIndex_)];
        char nameBuf[64]{};
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", tb.name.c_str());
        if (ImGui::InputText("Label", nameBuf, sizeof(nameBuf))) tb.name = nameBuf;

        const std::string bindTxt = "Key: [" + input::VkToDisplayName(tb.vk) + "]  (Click to Rebind)";
        if (ImGui::Button(bindTxt.c_str(), ImVec2(-1.0f, 0.0f))) {
            rebindTarget_ = RebindTarget::TapButton;
            rebindIndex_ = selectedIndex_;
        }
        ImGui::SliderFloat("Pos X", &tb.x, 0.02f, 0.98f, "%.3f");
        ImGui::SliderFloat("Pos Y", &tb.y, 0.02f, 0.98f, "%.3f");
        ImGui::SliderFloat("Hitbox Radius", &tb.hitRadius, 0.020f, 0.140f, "%.3f");
        ImGui::Checkbox("Repeated Tap (Burst)", &tb.repeated);
        if (tb.repeated) {
            ImGui::SliderFloat("Burst Rate (Hz)", &tb.repeatRateHz, 2.0f, 20.0f, "%.1f/s");
        }
        if (ImGui::Button("Delete Control", ImVec2(-1.0f, 0.0f))) {
            prof.tapButtons.erase(prof.tapButtons.begin() + selectedIndex_);
            selectedKind_ = SelectionKind::None;
            selectedIndex_ = -1;
        }
    } else if (selectedKind_ == SelectionKind::Fire) {
        ImGui::Checkbox("Enable Fire Drag", &prof.fireDrag.enabled);
        if (ImGui::Button(("Fire Key [" + input::VkToDisplayName(prof.fireDrag.vkFire) + "]").c_str(), ImVec2(-1.0f, 0.0f))) {
            rebindTarget_ = RebindTarget::FireButton;
        }
        ImGui::SliderFloat("Fire Pos X", &prof.fireDrag.x, 0.05f, 0.96f, "%.3f");
        ImGui::SliderFloat("Fire Pos Y", &prof.fireDrag.y, 0.05f, 0.96f, "%.3f");
        ImGui::SliderFloat("Fire Hitbox Radius", &prof.fireDrag.hitRadius, 0.030f, 0.160f, "%.3f");
        ImGui::SliderFloat("Fire Min Y", &prof.fireDrag.minY, 0.02f, 0.60f, "%.2f");
        ImGui::SliderFloat("Fire Max Y", &prof.fireDrag.maxY, 0.40f, 0.98f, "%.2f");
        ImGui::Separator();
        RenderMouseTuningControls(prof, "FireEditor", true);
    } else if (selectedKind_ == SelectionKind::SwipeControl &&
               selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(prof.swipeControls.size())) {
        auto& sw = prof.swipeControls[static_cast<size_t>(selectedIndex_)];
        char nameBuf[64]{};
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", sw.name.c_str());
        if (ImGui::InputText("Label", nameBuf, sizeof(nameBuf))) sw.name = nameBuf;

        const std::string bindTxt = "Key: [" + input::VkToDisplayName(sw.vk) + "]  (Click to Rebind)";
        if (ImGui::Button(bindTxt.c_str(), ImVec2(-1.0f, 0.0f))) {
            rebindTarget_ = RebindTarget::SwipeControl;
            rebindIndex_ = selectedIndex_;
        }
        ImGui::SliderFloat("Start X", &sw.startX, 0.02f, 0.98f, "%.3f");
        ImGui::SliderFloat("Start Y", &sw.startY, 0.02f, 0.98f, "%.3f");
        ImGui::SliderFloat("End X", &sw.endX, 0.02f, 0.98f, "%.3f");
        ImGui::SliderFloat("End Y", &sw.endY, 0.02f, 0.98f, "%.3f");
        if (ImGui::Button("Delete Swipe", ImVec2(-1.0f, 0.0f))) {
            prof.swipeControls.erase(prof.swipeControls.begin() + selectedIndex_);
            selectedKind_ = SelectionKind::None;
            selectedIndex_ = -1;
        }
    } else if (selectedKind_ == SelectionKind::Wasd) {
        ImGui::Checkbox("Enable D-Pad", &prof.wasd.enabled);
        ImGui::SliderFloat("Center X", &prof.wasd.centerX, 0.02f, 0.98f, "%.3f");
        ImGui::SliderFloat("Center Y", &prof.wasd.centerY, 0.02f, 0.98f, "%.3f");
        ImGui::SliderFloat("Radius X", &prof.wasd.radiusX, 0.03f, 0.22f, "%.3f");
        ImGui::SliderFloat("Radius Y", &prof.wasd.radiusY, 0.03f, 0.30f, "%.3f");
        if (ImGui::Button(("Up: " + input::VkToDisplayName(prof.wasd.vkUp)).c_str(), ImVec2(124.0f, 0.0f))) rebindTarget_ = RebindTarget::WasdUp;
        ImGui::SameLine();
        if (ImGui::Button(("Down: " + input::VkToDisplayName(prof.wasd.vkDown)).c_str(), ImVec2(124.0f, 0.0f))) rebindTarget_ = RebindTarget::WasdDown;
        if (ImGui::Button(("Left: " + input::VkToDisplayName(prof.wasd.vkLeft)).c_str(), ImVec2(124.0f, 0.0f))) rebindTarget_ = RebindTarget::WasdLeft;
        ImGui::SameLine();
        if (ImGui::Button(("Right: " + input::VkToDisplayName(prof.wasd.vkRight)).c_str(), ImVec2(124.0f, 0.0f))) rebindTarget_ = RebindTarget::WasdRight;
    } else if (selectedKind_ == SelectionKind::FreeLook) {
        ImGui::Checkbox("Enable Free Look", &prof.freeLook.enabled);
        if (ImGui::Button(("Hold Key: " + input::VkToDisplayName(prof.freeLook.vkHold)).c_str(), ImVec2(-1.0f, 0.0f))) {
            rebindTarget_ = RebindTarget::FreeLookHold;
        }
        float flX = input::KeymapEngine::ToBlueStacksSens(prof.freeLook.sensX);
        float flY = input::KeymapEngine::ToBlueStacksSens(prof.freeLook.sensY);
        if (ImGui::DragFloat("Sens X", &flX, 0.03f, 0.10f, 8.00f, "%.2f")) {
            prof.freeLook.sensX = input::KeymapEngine::FromBlueStacksSens(flX);
        }
        if (ImGui::DragFloat("Sens Y", &flY, 0.03f, 0.10f, 8.00f, "%.2f")) {
            prof.freeLook.sensY = input::KeymapEngine::FromBlueStacksSens(flY);
        }
    } else if (selectedKind_ == SelectionKind::Zoom) {
        ImGui::Checkbox("Enable Zoom", &prof.zoom.enabled);
        if (ImGui::Button(("Zoom In: " + input::VkToDisplayName(prof.zoom.vkZoomIn)).c_str(), ImVec2(124.0f, 0.0f))) rebindTarget_ = RebindTarget::ZoomIn;
        ImGui::SameLine();
        if (ImGui::Button(("Zoom Out: " + input::VkToDisplayName(prof.zoom.vkZoomOut)).c_str(), ImVec2(124.0f, 0.0f))) rebindTarget_ = RebindTarget::ZoomOut;
        ImGui::SliderFloat("Pinch Span", &prof.zoom.span, 0.05f, 0.35f, "%.2f");
    } else {
        // Default inspector when nothing specific or Aim/Fire is selected: BlueStacks Mouse Sensitivity + Fire Keo Tam!
        ImGui::Checkbox("Enable Aim Pan", &prof.mouseLook.enabled);
        ImGui::SameLine();
        ImGui::Checkbox("Enable Fire Drag", &prof.fireDrag.enabled);
        if (ImGui::Button(("Aim Lock Key [" + input::VkToDisplayName(prof.vkToggleMouseLock) + "]").c_str(), ImVec2(-1.0f, 0.0f))) {
            rebindTarget_ = RebindTarget::MouseLockToggle;
        }
        if (ImGui::Button(("Fire Key [" + input::VkToDisplayName(prof.fireDrag.vkFire) + "]").c_str(), ImVec2(-1.0f, 0.0f))) {
            rebindTarget_ = RebindTarget::FireButton;
        }
        RenderMouseTuningControls(prof, "ControlsEditor", true);
    }

    if (!statusBanner_.empty()) {
        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "%s", statusBanner_.c_str());
    }
}

void OverlayUI::DrawKeymapOverlay(app::AppController& app, const ViewportRect& vp, bool editMode) {
    if (vp.width <= 1.0f || vp.height <= 1.0f) return;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto& profile = app.Keymap().MutableProfile();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float op = editMode ? 1.0f : overlayOpacity_;

    auto toScreen = [&](float nx, float ny) -> ImVec2 {
        return ImVec2(vp.x + nx * vp.width, vp.y + ny * vp.height);
    };

    if (editMode) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            dragTargetType_ = kDragNone;
            dragTargetIndex_ = -1;
            bool handledDelete = false;

            // Check Tap/Burst X delete buttons first
            for (int i = static_cast<int>(profile.tapButtons.size()) - 1; i >= 0; --i) {
                const auto& tb = profile.tapButtons[static_cast<size_t>(i)];
                const ImVec2 c = toScreen(tb.x, tb.y);
                const float hw = KeyBadgeHalfWidth(input::VkToDisplayName(tb.vk).c_str(), 15.5f);
                const ImVec2 xPt = SmallCloseBadgeCenter(c, hw, 15.5f);
                if (HitTestCircle(mouse, xPt, 8.0f)) {
                    profile.tapButtons.erase(profile.tapButtons.begin() + i);
                    selectedKind_ = SelectionKind::None;
                    selectedIndex_ = -1;
                    handledDelete = true;
                    break;
                }
            }
            if (!handledDelete) {
                for (int i = static_cast<int>(profile.swipeControls.size()) - 1; i >= 0; --i) {
                    const auto& sw = profile.swipeControls[static_cast<size_t>(i)];
                    const ImVec2 c = toScreen(sw.startX, sw.startY);
                    const float hw = KeyBadgeHalfWidth(input::VkToDisplayName(sw.vk).c_str(), 15.0f);
                    const ImVec2 xPt = SmallCloseBadgeCenter(c, hw, 15.0f);
                    if (HitTestCircle(mouse, xPt, 8.0f)) {
                        profile.swipeControls.erase(profile.swipeControls.begin() + i);
                        selectedKind_ = SelectionKind::None;
                        selectedIndex_ = -1;
                        handledDelete = true;
                        break;
                    }
                }
            }

            if (!handledDelete) {
                float exclRxScale = 1.0f, exclRyScale = 1.0f;
                GetViewportExclusionScale(vp, exclRxScale, exclRyScale);

                // Check selected Fire / Tap hitbox perimeter resize handles first in Edit Mode F2
                if (selectedKind_ == SelectionKind::Fire && profile.fireDrag.enabled) {
                    const ImVec2 fc = toScreen(profile.fireDrag.x, profile.fireDrag.y);
                    const float rxPx = (profile.fireDrag.hitRadius + profile.mouseLook.hudSafetyMargin) * exclRxScale * vp.width;
                    if (HitTestCircle(mouse, ImVec2(fc.x - rxPx, fc.y), 11.0f)) {
                        dragTargetType_ = kDragFireRadius;
                    }
                } else if (selectedKind_ == SelectionKind::TapButton &&
                           selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(profile.tapButtons.size())) {
                    const auto& stb = profile.tapButtons[static_cast<size_t>(selectedIndex_)];
                    const ImVec2 tc = toScreen(stb.x, stb.y);
                    const float rxPx = (stb.hitRadius + profile.mouseLook.hudSafetyMargin) * exclRxScale * vp.width;
                    if (HitTestCircle(mouse, ImVec2(tc.x + rxPx, tc.y), 11.0f)) {
                        dragTargetType_ = kDragTapRadius;
                        dragTargetIndex_ = selectedIndex_;
                    }
                }

                // D-pad resize handle on right perimeter
                if (dragTargetType_ == kDragNone && profile.wasd.enabled) {
                    const ImVec2 c = toScreen(profile.wasd.centerX, profile.wasd.centerY);
                    const float rx = profile.wasd.radiusX * vp.width;
                    if (HitTestCircle(mouse, ImVec2(c.x + rx, c.y), 11.0f)) {
                        dragTargetType_ = kDragWasdRadius;
                        selectedKind_ = SelectionKind::Wasd;
                    } else if (HitTestCircle(mouse, c, (std::max)(26.0f, rx))) {
                        dragTargetType_ = kDragWasd;
                        selectedKind_ = SelectionKind::Wasd;
                    }
                }
                if (dragTargetType_ == kDragNone && profile.mouseLook.enabled &&
                    HitTestCircle(mouse, toScreen(profile.mouseLook.anchorX, profile.mouseLook.anchorY), 24.0f)) {
                    dragTargetType_ = kDragLook;
                    selectedKind_ = SelectionKind::AimLook;
                }
                if (dragTargetType_ == kDragNone && profile.fireDrag.enabled &&
                    HitTestCircle(mouse, toScreen(profile.fireDrag.x, profile.fireDrag.y), 22.0f)) {
                    dragTargetType_ = kDragFire;
                    selectedKind_ = SelectionKind::Fire;
                }
                if (dragTargetType_ == kDragNone && profile.freeLook.enabled &&
                    HitTestCircle(mouse, toScreen(profile.freeLook.anchorX, profile.freeLook.anchorY), 20.0f)) {
                    dragTargetType_ = kDragFreeLook;
                    selectedKind_ = SelectionKind::FreeLook;
                }
                if (dragTargetType_ == kDragNone && profile.zoom.enabled &&
                    HitTestCircle(mouse, toScreen(profile.zoom.centerX, profile.zoom.centerY), 22.0f)) {
                    dragTargetType_ = kDragZoom;
                    selectedKind_ = SelectionKind::Zoom;
                }
                if (dragTargetType_ == kDragNone) {
                    for (int i = 0; i < static_cast<int>(profile.swipeControls.size()); ++i) {
                        const auto& sw = profile.swipeControls[static_cast<size_t>(i)];
                        if (HitTestCircle(mouse, toScreen(sw.endX, sw.endY), 16.0f)) {
                            dragTargetType_ = kDragSwipeEnd;
                            dragTargetIndex_ = i;
                            selectedKind_ = SelectionKind::SwipeControl;
                            selectedIndex_ = i;
                            break;
                        }
                        if (HitTestCircle(mouse, toScreen(sw.startX, sw.startY), 18.0f)) {
                            dragTargetType_ = kDragSwipeStart;
                            dragTargetIndex_ = i;
                            selectedKind_ = SelectionKind::SwipeControl;
                            selectedIndex_ = i;
                            break;
                        }
                    }
                }
                if (dragTargetType_ == kDragNone) {
                    for (int i = 0; i < static_cast<int>(profile.tapButtons.size()); ++i) {
                        const auto& tb = profile.tapButtons[static_cast<size_t>(i)];
                        if (HitTestCircle(mouse, toScreen(tb.x, tb.y), 18.0f)) {
                            dragTargetType_ = kDragTap;
                            dragTargetIndex_ = i;
                            selectedKind_ = SelectionKind::TapButton;
                            selectedIndex_ = i;
                            // Clicking a badge arms immediate key rebind if it wasn't dragged!
                            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                rebindTarget_ = RebindTarget::TapButton;
                                rebindIndex_ = i;
                            }
                            break;
                        }
                    }
                }
            }
        }

        if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && dragTargetType_ != kDragNone) {
            const float nx = Clamp01((mouse.x - vp.x) / vp.width);
            const float ny = Clamp01((mouse.y - vp.y) / vp.height);
            switch (dragTargetType_) {
                case kDragWasd:
                    profile.wasd.centerX = nx;
                    profile.wasd.centerY = ny;
                    break;
                case kDragWasdRadius: {
                    const float rx = (std::max)(0.035f, (std::min)(0.20f, std::fabs(nx - profile.wasd.centerX)));
                    profile.wasd.radiusX = rx;
                    profile.wasd.radiusY = rx * (vp.width / vp.height);
                    break;
                }
                case kDragLook:
                    profile.mouseLook.anchorX = nx;
                    profile.mouseLook.anchorY = ny;
                    break;
                case kDragFire:
                    profile.fireDrag.x = nx;
                    profile.fireDrag.y = ny;
                    break;
                case kDragFireRadius: {
                    float exclRxScale = 1.0f, exclRyScale = 1.0f;
                    GetViewportExclusionScale(vp, exclRxScale, exclRyScale);
                    const float dxNorm = std::fabs(nx - profile.fireDrag.x) / exclRxScale;
                    const float dyNorm = std::fabs(ny - profile.fireDrag.y) / exclRyScale;
                    const float rTotal = std::hypot(dxNorm, dyNorm);
                    profile.fireDrag.hitRadius = (std::max)(0.030f, (std::min)(0.160f, rTotal - profile.mouseLook.hudSafetyMargin));
                    break;
                }
                case kDragTapRadius:
                    if (dragTargetIndex_ >= 0 && dragTargetIndex_ < static_cast<int>(profile.tapButtons.size())) {
                        auto& tb = profile.tapButtons[static_cast<size_t>(dragTargetIndex_)];
                        float exclRxScale = 1.0f, exclRyScale = 1.0f;
                        GetViewportExclusionScale(vp, exclRxScale, exclRyScale);
                        const float dxNorm = std::fabs(nx - tb.x) / exclRxScale;
                        const float dyNorm = std::fabs(ny - tb.y) / exclRyScale;
                        const float rTotal = std::hypot(dxNorm, dyNorm);
                        tb.hitRadius = (std::max)(0.020f, (std::min)(0.140f, rTotal - profile.mouseLook.hudSafetyMargin));
                    }
                    break;
                case kDragFreeLook:
                    profile.freeLook.anchorX = nx;
                    profile.freeLook.anchorY = ny;
                    break;
                case kDragZoom:
                    profile.zoom.centerX = nx;
                    profile.zoom.centerY = ny;
                    break;
                case kDragTap:
                    if (dragTargetIndex_ >= 0 && dragTargetIndex_ < static_cast<int>(profile.tapButtons.size())) {
                        profile.tapButtons[static_cast<size_t>(dragTargetIndex_)].x = nx;
                        profile.tapButtons[static_cast<size_t>(dragTargetIndex_)].y = ny;
                    }
                    break;
                case kDragSwipeStart:
                    if (dragTargetIndex_ >= 0 && dragTargetIndex_ < static_cast<int>(profile.swipeControls.size())) {
                        profile.swipeControls[static_cast<size_t>(dragTargetIndex_)].startX = nx;
                        profile.swipeControls[static_cast<size_t>(dragTargetIndex_)].startY = ny;
                    }
                    break;
                case kDragSwipeEnd:
                    if (dragTargetIndex_ >= 0 && dragTargetIndex_ < static_cast<int>(profile.swipeControls.size())) {
                        profile.swipeControls[static_cast<size_t>(dragTargetIndex_)].endX = nx;
                        profile.swipeControls[static_cast<size_t>(dragTargetIndex_)].endY = ny;
                    }
                    break;
                default:
                    break;
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            dragTargetType_ = kDragNone;
            dragTargetIndex_ = -1;
        }
    }

    if (showOnScreenControls_ || editMode) {
        // 0) Safe Look Runway + HUD Exclusion SDF calibration rings in Edit Mode F2
        if (editMode && showHudExclusionRings_ && profile.mouseLook.enabled && profile.mouseLook.hudExclusionEnabled) {
            float exclRxScale = 1.0f, exclRyScale = 1.0f;
            GetViewportExclusionScale(vp, exclRxScale, exclRyScale);

            const float fireClearX = (profile.fireDrag.enabled && profile.fireDrag.x >= 0.45f)
                                         ? (profile.fireDrag.x - (std::max)(0.09f, profile.fireDrag.hitRadius + profile.mouseLook.hudSafetyMargin))
                                         : 0.96f;
            const float rwMinX = (std::max)(0.55f, profile.mouseLook.safeRunwayMinX);
            const float rwMaxX = (std::max)(rwMinX + 0.04f, (std::min)(profile.mouseLook.safeRunwayMaxX, fireClearX));
            const ImVec2 rwTl = toScreen(rwMinX, 0.045f);
            const ImVec2 rwBr = toScreen(rwMaxX, 0.88f);
            dl->AddRectFilled(rwTl, rwBr, IM_COL32(46, 210, 125, 22), 6.0f);
            dl->AddRect(rwTl, rwBr, IM_COL32(72, 230, 145, 130), 6.0f, 0, 1.3f);
            dl->AddText(ImVec2(rwTl.x + 6.0f, rwTl.y + 4.0f), IM_COL32(115, 245, 170, 200), "SAFE LOOK RUNWAY");

            if (profile.wasd.enabled) {
                const ImVec2 wc = toScreen(profile.wasd.centerX, profile.wasd.centerY);
                const float rxPx = ((std::max)(profile.wasd.radiusX, 0.06f) + profile.mouseLook.hudSafetyMargin * exclRxScale + 0.04f) * vp.width;
                const float ryPx = ((std::max)(profile.wasd.radiusY, 0.10f) + profile.mouseLook.hudSafetyMargin * exclRyScale + 0.06f) * vp.height;
                DrawExclusionEllipse(dl, wc, rxPx, ryPx, IM_COL32(235, 95, 75, 22), IM_COL32(245, 115, 90, 110), 1.1f);
            }
            if (profile.fireDrag.enabled) {
                const ImVec2 fc = toScreen(profile.fireDrag.x, profile.fireDrag.y);
                const float rxPx = (profile.fireDrag.hitRadius + profile.mouseLook.hudSafetyMargin) * exclRxScale * vp.width;
                const float ryPx = (profile.fireDrag.hitRadius + profile.mouseLook.hudSafetyMargin) * exclRyScale * vp.height;
                const bool fireSel = (selectedKind_ == SelectionKind::Fire);
                DrawExclusionEllipse(dl, fc, rxPx, ryPx,
                                     IM_COL32(255, 75, 68, fireSel ? 46 : 26),
                                     IM_COL32(255, 95, 85, fireSel ? 235 : 155),
                                     fireSel ? 2.0f : 1.3f);
                if (fireSel) {
                    dl->AddCircleFilled(ImVec2(fc.x - rxPx, fc.y), 5.5f, IM_COL32(255, 205, 70, 255), 14);
                }
            }
            for (int i = 0; i < static_cast<int>(profile.tapButtons.size()); ++i) {
                const auto& tb = profile.tapButtons[static_cast<size_t>(i)];
                const ImVec2 tc = toScreen(tb.x, tb.y);
                const float rxPx = (tb.hitRadius + profile.mouseLook.hudSafetyMargin) * exclRxScale * vp.width;
                const float ryPx = (tb.hitRadius + profile.mouseLook.hudSafetyMargin) * exclRyScale * vp.height;
                const bool tbSel = (selectedKind_ == SelectionKind::TapButton && selectedIndex_ == i);
                DrawExclusionEllipse(dl, tc, rxPx, ryPx,
                                     IM_COL32(255, 165, 70, tbSel ? 44 : 20),
                                     IM_COL32(255, 175, 80, tbSel ? 235 : 120),
                                     tbSel ? 1.8f : 1.1f);
                if (tbSel) {
                    dl->AddCircleFilled(ImVec2(tc.x + rxPx, tc.y), 5.5f, IM_COL32(255, 205, 70, 255), 14);
                }
            }
        }

        // 1) BlueStacks-style D-pad ring with W/A/S/D direction caps
        if (profile.wasd.enabled) {
            const ImVec2 c = toScreen(profile.wasd.centerX, profile.wasd.centerY);
            const float r = profile.wasd.radiusX * vp.width;
            const bool wasdOn = app.Keymap().IsWasdActive();
            const bool sel = editMode && selectedKind_ == SelectionKind::Wasd;
            dl->AddCircleFilled(c, r, ApplyAlpha(wasdOn ? IM_COL32(46, 204, 113, 85) : IM_COL32(25, 32, 46, 105), op), 36);
            dl->AddCircle(c, r, ApplyAlpha(sel ? IM_COL32(255, 92, 68, 255) : (wasdOn ? IM_COL32(80, 240, 150, 245) : IM_COL32(195, 208, 230, 195)), op), 36, sel ? 2.2f : 1.5f);

            const float capR = (std::max)(11.0f, r * 0.28f);
            const float capOff = r * 0.56f;
            DrawKeycapBadge(dl, ImVec2(c.x, c.y - capOff), input::VkToDisplayName(profile.wasd.vkUp).c_str(), capR, false, wasdOn, rebindTarget_ == RebindTarget::WasdUp, op);
            DrawKeycapBadge(dl, ImVec2(c.x, c.y + capOff), input::VkToDisplayName(profile.wasd.vkDown).c_str(), capR, false, wasdOn, rebindTarget_ == RebindTarget::WasdDown, op);
            DrawKeycapBadge(dl, ImVec2(c.x - capOff, c.y), input::VkToDisplayName(profile.wasd.vkLeft).c_str(), capR, false, wasdOn, rebindTarget_ == RebindTarget::WasdLeft, op);
            DrawKeycapBadge(dl, ImVec2(c.x + capOff, c.y), input::VkToDisplayName(profile.wasd.vkRight).c_str(), capR, false, wasdOn, rebindTarget_ == RebindTarget::WasdRight, op);
            if (editMode) {
                dl->AddCircleFilled(ImVec2(c.x + r, c.y), 5.0f, IM_COL32(255, 205, 70, 255), 12);
            }
        }

        // 2) Aim, Pan & Shoot crosshair + reset ring (hidden during active Aim Lock so targets stay unobstructed)
        if (profile.mouseLook.enabled && (editMode || !app.Keymap().IsMouseLocked())) {
            const ImVec2 c = toScreen(profile.mouseLook.anchorX, profile.mouseLook.anchorY);
            const float r = profile.mouseLook.maxRadius * vp.height;
            const bool sel = editMode && selectedKind_ == SelectionKind::AimLook;
            dl->AddCircle(c, r, ApplyAlpha(IM_COL32(255, 198, 66, editMode ? 170 : 65), op), 44, 1.3f);
            dl->AddLine(ImVec2(c.x - 16.0f, c.y), ImVec2(c.x + 16.0f, c.y), ApplyAlpha(IM_COL32(255, 210, 90, 210), op), 1.4f);
            dl->AddLine(ImVec2(c.x, c.y - 16.0f), ImVec2(c.x, c.y + 16.0f), ApplyAlpha(IM_COL32(255, 210, 90, 210), op), 1.4f);
            const std::string aimKey = input::VkToDisplayName(profile.vkToggleMouseLock);
            DrawKeycapBadge(dl, c, aimKey.c_str(), 15.0f, sel, app.Keymap().IsMouseLocked(),
                            rebindTarget_ == RebindTarget::MouseLockToggle, op,
                            IM_COL32(55, 42, 16, 225), IM_COL32(255, 198, 66, 235));
            if (editMode) {
                char sensTag[40]{};
                std::snprintf(sensTag, sizeof(sensTag), "X %.2f  Y %.2f",
                              input::KeymapEngine::ToBlueStacksSens(profile.mouseLook.sensX),
                              input::KeymapEngine::ToBlueStacksSens(profile.mouseLook.sensY));
                const ImVec2 stSz = ImGui::CalcTextSize(sensTag);
                dl->AddText(ImVec2(c.x - stSz.x * 0.5f, c.y + 18.0f), IM_COL32(255, 220, 120, 240), sensTag);
            }
        }

        // 3) Fire + Keo tam badge
        if (profile.fireDrag.enabled) {
            const ImVec2 c = toScreen(profile.fireDrag.x, profile.fireDrag.y);
            const bool sel = editMode && selectedKind_ == SelectionKind::Fire;
            const bool fireOn = app.Keymap().IsFireActive();
            DrawKeycapBadge(dl, c, "FIRE", 19.0f, sel, fireOn, rebindTarget_ == RebindTarget::FireButton, op,
                            IM_COL32(150, 32, 32, 210), IM_COL32(255, 105, 95, 240));
        }

        // 4) Free Look badge
        if (profile.freeLook.enabled) {
            const ImVec2 c = toScreen(profile.freeLook.anchorX, profile.freeLook.anchorY);
            const bool sel = editMode && selectedKind_ == SelectionKind::FreeLook;
            DrawKeycapBadge(dl, c, input::VkToDisplayName(profile.freeLook.vkHold).c_str(), 15.0f,
                            sel, app.Keymap().IsFreeLookActive(), rebindTarget_ == RebindTarget::FreeLookHold, op,
                            IM_COL32(36, 48, 72, 225), IM_COL32(150, 210, 255, 230));
        }

        // 5) Zoom control
        if (profile.zoom.enabled) {
            const ImVec2 c = toScreen(profile.zoom.centerX, profile.zoom.centerY);
            const float dx = profile.zoom.span * vp.width;
            const bool sel = editMode && selectedKind_ == SelectionKind::Zoom;
            dl->AddLine(ImVec2(c.x - dx, c.y), ImVec2(c.x + dx, c.y), ApplyAlpha(IM_COL32(150, 210, 255, 175), op), 1.5f);
            DrawKeycapBadge(dl, ImVec2(c.x - dx, c.y), input::VkToDisplayName(profile.zoom.vkZoomOut).c_str(), 12.0f, sel, false, rebindTarget_ == RebindTarget::ZoomOut, op);
            DrawKeycapBadge(dl, ImVec2(c.x + dx, c.y), input::VkToDisplayName(profile.zoom.vkZoomIn).c_str(), 12.0f, sel, false, rebindTarget_ == RebindTarget::ZoomIn, op);
        }

        // 6) Swipe controls (directional vector arrow + keycap)
        for (int i = 0; i < static_cast<int>(profile.swipeControls.size()); ++i) {
            const auto& sw = profile.swipeControls[static_cast<size_t>(i)];
            const ImVec2 p0 = toScreen(sw.startX, sw.startY);
            const ImVec2 p1 = toScreen(sw.endX, sw.endY);
            const bool sel = editMode && selectedKind_ == SelectionKind::SwipeControl && selectedIndex_ == i;
            dl->AddLine(p0, p1, ApplyAlpha(sel ? IM_COL32(255, 120, 80, 255) : IM_COL32(115, 210, 255, 210), op), 2.2f);
            dl->AddCircleFilled(p1, 7.0f, ApplyAlpha(IM_COL32(115, 210, 255, 225), op), 16);
            DrawKeycapBadge(dl, p0, input::VkToDisplayName(sw.vk).c_str(), 15.0f, sel, app.Keymap().IsTapVkActive(sw.vk),
                            rebindTarget_ == RebindTarget::SwipeControl && rebindIndex_ == i, op);
            if (editMode) {
                DrawSmallCloseBadge(dl, p0, KeyBadgeHalfWidth(input::VkToDisplayName(sw.vk).c_str(), 15.0f), 15.0f, mouse);
            }
        }

        // 7) Tap / Repeated Tap badges
        for (int i = 0; i < static_cast<int>(profile.tapButtons.size()); ++i) {
            const auto& tb = profile.tapButtons[static_cast<size_t>(i)];
            const ImVec2 c = toScreen(tb.x, tb.y);
            const bool sel = editMode && selectedKind_ == SelectionKind::TapButton && selectedIndex_ == i;
            const bool active = app.Keymap().IsTapVkActive(tb.vk);
            const bool rebind = (rebindTarget_ == RebindTarget::TapButton && rebindIndex_ == i);
            const std::string label = input::VkToDisplayName(tb.vk);
            DrawKeycapBadge(dl, c, label.c_str(), 15.5f, sel, active, rebind, op,
                            tb.repeated ? IM_COL32(55, 34, 72, 225) : IM_COL32(28, 34, 46, 225),
                            tb.repeated ? IM_COL32(205, 130, 255, 235) : IM_COL32(115, 195, 255, 220));
            const float hw = KeyBadgeHalfWidth(label.c_str(), 15.5f);
            if (tb.repeated) {
                dl->AddCircleFilled(ImVec2(c.x - hw + 5.0f, c.y - 10.0f), 3.5f, IM_COL32(220, 140, 255, 255), 10);
            }
            if (editMode) {
                DrawSmallCloseBadge(dl, c, hw, 15.5f, mouse);
                if (sel) {
                    char coordTxt[32]{};
                    std::snprintf(coordTxt, sizeof(coordTxt), "%.2f, %.2f", tb.x, tb.y);
                    dl->AddText(ImVec2(c.x - 24.0f, c.y + 18.0f), IM_COL32(255, 230, 150, 240), coordTxt);
                }
            }
        }
    }

    // 8) Visual direct-touch indicator (green = PC pointer, cyan crosshair = WDA Ack touch on iOS)
    const double age = ImGui::GetTime() - lastTouchTimestamp_;
    if (lastTouchX_ >= 0.0f && lastTouchY_ >= 0.0f && age >= 0.0 && age < 0.7) {
        const float alpha = static_cast<float>(1.0 - age / 0.7);
        const ImVec2 p = toScreen(lastTouchX_, lastTouchY_);
        dl->AddCircle(p, 11.0f + static_cast<float>(age) * 14.0f,
                      IM_COL32(75, 245, 140, static_cast<int>(alpha * 230.0f)), 24, 2.0f);
        dl->AddCircleFilled(p, 3.0f, IM_COL32(75, 245, 140, static_cast<int>(alpha * 255.0f)), 12);
    }
    if (showWdaCrosshair_) {
        const auto stats = app.GetStats();
        if (stats.hasWdaAck) {
            const ImVec2 ap = toScreen(stats.wdaAckNormX, stats.wdaAckNormY);
            dl->AddCircle(ap, 6.5f, IM_COL32(45, 225, 255, 215), 20, 1.4f);
            dl->AddLine(ImVec2(ap.x - 9.0f, ap.y), ImVec2(ap.x + 9.0f, ap.y), IM_COL32(45, 225, 255, 185), 1.0f);
            dl->AddLine(ImVec2(ap.x, ap.y - 9.0f), ImVec2(ap.x, ap.y + 9.0f), IM_COL32(45, 225, 255, 185), 1.0f);
        }
    }
}

} // namespace pcm::ui
