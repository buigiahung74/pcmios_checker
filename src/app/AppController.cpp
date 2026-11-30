#include "AppController.h"
#include "../config/DeviceConfig.h"
#include "../input/KeymapSerializer.h"

#include <objbase.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>

namespace pcm::app {

AppController::AppController() {
    videoReadyEvent_ = static_cast<void*>(::CreateEventW(nullptr, FALSE, FALSE, nullptr));
    touchWakeEvent_ = static_cast<void*>(::CreateEventW(nullptr, FALSE, FALSE, nullptr));
}

AppController::~AppController() {
    Shutdown();
    if (videoReadyEvent_) {
        ::CloseHandle(reinterpret_cast<HANDLE>(videoReadyEvent_));
        videoReadyEvent_ = nullptr;
    }
    if (touchWakeEvent_) {
        ::CloseHandle(reinterpret_cast<HANDLE>(touchWakeEvent_));
        touchWakeEvent_ = nullptr;
    }
}

bool AppController::Initialize() {
    usb::UsbmuxClient::InitializeSockets();
    std::string err;
    LoadDefaultProfile(err); // Ignore if file missing; keeps built-in default profile
    RefreshDevices();
    return true;
}

void AppController::Shutdown() {
    DisconnectAll();
    usb::UsbmuxClient::ShutdownSockets();
}

void AppController::RefreshDevices() {
    std::vector<usb::UsbDeviceInfo> list;
    std::string err;
    const bool ok = usb::UsbmuxClient::ListDevices(list, err);
    std::lock_guard<std::mutex> lock(devicesMutex_);
    if (ok) {
        devices_ = std::move(list);
        if (selectedDeviceIdx_ >= static_cast<int>(devices_.size())) {
            selectedDeviceIdx_ = 0;
        }
    } else {
        devices_.clear();
        std::lock_guard<std::mutex> sLock(statsMutex_);
        stats_.videoStatus = err;
    }
}

std::vector<usb::UsbDeviceInfo> AppController::Devices() const {
    std::lock_guard<std::mutex> lock(devicesMutex_);
    return devices_;
}

void AppController::ConnectSelectedDevice() {
    DisconnectAll();

    uint32_t deviceId = 0;
    {
        std::lock_guard<std::mutex> lock(devicesMutex_);
        if (devices_.empty() || selectedDeviceIdx_ < 0 ||
            selectedDeviceIdx_ >= static_cast<int>(devices_.size())) {
            std::lock_guard<std::mutex> sLock(statsMutex_);
            stats_.videoStatus = "No iPhone USB device selected";
            stats_.touchStatus = "No iPhone USB device selected";
            return;
        }
        deviceId = devices_[static_cast<size_t>(selectedDeviceIdx_)].deviceId;
    }

    videoRunning_ = true;
    touchRunning_ = true;
    videoThread_ = std::thread(&AppController::VideoWorkerLoop, this, deviceId);
    touchThread_ = std::thread(&AppController::TouchWorkerLoop, this, deviceId);
}

void AppController::DisconnectAll() {
    std::vector<protocol::TouchPacket> releaseEvents;
    keymap_.ReleaseAll(releaseEvents);
    EnqueueTouchEvents(releaseEvents);

    videoRunning_ = false;
    touchRunning_ = false;
    if (touchWakeEvent_) {
        ::SetEvent(reinterpret_cast<HANDLE>(touchWakeEvent_));
    }
    if (videoThread_.joinable()) videoThread_.join();
    if (touchThread_.joinable()) touchThread_.join();
    nativeHid_.Disconnect();
    touchHidActive_.store(false, std::memory_order_relaxed);
    keymap_.SetContinuousHidMode(false);
}

bool AppController::TakeLatestVideoFrame(video::DecodedFrameNV12& outFrame) {
    protocol::VideoOrientation ignored = protocol::VideoOrientation::Portrait;
    return TakeLatestVideoFrame(outFrame, ignored);
}

bool AppController::TakeLatestVideoFrame(
    video::DecodedFrameNV12& outFrame,
    protocol::VideoOrientation& outOrientation) {
    std::lock_guard<std::mutex> lock(frameMutex_);
    if (!hasNewFrame_) return false;
    outFrame = std::move(latestFrame_);
    outOrientation = latestOrientation_;
    hasNewFrame_ = false;
    return true;
}

RuntimeStats AppController::GetStats() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return stats_;
}

