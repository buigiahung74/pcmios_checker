#pragma once

#include <cstdint>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>

namespace pcm::usb {

struct UsbDeviceInfo {
    uint32_t deviceId = 0;
    uint16_t productId = 0;
    std::string serialNumber;
    std::string connectionType;
};

// Minimal Windows usbmuxd (127.0.0.1:27015) client using Apple's binary-framed plist protocol.
class UsbmuxClient {
public:
    static bool InitializeSockets();
    static void ShutdownSockets();

    // Lists currently attached USB iOS devices via usbmuxd ListDevices.
    static bool ListDevices(std::vector<UsbDeviceInfo>& outDevices, std::string& outError);

    // Opens a TCP tunnel through usbmuxd to `iosPort` on `deviceId`.
    // On success, returns a connected SOCKET (caller owns and closes via CloseSocket).
    static SOCKET ConnectToPort(uint32_t deviceId, uint16_t iosPort, std::string& outError);

    // Opens a bounded-timeout TCP socket directly to a local loopback endpoint (e.g. HID bridge on 8102).
    static SOCKET ConnectLoopbackPort(const char* host, uint16_t port, uint32_t timeoutMs, std::string& outError);

    static void CloseSocket(SOCKET sock);
    static bool SendAll(SOCKET sock, const uint8_t* data, size_t len);
    static bool SetNoDelay(SOCKET sock, bool enable);

    // Helpers exposed for unit testing plist framing/parsing.
    static std::vector<uint8_t> BuildPlistPacket(uint32_t tag, const std::string& xmlBody);
    static bool ParseDeviceListXml(const std::string& xml, std::vector<UsbDeviceInfo>& outDevices);
    static int ParseResultNumberXml(const std::string& xml);
};

} // namespace pcm::usb
