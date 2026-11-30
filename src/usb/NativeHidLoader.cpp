#include "NativeHidLoader.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <filesystem>

namespace pcm::usb {

namespace {

std::filesystem::path ExeDirPath() {
    wchar_t buf[MAX_PATH]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buf).parent_path();
}

} // namespace

NativeHidLoader::~NativeHidLoader() {
    Unload();
}

bool NativeHidLoader::TryLoad(const std::string& serial, std::string& outStatus) {
    if (IsLoaded()) {
        return true;
    }
    Unload();

    const std::filesystem::path dllPath = ExeDirPath() / L"pcm_ios_hid.dll";
    if (!std::filesystem::exists(dllPath)) {
        outStatus = "pcm_ios_hid.dll not built yet (using 8102 bridge / 8101 WDA)";
        return false;
    }

    HMODULE mod = ::LoadLibraryW(dllPath.c_str());
    if (!mod) {
        outStatus = "LoadLibrary(pcm_ios_hid.dll) failed err=" + std::to_string(::GetLastError());
        return false;
    }

    fnAbiVersion_ = reinterpret_cast<PcmHidAbiVersionFn>(::GetProcAddress(mod, "pcm_hid_abi_version"));
    fnCreate_ = reinterpret_cast<PcmHidCreateFn>(::GetProcAddress(mod, "pcm_hid_create"));
    fnConnect_ = reinterpret_cast<PcmHidConnectFn>(::GetProcAddress(mod, "pcm_hid_connect"));
    fnSendBatch_ = reinterpret_cast<PcmHidSendBatchFn>(::GetProcAddress(mod, "pcm_hid_send_batch"));
    fnReleaseAll_ = reinterpret_cast<PcmHidReleaseAllFn>(::GetProcAddress(mod, "pcm_hid_release_all"));
    fnDestroy_ = reinterpret_cast<PcmHidDestroyFn>(::GetProcAddress(mod, "pcm_hid_destroy"));

    if (!fnAbiVersion_ || !fnCreate_ || !fnConnect_ || !fnSendBatch_ || !fnReleaseAll_ || !fnDestroy_) {
        ::FreeLibrary(mod);
        module_ = nullptr;
        outStatus = "pcm_ios_hid.dll missing required ABI exports";
        return false;
    }

    const uint32_t ver = fnAbiVersion_();
    if (ver != kPcmNativeHidAbiVersion) {
        ::FreeLibrary(mod);
        module_ = nullptr;
        outStatus = "pcm_ios_hid.dll ABI mismatch (expected " + std::to_string(kPcmNativeHidAbiVersion) +
                    ", got " + std::to_string(ver) + ")";
        return false;
    }

    PcmHidHandle h = fnCreate_(serial.empty() ? nullptr : serial.c_str());
    if (!h) {
        ::FreeLibrary(mod);
        module_ = nullptr;
        outStatus = "pcm_hid_create returned null";
        return false;
    }

    module_ = static_cast<void*>(mod);
    handle_ = h;
    connected_ = false;
    outStatus = "pcm_ios_hid.dll loaded";
    return true;
}

void NativeHidLoader::Unload() {
    if (handle_ && fnReleaseAll_) {
        if (connected_) {
            fnReleaseAll_(handle_);
        }
    }
    if (handle_ && fnDestroy_) {
        fnDestroy_(handle_);
    }
    handle_ = nullptr;
    connected_ = false;
    fnAbiVersion_ = nullptr;
    fnCreate_ = nullptr;
    fnConnect_ = nullptr;
    fnSendBatch_ = nullptr;
    fnReleaseAll_ = nullptr;
    fnDestroy_ = nullptr;
    if (module_) {
        ::FreeLibrary(static_cast<HMODULE>(module_));
        module_ = nullptr;
    }
}

bool NativeHidLoader::Connect(std::string& outError) {
    if (!IsLoaded()) {
        outError = "Native HID DLL not loaded";
        return false;
    }
    char err[256]{};
    const int rc = fnConnect_(handle_, err, static_cast<int>(sizeof(err)));
    connected_ = (rc == 0);
    if (!connected_) {
        outError = err[0] ? err : "pcm_hid_connect failed";
    }
    return connected_;
}

bool NativeHidLoader::SendBatch(const std::vector<protocol::TouchPacket>& packets, std::string& outError) {
    if (!IsLoaded() || !connected_) {
        outError = "Native HID DLL not connected";
        return false;
    }
    if (packets.empty()) return true;

    static_assert(sizeof(protocol::TouchPacket) == sizeof(PcmNativeTouchPacket),
                  "TouchPacket and PcmNativeTouchPacket must stay ABI-identical");
    char err[256]{};
    const int rc = fnSendBatch_(
        handle_,
        reinterpret_cast<const PcmNativeTouchPacket*>(packets.data()),
        static_cast<uint32_t>(packets.size()),
        err,
        static_cast<int>(sizeof(err)));
    if (rc != 0) {
        connected_ = false;
        outError = err[0] ? err : "pcm_hid_send_batch failed";
        return false;
    }
    return true;
}

void NativeHidLoader::ReleaseAll() {
    if (IsLoaded() && connected_) {
        fnReleaseAll_(handle_);
    }
}

void NativeHidLoader::Disconnect() {
    if (IsLoaded()) {
        ReleaseAll();
        connected_ = false;
    }
}

} // namespace pcm::usb