void AppController::EnqueueTouchEvents(const std::vector<protocol::TouchPacket>& events) {
    if (events.empty()) return;
    {
        std::lock_guard<std::mutex> lock(touchQueueMutex_);
        protocol::CoalesceTouchQueue(touchQueue_, events, 12);
    }
    if (touchWakeEvent_) {
        ::SetEvent(reinterpret_cast<HANDLE>(touchWakeEvent_));
    }
    const auto& last = events.back();
    const bool fireCeil =
        (last.fingerId == 2 && last.action == static_cast<uint8_t>(protocol::TouchAction::Move) && last.yNorm <= 0.032f);
    char dbg[96]{};
    std::snprintf(dbg, sizeof(dbg), "f=%u act=%u ori=%u (%.2f,%.2f)%s",
                  static_cast<unsigned>(last.fingerId),
                  static_cast<unsigned>(last.action),
                  static_cast<unsigned>(last.reserved),
                  last.xNorm, last.yNorm,
                  fireCeil ? " [CEIL]" : "");
    std::lock_guard<std::mutex> sLock(statsMutex_);
    stats_.lastInputDebug = dbg;
}

void AppController::TickInput(float dtSeconds) {
    std::vector<protocol::TouchPacket> events;
    keymap_.SetContinuousHidMode(touchHidActive_.load(std::memory_order_relaxed), events);
    keymap_.Tick(dtSeconds, events);
    EnqueueTouchEvents(events);
}

std::vector<std::string> AppController::ListProfilePaths() const {
    std::vector<std::string> result;
    std::error_code ec;
    const std::filesystem::path dir("profiles");
    if (std::filesystem::exists(dir, ec) && std::filesystem::is_directory(dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".json") {
                result.push_back("profiles/" + entry.path().filename().string());
            }
        }
    }
    if (std::find(result.begin(), result.end(), profilePath_) == result.end()) {
        result.insert(result.begin(), profilePath_);
    }
    std::sort(result.begin(), result.end());
    return result;
}

bool AppController::LoadDefaultProfile(std::string& outError) {
    input::KeymapProfile loaded;
    if (!input::LoadProfileJson(profilePath_, loaded, outError)) {
        return false;
    }
    keymap_.SetProfile(loaded);
    return true;
}

bool AppController::SaveDefaultProfile(std::string& outError) {
    std::error_code ec;
    const std::filesystem::path p(profilePath_);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    return input::SaveProfileJson(profilePath_, keymap_.Profile(), outError);
}

void AppController::ResetDefaultProfile() {
    keymap_.SetProfile(input::KeymapEngine::MakeDefaultFreeFireProfile());
}

