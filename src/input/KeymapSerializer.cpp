#include "KeymapSerializer.h"

#include <nlohmann/json.hpp>
#include <fstream>

namespace pcm::input {

using nlohmann::json;

bool SaveProfileJson(const std::string& path, const KeymapProfile& profile, std::string& outError) {
    try {
        json j;
        j["profileName"] = profile.profileName;
        j["vkToggleMouseLock"] = profile.vkToggleMouseLock;
        j["vkToggleEditMode"] = profile.vkToggleEditMode;

        j["wasd"] = {
            {"enabled", profile.wasd.enabled},
            {"centerX", profile.wasd.centerX},
            {"centerY", profile.wasd.centerY},
            {"radiusX", profile.wasd.radiusX},
            {"radiusY", profile.wasd.radiusY},
            {"vkUp", profile.wasd.vkUp},
            {"vkDown", profile.wasd.vkDown},
            {"vkLeft", profile.wasd.vkLeft},
            {"vkRight", profile.wasd.vkRight},
        };

        j["mouseLook"] = {
            {"enabled", profile.mouseLook.enabled},
            {"anchorX", profile.mouseLook.anchorX},
            {"anchorY", profile.mouseLook.anchorY},
            {"maxRadius", profile.mouseLook.maxRadius},
            {"sensX", profile.mouseLook.sensX},
            {"sensY", profile.mouseLook.sensY},
            {"mouseDpi", profile.mouseLook.mouseDpi},
            {"mousePollingRateHz", profile.mouseLook.mousePollingRateHz},
            {"aimSmoothing", profile.mouseLook.aimSmoothing},
            {"linearizeFreeFireAccel", profile.mouseLook.linearizeFreeFireAccel},
            {"k7xdResistanceRatio", profile.mouseLook.k7xdResistanceRatio},
            {"keepIdleLookDown", profile.mouseLook.keepIdleLookDown},
            {"hudExclusionEnabled", profile.mouseLook.hudExclusionEnabled},
            {"safeRunwayMinX", profile.mouseLook.safeRunwayMinX},
            {"safeRunwayMaxX", profile.mouseLook.safeRunwayMaxX},
            {"hudSafetyMargin", profile.mouseLook.hudSafetyMargin},
            {"touchSlopPrestepPt", profile.mouseLook.touchSlopPrestepPt},
            {"centerCrosshair", profile.mouseLook.centerCrosshair},
            {"crosshairSize", profile.mouseLook.crosshairSize},
        };

        j["fireDrag"] = {
            {"enabled", profile.fireDrag.enabled},
            {"x", profile.fireDrag.x},
            {"y", profile.fireDrag.y},
            {"hitRadius", profile.fireDrag.hitRadius},
            {"vkFire", profile.fireDrag.vkFire},
            {"dragSensX", profile.fireDrag.dragSensX},
            {"dragSensY", profile.fireDrag.dragSensY},
            {"autoDragUpPerSec", profile.fireDrag.autoDragUpPerSec},
            {"minY", profile.fireDrag.minY},
            {"maxY", profile.fireDrag.maxY},
            {"keepLookActiveOnFire", profile.fireDrag.keepLookActiveOnFire},
            {"hybridFireDrag", profile.fireDrag.hybridFireDrag},
            {"syncDragSensWithLook", profile.fireDrag.syncDragSensWithLook},
            {"dragSensYScale", profile.fireDrag.dragSensYScale},
        };

        j["freeLook"] = {
            {"enabled", profile.freeLook.enabled},
            {"vkHold", profile.freeLook.vkHold},
            {"anchorX", profile.freeLook.anchorX},
            {"anchorY", profile.freeLook.anchorY},
            {"maxRadius", profile.freeLook.maxRadius},
            {"sensX", profile.freeLook.sensX},
            {"sensY", profile.freeLook.sensY},
        };

        j["zoom"] = {
            {"enabled", profile.zoom.enabled},
            {"vkZoomIn", profile.zoom.vkZoomIn},
            {"vkZoomOut", profile.zoom.vkZoomOut},
            {"centerX", profile.zoom.centerX},
            {"centerY", profile.zoom.centerY},
            {"span", profile.zoom.span},
        };

        json taps = json::array();
        for (const auto& btn : profile.tapButtons) {
            taps.push_back({
                {"name", btn.name},
                {"vk", btn.vk},
                {"x", btn.x},
                {"y", btn.y},
                {"hitRadius", btn.hitRadius},
                {"repeated", btn.repeated},
                {"repeatRateHz", btn.repeatRateHz},
            });
        }
        j["tapButtons"] = taps;

        json swipes = json::array();
        for (const auto& sw : profile.swipeControls) {
            swipes.push_back({
                {"name", sw.name},
                {"vk", sw.vk},
                {"startX", sw.startX},
                {"startY", sw.startY},
                {"endX", sw.endX},
                {"endY", sw.endY},
            });
        }
        j["swipeControls"] = swipes;

        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            outError = "Cannot open file for writing: " + path;
            return false;
        }
        ofs << j.dump(2);
        return true;
    } catch (const std::exception& ex) {
        outError = ex.what();
        return false;
    }
}

