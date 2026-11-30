#include "UsbmuxClient.h"
#include "../config/DeviceConfig.h"

#include <ws2tcpip.h>
#include <cstring>
#include <sstream>

namespace pcm::usb {

namespace {

constexpr uint32_t kUsbmuxProtoPlist = 1;
constexpr uint32_t kUsbmuxMsgPlist = 8;

#pragma pack(push, 1)
struct UsbmuxHeader {
    uint32_t length;
    uint32_t version;
    uint32_t message;
    uint32_t tag;
};
#pragma pack(pop)

SOCKET OpenLoopbackUsbmux(std::string& outError) {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        outError = "socket() failed with WSA error " + std::to_string(::WSAGetLastError());
        return INVALID_SOCKET;
    }

    DWORD timeoutMs = 3000;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(pcm::config::TransportPorts::kUsbmuxPort);
    ::inet_pton(AF_INET, pcm::config::TransportPorts::kUsbmuxHost, &addr.sin_addr);

    if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        outError = "Cannot connect to usbmuxd (127.0.0.1:27015). Ensure Apple Mobile Device Service is running. WSA=" +
                   std::to_string(::WSAGetLastError());
        ::closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

bool RecvExact(SOCKET s, uint8_t* dst, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = ::recv(s, reinterpret_cast<char*>(dst + got), static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool ReadPlistResponse(SOCKET s, std::string& outXml, std::string& outError) {
    UsbmuxHeader hdr{};
    if (!RecvExact(s, reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr))) {
        outError = "Failed to read usbmuxd response header";
        return false;
    }
    if (hdr.length < sizeof(UsbmuxHeader) ||
        hdr.length > pcm::config::ProtocolLimits::kMaxUsbmuxPlistBytes) {
        outError = "Invalid usbmuxd response length: " + std::to_string(hdr.length);
        return false;
    }
    const size_t bodyLen = hdr.length - sizeof(UsbmuxHeader);
    outXml.resize(bodyLen);
    if (bodyLen > 0 && !RecvExact(s, reinterpret_cast<uint8_t*>(outXml.data()), bodyLen)) {
        outError = "Failed to read usbmuxd plist payload";
        return false;
    }
    return true;
}

std::string ExtractTagValue(const std::string& block, const std::string& keyName, const std::string& valueTag) {
    const std::string keyNeedle = "<key>" + keyName + "</key>";
    size_t pos = block.find(keyNeedle);
    if (pos == std::string::npos) return {};
    pos += keyNeedle.size();

    const std::string openTag = "<" + valueTag + ">";
    const std::string closeTag = "</" + valueTag + ">";
    size_t start = block.find(openTag, pos);
    if (start == std::string::npos) return {};
    start += openTag.size();
    size_t end = block.find(closeTag, start);
    if (end == std::string::npos) return {};
    return block.substr(start, end - start);
}

} // namespace

bool UsbmuxClient::InitializeSockets() {
    WSADATA wsa{};
    return ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

void UsbmuxClient::ShutdownSockets() {
    ::WSACleanup();
}

std::vector<uint8_t> UsbmuxClient::BuildPlistPacket(uint32_t tag, const std::string& xmlBody) {
    UsbmuxHeader hdr{};
    hdr.length = static_cast<uint32_t>(sizeof(UsbmuxHeader) + xmlBody.size());
    hdr.version = kUsbmuxProtoPlist;
    hdr.message = kUsbmuxMsgPlist;
    hdr.tag = tag;

    std::vector<uint8_t> pkt(hdr.length);
    std::memcpy(pkt.data(), &hdr, sizeof(hdr));
    if (!xmlBody.empty()) {
        std::memcpy(pkt.data() + sizeof(hdr), xmlBody.data(), xmlBody.size());
    }
    return pkt;
}

bool UsbmuxClient::ParseDeviceListXml(const std::string& xml, std::vector<UsbDeviceInfo>& outDevices) {
    outDevices.clear();
    const std::string propsKey = "<key>Properties</key>";
    size_t pos = 0;
    while ((pos = xml.find(propsKey, pos)) != std::string::npos) {
        size_t dictStart = xml.find("<dict>", pos);
        if (dictStart == std::string::npos) break;
        size_t dictEnd = xml.find("</dict>", dictStart);
        if (dictEnd == std::string::npos) break;

        std::string block = xml.substr(dictStart, dictEnd - dictStart);
        UsbDeviceInfo dev;
        std::string idStr = ExtractTagValue(block, "DeviceID", "integer");
        std::string pidStr = ExtractTagValue(block, "ProductID", "integer");
        dev.serialNumber = ExtractTagValue(block, "SerialNumber", "string");
        dev.connectionType = ExtractTagValue(block, "ConnectionType", "string");

        if (!idStr.empty()) {
            dev.deviceId = static_cast<uint32_t>(std::stoul(idStr));
            if (!pidStr.empty()) {
                dev.productId = static_cast<uint16_t>(std::stoul(pidStr));
            }
            if (dev.connectionType.empty() || dev.connectionType == "USB") {
                outDevices.push_back(std::move(dev));
            }
        }
        pos = dictEnd + 7;
    }
    return true;
}

int UsbmuxClient::ParseResultNumberXml(const std::string& xml) {
    std::string val = ExtractTagValue(xml, "Number", "integer");
    if (val.empty()) return -1;
    try {
        return std::stoi(val);
    } catch (...) {
        return -1;
    }
}

bool UsbmuxClient::ListDevices(std::vector<UsbDeviceInfo>& outDevices, std::string& outError) {
    SOCKET s = OpenLoopbackUsbmux(outError);
    if (s == INVALID_SOCKET) return false;

    const std::string reqXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n"
        "<dict>\n"
        "  <key>ClientVersionString</key><string>pcm_ios</string>\n"
        "  <key>MessageType</key><string>ListDevices</string>\n"
        "  <key>ProgName</key><string>pcm_ios</string>\n"
        "</dict>\n"
        "</plist>\n";

    auto pkt = BuildPlistPacket(1, reqXml);
    if (!SendAll(s, pkt.data(), pkt.size())) {
        outError = "Failed to send ListDevices request";
        ::closesocket(s);
        return false;
    }

    std::string respXml;
    bool ok = ReadPlistResponse(s, respXml, outError);
    ::closesocket(s);
    if (!ok) return false;

    return ParseDeviceListXml(respXml, outDevices);
}

SOCKET UsbmuxClient::ConnectToPort(uint32_t deviceId, uint16_t iosPort, std::string& outError) {
    SOCKET s = OpenLoopbackUsbmux(outError);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    // usbmuxd expects PortNumber in network byte order (big-endian) inside plist integer!
    const uint16_t portNbo = ::htons(iosPort);

    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        << "<plist version=\"1.0\">\n"
        << "<dict>\n"
        << "  <key>ClientVersionString</key><string>pcm_ios</string>\n"
        << "  <key>DeviceID</key><integer>" << deviceId << "</integer>\n"
        << "  <key>MessageType</key><string>Connect</string>\n"
        << "  <key>PortNumber</key><integer>" << portNbo << "</integer>\n"
        << "  <key>ProgName</key><string>pcm_ios</string>\n"
        << "</dict>\n"
        << "</plist>\n";

    auto pkt = BuildPlistPacket(2, oss.str());
    if (!SendAll(s, pkt.data(), pkt.size())) {
        outError = "Failed to send usbmuxd Connect packet";
        ::closesocket(s);
        return INVALID_SOCKET;
    }

    std::string respXml;
    if (!ReadPlistResponse(s, respXml, outError)) {
        ::closesocket(s);
        return INVALID_SOCKET;
    }

    const int resultCode = ParseResultNumberXml(respXml);
    if (resultCode != 0) {
        outError = "usbmuxd Connect to port " + std::to_string(iosPort) +
                   " refused (Result=" + std::to_string(resultCode) + ")";
        ::closesocket(s);
        return INVALID_SOCKET;
    }

    // Clear short connect timeouts so streaming socket behaves cleanly under caller control.
    DWORD noTimeout = 0;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));
    SetNoDelay(s, true);
    return s;
}

SOCKET UsbmuxClient::ConnectLoopbackPort(
    const char* host,
    uint16_t port,
    uint32_t timeoutMs,
    std::string& outError) {
    if (!host || !*host || port == 0) {
        outError = "Invalid loopback host/port";
        return INVALID_SOCKET;
    }

    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        outError = "socket() failed with WSA error " + std::to_string(::WSAGetLastError());
        return INVALID_SOCKET;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(port);
    if (::inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        outError = "Invalid IPv4 address";
        ::closesocket(s);
        return INVALID_SOCKET;
    }

    u_long nonBlock = 1;
    ::ioctlsocket(s, FIONBIO, &nonBlock);
    int rc = ::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    if (rc == SOCKET_ERROR) {
        const int err = ::WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            outError = "Loopback connect refused/failed WSA=" + std::to_string(err);
            ::closesocket(s);
            return INVALID_SOCKET;
        }
        fd_set wfds;
        fd_set efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(s, &wfds);
        FD_SET(s, &efds);
        timeval tv{};
        tv.tv_sec = static_cast<long>(timeoutMs / 1000u);
        tv.tv_usec = static_cast<long>((timeoutMs % 1000u) * 1000u);
        const int sel = ::select(0, nullptr, &wfds, &efds, &tv);
        int soErr = 0;
        int soLen = sizeof(soErr);
        if (sel <= 0 || FD_ISSET(s, &efds) ||
            ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen) != 0 ||
            soErr != 0) {
            outError = (sel == 0) ? "Loopback connect timeout" : ("Loopback connect WSA=" + std::to_string(soErr));
            ::closesocket(s);
            return INVALID_SOCKET;
        }
    }

    nonBlock = 0;
    ::ioctlsocket(s, FIONBIO, &nonBlock);
    DWORD noTimeout = 0;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));
    SetNoDelay(s, true);
    return s;
}

void UsbmuxClient::CloseSocket(SOCKET sock) {
    if (sock != INVALID_SOCKET) {
        ::closesocket(sock);
    }
}

bool UsbmuxClient::SendAll(SOCKET sock, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = ::send(sock, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool UsbmuxClient::SetNoDelay(SOCKET sock, bool enable) {
    BOOL flag = enable ? TRUE : FALSE;
    return ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&flag), sizeof(flag)) == 0;
}

} // namespace pcm::usb
