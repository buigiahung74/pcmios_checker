#pragma once

#include "NativeHidApi.h"
#include "../protocol/StreamProtocol.h"

#include <string>
#include <vector>

namespace pcm::usb {

// Dynamic loader for optional native CoreDevice HID DLL (pcm_ios_hid.dll).
// Falls back cleanly without failing app startup when the DLL is not present.
class NativeHidLoader {
public:
    NativeHidLoader() = default;
    ~NativeHidLoader();

    NativeHidLoader(const NativeHidLoader&) = delete;
    NativeHidLoader& operator=(const NativeHidLoader&) = delete;

    bool TryLoad(const std::string& serial, std::string& outStatus);
    void Unload();

    bool IsLoaded() const { return module_ != nullptr && handle_ != nullptr; }
    bool IsConnected() const { return connected_; }
    bool Connect(std::string& outError);
    bool SendBatch(const std::vector<protocol::TouchPacket>& packets, std::string& outError);
    void ReleaseAll();
    void Disconnect();

private:
    void* module_ = nullptr; // HMODULE kept opaque to avoid pulling Windows.h into headers
    PcmHidHandle handle_ = nullptr;
    bool connected_ = false;

    PcmHidAbiVersionFn fnAbiVersion_ = nullptr;
    PcmHidCreateFn fnCreate_ = nullptr;
    PcmHidConnectFn fnConnect_ = nullptr;
    PcmHidSendBatchFn fnSendBatch_ = nullptr;
    PcmHidReleaseAllFn fnReleaseAll_ = nullptr;
    PcmHidDestroyFn fnDestroy_ = nullptr;
};

} // namespace pcm::usb
