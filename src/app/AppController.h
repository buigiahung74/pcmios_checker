#pragma once

#include "../input/KeymapEngine.h"
#include "../protocol/StreamProtocol.h"
#include "../usb/NativeHidLoader.h"
#include "../usb/UsbmuxClient.h"
#include "../video/H264Decoder.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pcm::app {

struct RuntimeStats {
    bool videoConnected = false;
    bool touchConnected = false;
    bool touchUsingHid = false;
    bool touchUsingNativeDll = false;
    uint32_t videoWidth = 0;
    uint32_t videoHeight = 0;
    uint8_t rawVideoOrientation = 0; // VideoOrientation from ReplayKit header (0..3)
    float videoFps = 0.0f;
    uint64_t videoFramesDecoded = 0;
    uint64_t touchPacketsSent = 0;
    std::string videoStatus = "Disconnected";
    std::string touchStatus = "Disconnected";
    std::string nativeDllStatus = "Not checked";
    std::string lastInputDebug = "None";
    std::string lastWdaAck = "None";
    bool hasWdaAck = false;
    float wdaAckNormX = 0.0f;
    float wdaAckNormY = 0.0f;
};

class AppController {
public:
    AppController();
    ~AppController();

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    bool Initialize();
    void Shutdown();

    void RefreshDevices();
    std::vector<usb::UsbDeviceInfo> Devices() const;
    int SelectedDeviceIndex() const { return selectedDeviceIdx_; }
    void SetSelectedDeviceIndex(int idx) { selectedDeviceIdx_ = idx; }

    void ConnectSelectedDevice();
    void DisconnectAll();

    // Consumes latest decoded NV12 frame if available.
    bool TakeLatestVideoFrame(video::DecodedFrameNV12& outFrame);
    bool TakeLatestVideoFrame(video::DecodedFrameNV12& outFrame, protocol::VideoOrientation& outOrientation);
    void* VideoReadyEventHandle() const { return videoReadyEvent_; }

    RuntimeStats GetStats() const;

    // Input & Keymap actions
    input::KeymapEngine& Keymap() { return keymap_; }
    const input::KeymapEngine& Keymap() const { return keymap_; }

    void EnqueueTouchEvents(const std::vector<protocol::TouchPacket>& events);
    void TickInput(float dtSeconds);

    const std::string& ProfilePath() const { return profilePath_; }
    void SetProfilePath(const std::string& path) { profilePath_ = path; }
    std::vector<std::string> ListProfilePaths() const;
    bool LoadDefaultProfile(std::string& outError);
    bool SaveDefaultProfile(std::string& outError);
    void ResetDefaultProfile();

private:
    void VideoWorkerLoop(uint32_t deviceId);
    void TouchWorkerLoop(uint32_t deviceId);

    mutable std::mutex devicesMutex_;
    std::vector<usb::UsbDeviceInfo> devices_;
    int selectedDeviceIdx_ = 0;

    std::atomic<bool> videoRunning_{false};
    std::atomic<bool> touchRunning_{false};
    std::atomic<bool> touchHidActive_{false};
    std::thread videoThread_;
    std::thread touchThread_;

    mutable std::mutex frameMutex_;
    video::DecodedFrameNV12 latestFrame_;
    protocol::VideoOrientation latestOrientation_ = protocol::VideoOrientation::Portrait;
    bool hasNewFrame_ = false;
    void* videoReadyEvent_ = nullptr;
    void* touchWakeEvent_ = nullptr;

    mutable std::mutex touchQueueMutex_;
    std::vector<protocol::TouchPacket> touchQueue_;

    usb::NativeHidLoader nativeHid_;

    mutable std::mutex statsMutex_;
    RuntimeStats stats_;

    input::KeymapEngine keymap_;
    std::string profilePath_ = "profiles/freefire_iphonexs.json";
};

} // namespace pcm::app
