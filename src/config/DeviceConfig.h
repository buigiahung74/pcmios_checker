#pragma once

#include <cstdint>

namespace pcm::config {

// Target device specification recorded from user environment:
// Device: Apple iPhone XS (A12 Bionic, 5.8" OLED)
// OS: iOS 18.7.7 (non-jailbroken)
// Transport: USB 2.0 Lightning via Apple Mobile Device Service (usbmuxd)
struct DeviceSpec {
    static constexpr const char* kTargetModel = "iPhone XS";
    static constexpr const char* kTargetIosVersion = "18.7.7";
    static constexpr uint32_t kNativePortraitWidthPx = 1125;
    static constexpr uint32_t kNativePortraitHeightPx = 2436;
    static constexpr float kLogicalPortraitWidthPt = 375.0f;
    static constexpr float kLogicalPortraitHeightPt = 812.0f;
};

// Local loopback endpoints and iPhone-side listening ports forwarded through usbmuxd.
struct TransportPorts {
    static constexpr const char* kUsbmuxHost = "127.0.0.1";
    static constexpr uint16_t kUsbmuxPort = 27015; // Windows Apple Mobile Device Service port
    static constexpr uint16_t kIosReplayKitVideoPort = 8200;
    static constexpr uint16_t kIosWdaHttpPort = 8100;
    static constexpr uint16_t kIosWdaBinaryTouchPort = 8101;
    static constexpr const char* kHostHidTouchBridgeHost = "127.0.0.1";
    static constexpr uint16_t kHostHidTouchBridgePort = 8102;
};

// Safety bounds for untrusted socket payloads.
struct ProtocolLimits {
    static constexpr uint32_t kMaxVideoPacketBytes = 8u * 1024u * 1024u;
    static constexpr uint32_t kMaxUsbmuxPlistBytes = 1024u * 1024u;
    static constexpr uint8_t kMaxFingerCount = 10;
};

} // namespace pcm::config