void AppController::VideoWorkerLoop(uint32_t deviceId) {
    struct ComScope {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
    } comScope;

    video::H264Decoder decoder;
    std::string decErr;
    if (!decoder.Initialize(decErr)) {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.videoStatus = "Decoder init error: " + decErr;
        videoRunning_ = false;
        return;
    }

    while (videoRunning_) {
        std::string connErr;
        SOCKET sock = usb::UsbmuxClient::ConnectToPort(
            deviceId, config::TransportPorts::kIosReplayKitVideoPort, connErr);
        if (sock == INVALID_SOCKET) {
            {
                std::lock_guard<std::mutex> lock(statsMutex_);
                stats_.videoConnected = false;
                stats_.videoStatus = "Waiting ReplayKit USB (8200): " + connErr;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        int rcvBufBytes = 131072;
        ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvBufBytes), sizeof(rcvBufBytes));
        DWORD rcvTimeoutMs = 500;
        ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeoutMs), sizeof(rcvTimeoutMs));

        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.videoConnected = true;
            stats_.videoStatus = "ReplayKit USB Connected (8200)";
        }

        protocol::VideoStreamParser parser;
        std::vector<uint8_t> recvBuf(256 * 1024);
        uint64_t ptsCounter = 0;
        uint32_t fpsFrames = 0;
        bool gotInitialKeyframe = false;
        auto fpsWindowStart = std::chrono::steady_clock::now();

        while (videoRunning_) {
            const int n = ::recv(sock, reinterpret_cast<char*>(recvBuf.data()),
                                 static_cast<int>(recvBuf.size()), 0);
            if (n == SOCKET_ERROR) {
                const int wsa = ::WSAGetLastError();
                if (wsa == WSAETIMEDOUT) continue;
                break;
            }
            if (n == 0) break;

            std::vector<protocol::VideoStreamParser::Frame> frames;
            if (!parser.PushBytes(recvBuf.data(), static_cast<size_t>(n),
                                  config::ProtocolLimits::kMaxVideoPacketBytes, frames)) {
                parser.Reset();
                continue;
            }

            video::DecodedFrameNV12 newestFrame;
            bool gotAny = false;
            uint32_t lastW = 0;
            uint32_t lastH = 0;
            protocol::VideoOrientation lastOri = protocol::VideoOrientation::Portrait;
            uint32_t decodedBatchCount = 0;

            // If multiple frames queued in one read and a newer IDR keyframe exists, jump straight to it.
            size_t startIdx = 0;
            for (size_t i = frames.size(); i-- > 0;) {
                if (protocol::IsKeyframe(frames[i].header)) {
                    startIdx = i;
                    gotInitialKeyframe = true;
                    break;
                }
            }
            for (size_t i = startIdx; i < frames.size(); ++i) {
                const auto& f = frames[i];
                if (!gotInitialKeyframe) {
                    if (!protocol::IsKeyframe(f.header)) {
                        continue;
                    }
                    gotInitialKeyframe = true;
                }
                std::vector<video::DecodedFrameNV12> decoded;
                std::string err;
                ptsCounter += 166667;
                if (!decoder.DecodeAccessUnit(f.payload.data(), f.payload.size(), ptsCounter, decoded, err)) {
                    gotInitialKeyframe = false;
                    decoder.Flush();
                    continue;
                }
                for (auto& df : decoded) {
                    newestFrame = std::move(df);
                    gotAny = true;
                    lastW = f.header.width;
                    lastH = f.header.height;
                    lastOri = protocol::GetOrientation(f.header);
                    ++decodedBatchCount;
                }
            }

            if (gotAny) {
                {
                    std::lock_guard<std::mutex> fLock(frameMutex_);
                    latestFrame_ = std::move(newestFrame);
                    latestOrientation_ = lastOri;
                    hasNewFrame_ = true;
                }
                if (videoReadyEvent_) {
                    ::SetEvent(reinterpret_cast<HANDLE>(videoReadyEvent_));
                }
                fpsFrames += decodedBatchCount;
                auto now = std::chrono::steady_clock::now();
                const float elapsed = std::chrono::duration<float>(now - fpsWindowStart).count();
                std::lock_guard<std::mutex> sLock(statsMutex_);
                stats_.videoWidth = lastW;
                stats_.videoHeight = lastH;
                stats_.rawVideoOrientation = static_cast<uint8_t>(lastOri);
                stats_.videoFramesDecoded += decodedBatchCount;
                if (elapsed >= 0.5f) {
                    stats_.videoFps = static_cast<float>(fpsFrames) / elapsed;
                    fpsFrames = 0;
                    fpsWindowStart = now;
                }
            }
        }

        usb::UsbmuxClient::CloseSocket(sock);
        decoder.Flush();
        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.videoConnected = false;
            stats_.videoFps = 0.0f;
            stats_.videoStatus = "ReplayKit stream disconnected, retrying...";
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    decoder.Shutdown();
}