bool LoadProfileJson(const std::string& path, KeymapProfile& outProfile, std::string& outError) {
    try {
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) {
            outError = "Cannot open profile file: " + path;
            return false;
        }
        json j = json::parse(ifs);

        KeymapProfile p;
        p.profileName = j.value("profileName", p.profileName);
        p.vkToggleMouseLock = j.value("vkToggleMouseLock", p.vkToggleMouseLock);
        p.vkToggleEditMode = j.value("vkToggleEditMode", p.vkToggleEditMode);

        if (j.contains("wasd")) {
            const auto& w = j["wasd"];
            p.wasd.enabled = w.value("enabled", p.wasd.enabled);
            p.wasd.centerX = w.value("centerX", p.wasd.centerX);
            p.wasd.centerY = w.value("centerY", p.wasd.centerY);
            p.wasd.radiusX = w.value("radiusX", p.wasd.radiusX);
            p.wasd.radiusY = w.value("radiusY", p.wasd.radiusY);
            p.wasd.vkUp = w.value("vkUp", p.wasd.vkUp);
            p.wasd.vkDown = w.value("vkDown", p.wasd.vkDown);
            p.wasd.vkLeft = w.value("vkLeft", p.wasd.vkLeft);
            p.wasd.vkRight = w.value("vkRight", p.wasd.vkRight);
        }
        if (j.contains("mouseLook")) {
            const auto& m = j["mouseLook"];
            p.mouseLook.enabled = m.value("enabled", p.mouseLook.enabled);
            p.mouseLook.anchorX = m.value("anchorX", p.mouseLook.anchorX);
            p.mouseLook.anchorY = m.value("anchorY", p.mouseLook.anchorY);
            p.mouseLook.maxRadius = m.value("maxRadius", p.mouseLook.maxRadius);
            p.mouseLook.sensX = m.value("sensX", p.mouseLook.sensX);
            p.mouseLook.sensY = m.value("sensY", p.mouseLook.sensY);
            p.mouseLook.mouseDpi = m.value("mouseDpi", p.mouseLook.mouseDpi);
            p.mouseLook.mousePollingRateHz = m.value("mousePollingRateHz", p.mouseLook.mousePollingRateHz);
            p.mouseLook.aimSmoothing = m.value("aimSmoothing", p.mouseLook.aimSmoothing);
            p.mouseLook.linearizeFreeFireAccel = m.value("linearizeFreeFireAccel", p.mouseLook.linearizeFreeFireAccel);
            p.mouseLook.k7xdResistanceRatio = m.value("k7xdResistanceRatio", p.mouseLook.k7xdResistanceRatio);
            p.mouseLook.keepIdleLookDown = m.value("keepIdleLookDown", p.mouseLook.keepIdleLookDown);
            p.mouseLook.hudExclusionEnabled = m.value("hudExclusionEnabled", p.mouseLook.hudExclusionEnabled);
            p.mouseLook.safeRunwayMinX = (std::max)(0.55f, m.value("safeRunwayMinX", p.mouseLook.safeRunwayMinX));
            p.mouseLook.safeRunwayMaxX = m.value("safeRunwayMaxX", p.mouseLook.safeRunwayMaxX);
            p.mouseLook.hudSafetyMargin = m.value("hudSafetyMargin", p.mouseLook.hudSafetyMargin);
            p.mouseLook.touchSlopPrestepPt = m.value("touchSlopPrestepPt", p.mouseLook.touchSlopPrestepPt);
            p.mouseLook.centerCrosshair = m.value("centerCrosshair", p.mouseLook.centerCrosshair);
            p.mouseLook.crosshairSize = m.value("crosshairSize", p.mouseLook.crosshairSize);
        }
        if (j.contains("fireDrag")) {
            const auto& f = j["fireDrag"];
            p.fireDrag.enabled = f.value("enabled", p.fireDrag.enabled);
            p.fireDrag.x = f.value("x", p.fireDrag.x);
            p.fireDrag.y = f.value("y", p.fireDrag.y);
            p.fireDrag.hitRadius = f.value("hitRadius", p.fireDrag.hitRadius);
            p.fireDrag.vkFire = f.value("vkFire", p.fireDrag.vkFire);
            p.fireDrag.dragSensX = f.value("dragSensX", p.fireDrag.dragSensX);
            p.fireDrag.dragSensY = f.value("dragSensY", p.fireDrag.dragSensY);
            p.fireDrag.autoDragUpPerSec = f.value("autoDragUpPerSec", p.fireDrag.autoDragUpPerSec);
            p.fireDrag.minY = f.value("minY", p.fireDrag.minY);
            p.fireDrag.maxY = f.value("maxY", p.fireDrag.maxY);
            p.fireDrag.keepLookActiveOnFire = f.value("keepLookActiveOnFire", p.fireDrag.keepLookActiveOnFire);
            p.fireDrag.hybridFireDrag = f.value("hybridFireDrag", p.fireDrag.hybridFireDrag);
            p.fireDrag.syncDragSensWithLook = f.value("syncDragSensWithLook", p.fireDrag.syncDragSensWithLook);
            p.fireDrag.dragSensYScale = f.value("dragSensYScale", p.fireDrag.dragSensYScale);
        }
        if (j.contains("freeLook")) {
            const auto& fl = j["freeLook"];
            p.freeLook.enabled = fl.value("enabled", p.freeLook.enabled);
            p.freeLook.vkHold = fl.value("vkHold", p.freeLook.vkHold);
            p.freeLook.anchorX = fl.value("anchorX", p.freeLook.anchorX);
            p.freeLook.anchorY = fl.value("anchorY", p.freeLook.anchorY);
            p.freeLook.maxRadius = fl.value("maxRadius", p.freeLook.maxRadius);
            p.freeLook.sensX = fl.value("sensX", p.freeLook.sensX);
            p.freeLook.sensY = fl.value("sensY", p.freeLook.sensY);
        }
        if (j.contains("zoom")) {
            const auto& z = j["zoom"];
            p.zoom.enabled = z.value("enabled", p.zoom.enabled);
            p.zoom.vkZoomIn = z.value("vkZoomIn", p.zoom.vkZoomIn);
            p.zoom.vkZoomOut = z.value("vkZoomOut", p.zoom.vkZoomOut);
            p.zoom.centerX = z.value("centerX", p.zoom.centerX);
            p.zoom.centerY = z.value("centerY", p.zoom.centerY);
            p.zoom.span = z.value("span", p.zoom.span);
        }
        if (j.contains("tapButtons") && j["tapButtons"].is_array()) {
            for (const auto& tb : j["tapButtons"]) {
                TapButton btn;
                btn.name = tb.value("name", std::string("Key"));
                btn.vk = tb.value("vk", 0u);
                btn.x = tb.value("x", 0.5f);
                btn.y = tb.value("y", 0.5f);
                btn.hitRadius = tb.value("hitRadius", btn.hitRadius);
                btn.repeated = tb.value("repeated", false);
                btn.repeatRateHz = tb.value("repeatRateHz", 8.0f);
                p.tapButtons.push_back(std::move(btn));
            }
        }
        if (j.contains("swipeControls") && j["swipeControls"].is_array()) {
            for (const auto& sw : j["swipeControls"]) {
                SwipeControl c;
                c.name = sw.value("name", std::string("Swipe"));
                c.vk = sw.value("vk", 0u);
                c.startX = sw.value("startX", 0.5f);
                c.startY = sw.value("startY", 0.65f);
                c.endX = sw.value("endX", 0.5f);
                c.endY = sw.value("endY", 0.35f);
                p.swipeControls.push_back(std::move(c));
            }
        }

        outProfile = std::move(p);
        return true;
    } catch (const std::exception& ex) {
        outError = ex.what();
        return false;
    }
}

std::string VkToDisplayName(uint32_t vk) {
    if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
    if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
    if (vk >= 0x70 && vk <= 0x7B) return "F" + std::to_string(vk - 0x70 + 1);
    switch (vk) {
        case 0x01: return "LMB";
        case 0x02: return "RMB";
        case 0x04: return "MMB";
        case 0x05: return "X1";
        case 0x06: return "X2";
        case 0x08: return "Bksp";
        case 0x09: return "Tab";
        case 0x0D: return "Enter";
        case 0x10: return "Shift";
        case 0x11: return "Ctrl";
        case 0x12: return "Alt";
        case 0x14: return "Caps";
        case 0x1B: return "Esc";
        case 0x20: return "Space";
        case 0x25: return "Left";
        case 0x26: return "Up";
        case 0x27: return "Right";
        case 0x28: return "Down";
        case 0xBB: return "+";
        case 0xBD: return "-";
        case 0xC0: return "`";
        default: return "K" + std::to_string(vk);
    }
}

} // namespace pcm::input