namespace {

HANDLE CreateHighResWaitableTimerHandle() {
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
    constexpr DWORD kHighResFlag = 0x00000002;
#else
    constexpr DWORD kHighResFlag = CREATE_WAITABLE_TIMER_HIGH_RESOLUTION;
#endif
    HANDLE h = ::CreateWaitableTimerExW(nullptr, nullptr, kHighResFlag, TIMER_ALL_ACCESS);
    if (!h) {
        h = ::CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    return h;
}

void ArmPeriodicTimerMs(HANDLE timer, int periodMs) {
    if (!timer) return;
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(periodMs) * 10000LL;
    ::SetWaitableTimer(timer, &due, periodMs, nullptr, nullptr, FALSE);
}

} // namespace

void AppController::TouchWorkerLoop(uint32_t deviceId) {
    std::string deviceSerial;
    {
        std::lock_guard<std::mutex> lock(devicesMutex_);
        for (const auto& d : devices_) {
            if (d.deviceId == deviceId) {
                deviceSerial = d.serialNumber;
                break;
            }
        }
    }

    HANDLE ackTimer = CreateHighResWaitableTimerHandle();
    HANDLE wakeEvt = reinterpret_cast<HANDLE>(touchWakeEvent_);
    if (ackTimer) {
        ArmPeriodicTimerMs(ackTimer, 16); // Non-blocking 60Hz Ack poll timer; input wake stays immediate (<0.05ms)
    }

    auto popQueuedBatch = [&]() {
        std::vector<protocol::TouchPacket> batch;
        std::lock_guard<std::mutex> lock(touchQueueMutex_);
        if (!touchQueue_.empty()) {
            batch.swap(touchQueue_);
        }
        return batch;
    };

    while (touchRunning_) {
        // Prefer Step 2 in-process Rust CoreDevice HID DLL (zero TCP 8102 loopback) when built & present.
        std::string dllStatus;
        if (nativeHid_.TryLoad(deviceSerial, dllStatus)) {
            std::string dllErr;
            if (nativeHid_.Connect(dllErr)) {
                touchHidActive_.store(true, std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> lock(statsMutex_);
                    stats_.touchConnected = true;
                    stats_.touchUsingHid = true;
                    stats_.touchUsingNativeDll = true;
                    stats_.nativeDllStatus = dllStatus;
                    stats_.touchStatus = "Native Rust HID DLL (<0.2ms)";
                }

                while (touchRunning_) {
                    std::vector<protocol::TouchPacket> batch = popQueuedBatch();
                    if (batch.empty() && wakeEvt) {
                        ::WaitForSingleObject(wakeEvt, 200);
                        if (!touchRunning_) break;
                        batch = popQueuedBatch();
                    }
                    if (!batch.empty()) {
                        std::string sendErr;
                        if (!nativeHid_.SendBatch(batch, sendErr)) {
                            std::lock_guard<std::mutex> lock(statsMutex_);
                            stats_.nativeDllStatus = sendErr;
                            break;
                        }
                        std::lock_guard<std::mutex> sLock(statsMutex_);
                        stats_.touchPacketsSent += batch.size();
                    }
                }
                nativeHid_.Disconnect();
                touchHidActive_.store(false, std::memory_order_relaxed);
                if (!touchRunning_) break;
            } else {
                std::lock_guard<std::mutex> lock(statsMutex_);
                stats_.nativeDllStatus = dllErr;
            }
        } else {
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.nativeDllStatus = dllStatus;
        }

        std::string connErr;
        bool usingHid = false;
        SOCKET sock = usb::UsbmuxClient::ConnectLoopbackPort(
            config::TransportPorts::kHostHidTouchBridgeHost,
            config::TransportPorts::kHostHidTouchBridgePort,
            120u,
            connErr);
        if (sock != INVALID_SOCKET) {
            usingHid = true;
            touchHidActive_.store(true, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.touchConnected = true;
            stats_.touchUsingHid = true;
            stats_.touchUsingNativeDll = false;
            stats_.touchStatus = "CoreDevice HID Connected (8102 | <1ms)";
        } else {
            touchHidActive_.store(false, std::memory_order_relaxed);
            sock = usb::UsbmuxClient::ConnectToPort(
                deviceId, config::TransportPorts::kIosWdaBinaryTouchPort, connErr);
            if (sock == INVALID_SOCKET) {
                {
                    std::lock_guard<std::mutex> lock(statsMutex_);
                    stats_.touchConnected = false;
                    stats_.touchUsingHid = false;
                    stats_.touchUsingNativeDll = false;
                    stats_.touchStatus = "Waiting HID (8102) / WDA (8101) - run ios18_bridge.py";
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(400));
                continue;
            }
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.touchConnected = true;
            stats_.touchUsingHid = false;
            stats_.touchUsingNativeDll = false;
            stats_.touchStatus = "WDA Touch Connected (8101)";
        }

        std::vector<uint8_t> ackStreamBuf;
        auto pollAck = [&]() -> bool {
            uint8_t recvTmp[sizeof(protocol::TouchAckPacket) * 8]{};
            for (;;) {
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(sock, &rfds);
                timeval tv{0, 0};
                const int sr = ::select(0, &rfds, nullptr, nullptr, &tv);
                if (sr <= 0) break;
                const int n = ::recv(sock, reinterpret_cast<char*>(recvTmp), sizeof(recvTmp), 0);
                if (n <= 0) return false;
                ackStreamBuf.insert(ackStreamBuf.end(), recvTmp, recvTmp + n);

                size_t off = 0;
                while (ackStreamBuf.size() - off >= sizeof(protocol::TouchAckPacket)) {
                    protocol::TouchAckPacket ack{};
                    std::memcpy(&ack, ackStreamBuf.data() + off, sizeof(ack));
                    if (ack.magic != protocol::kTouchAckMagic) {
                        ++off;
                        continue;
                    }
                    off += sizeof(protocol::TouchAckPacket);

                    char msg[128]{};
                    std::snprintf(msg, sizeof(msg), "pt=(%.1f,%.1f) sz=(%.0fx%.0f) ori=%u ok=%u",
                                  ack.ptX, ack.ptY, ack.screenW, ack.screenH,
                                  static_cast<unsigned>(ack.orient),
                                  static_cast<unsigned>(ack.success));
                    std::lock_guard<std::mutex> sLock(statsMutex_);
                    stats_.lastWdaAck = msg;
                    if (ack.screenW > 1.0f && ack.screenH > 1.0f) {
                        stats_.hasWdaAck = true;
                        stats_.wdaAckNormX = ack.ptX / ack.screenW;
                        stats_.wdaAckNormY = ack.ptY / ack.screenH;
                    }
                }
                if (off > 0) {
                    ackStreamBuf.erase(ackStreamBuf.begin(), ackStreamBuf.begin() + static_cast<ptrdiff_t>(off));
                }
            }
            return true;
        };

        while (touchRunning_) {
            std::vector<protocol::TouchPacket> batch = popQueuedBatch();
            if (batch.empty()) {
                HANDLE waits[2] = {wakeEvt, ackTimer};
                const DWORD waitCount = (wakeEvt && ackTimer) ? 2u : 1u;
                if (wakeEvt) {
                    ::WaitForMultipleObjects(waitCount, waits, FALSE, ackTimer ? INFINITE : 16u);
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (!touchRunning_) break;
                batch = popQueuedBatch();
            }

            if (!batch.empty()) {
                const uint8_t* raw = reinterpret_cast<const uint8_t*>(batch.data());
                const size_t bytes = batch.size() * sizeof(protocol::TouchPacket);
                if (!usb::UsbmuxClient::SendAll(sock, raw, bytes)) {
                    break;
                }
                std::lock_guard<std::mutex> sLock(statsMutex_);
                stats_.touchPacketsSent += batch.size();
            }

            if (!pollAck()) {
                break;
            }
        }

        usb::UsbmuxClient::CloseSocket(sock);
        touchHidActive_.store(false, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.touchConnected = false;
            stats_.touchUsingHid = false;
            stats_.touchUsingNativeDll = false;
            stats_.hasWdaAck = false;
            stats_.touchStatus = usingHid
                ? "HID bridge (8102) disconnected, retrying..."
                : "WDA touch socket disconnected, retrying...";
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    if (ackTimer) {
        ::CancelWaitableTimer(ackTimer);
        ::CloseHandle(ackTimer);
    }
}

} // namespace pcm::app
