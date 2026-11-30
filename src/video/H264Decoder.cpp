#include "H264Decoder.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <icodecapi.h>
#include <codecapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace pcm::video {

namespace {

// Standard CLSID_CMSH264DecoderMFT from wmcodecdsp.h: {62CE7E72-4C71-4D20-B15D-452831A87D9D}
constexpr GUID kClsidMsH264DecoderMft = {
    0x62CE7E72, 0x4C71, 0x4D20, {0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D}
};

std::string HrHex(HRESULT hr) {
    char buf[32]{};
    snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(hr));
    return std::string(buf);
}

} // namespace

struct H264Decoder::Impl {
    bool mfStarted = false;
    bool streamActive = false;
    ComPtr<IMFTransform> mft;
    ComPtr<IMFSample> reusableInputSample;
    ComPtr<IMFMediaBuffer> reusableInputBuffer;
    DWORD reusableInputCapacity = 0;

    uint32_t codedWidth = 0;
    uint32_t codedHeight = 0;
    uint32_t visibleWidth = 0;
    uint32_t visibleHeight = 0;
    uint32_t cropX = 0;
    uint32_t cropY = 0;
    int32_t stride = 0;
    bool fullRange = false;
    DWORD outputBufferBytes = 0;

    bool ConfigureInputType() {
        ComPtr<IMFMediaType> inType;
        if (FAILED(MFCreateMediaType(&inType))) return false;
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        return SUCCEEDED(mft->SetInputType(0, inType.Get(), 0));
    }

    bool ConfigureOutputTypeNV12(std::string& outError) {
        for (DWORD idx = 0;; ++idx) {
            ComPtr<IMFMediaType> avail;
            HRESULT hr = mft->GetOutputAvailableType(0, idx, &avail);
            if (hr == MF_E_NO_MORE_TYPES) break;
            if (FAILED(hr)) continue;

            GUID sub{};
            if (SUCCEEDED(avail->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
                hr = mft->SetOutputType(0, avail.Get(), 0);
                if (FAILED(hr)) {
                    outError = "SetOutputType(NV12) failed: " + HrHex(hr);
                    return false;
                }

                UINT64 frameSize = 0;
                if (SUCCEEDED(avail->GetUINT64(MF_MT_FRAME_SIZE, &frameSize))) {
                    codedWidth = static_cast<uint32_t>(frameSize >> 32);
                    codedHeight = static_cast<uint32_t>(frameSize & 0xFFFFFFFFu);
                }

                UINT32 rawStride = 0;
                if (SUCCEEDED(avail->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride))) {
                    stride = static_cast<int32_t>(rawStride);
                } else {
                    stride = static_cast<int32_t>(codedWidth);
                }

                cropX = 0;
                cropY = 0;
                visibleWidth = codedWidth;
                visibleHeight = codedHeight;
                fullRange = false;
                UINT32 nomRange = 0;
                if (SUCCEEDED(avail->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &nomRange))) {
                    fullRange = (nomRange == MFNominalRange_0_255);
                }

                MFVideoArea area{};
                UINT32 blobSize = 0;
                if (SUCCEEDED(avail->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                             reinterpret_cast<UINT8*>(&area), sizeof(area), &blobSize)) &&
                    blobSize == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
                    cropX = static_cast<uint32_t>((std::max)(0, static_cast<int>(area.OffsetX.value)));
                    cropY = static_cast<uint32_t>((std::max)(0, static_cast<int>(area.OffsetY.value)));
                    visibleWidth = static_cast<uint32_t>(area.Area.cx);
                    visibleHeight = static_cast<uint32_t>(area.Area.cy);
                }

                MFT_OUTPUT_STREAM_INFO info{};
                if (SUCCEEDED(mft->GetOutputStreamInfo(0, &info))) {
                    outputBufferBytes = info.cbSize;
                }
                if (outputBufferBytes == 0 && codedWidth > 0 && codedHeight > 0) {
                    const uint32_t absStride = static_cast<uint32_t>(stride < 0 ? -stride : stride);
                    outputBufferBytes = absStride * codedHeight * 3 / 2;
                }
                return true;
            }
        }
        outError = "H.264 MFT does not expose NV12 output";
        return false;
    }

    bool DrainOutputs(std::vector<DecodedFrameNV12>& outFrames, std::string& outError) {
        for (;;) {
            if (outputBufferBytes == 0) {
                if (!ConfigureOutputTypeNV12(outError)) return false;
            }

            MFT_OUTPUT_STREAM_INFO streamInfo{};
            HRESULT hr = mft->GetOutputStreamInfo(0, &streamInfo);
            if (FAILED(hr)) {
                outError = "GetOutputStreamInfo failed: " + HrHex(hr);
                return false;
            }

            MFT_OUTPUT_DATA_BUFFER outBuf{};
            ComPtr<IMFSample> ownedSample;
            if ((streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) == 0) {
                if (FAILED(MFCreateSample(&ownedSample))) return false;
                ComPtr<IMFMediaBuffer> buf;
                const DWORD allocSize = (std::max)(outputBufferBytes, streamInfo.cbSize);
                if (FAILED(MFCreateMemoryBuffer(allocSize, &buf))) return false;
                ownedSample->AddBuffer(buf.Get());
                outBuf.pSample = ownedSample.Get();
            }

            DWORD status = 0;
            hr = mft->ProcessOutput(0, 1, &outBuf, &status);
            if (outBuf.pEvents) {
                outBuf.pEvents->Release();
                outBuf.pEvents = nullptr;
            }

            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
                return true;
            }
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!ConfigureOutputTypeNV12(outError)) return false;
                continue;
            }
            if (FAILED(hr)) {
                if (ownedSample == nullptr && outBuf.pSample != nullptr) {
                    outBuf.pSample->Release();
                }
                outError = "ProcessOutput failed: " + HrHex(hr);
                return false;
            }

            IMFSample* sample = outBuf.pSample;
            if (sample) {
                ComPtr<IMFMediaBuffer> buf;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf))) {
                    BYTE* ptr = nullptr;
                    DWORD maxLen = 0;
                    DWORD curLen = 0;
                    if (SUCCEEDED(buf->Lock(&ptr, &maxLen, &curLen)) && ptr != nullptr &&
                        visibleWidth > 1 && visibleHeight > 1 && codedHeight > 0) {
                        const uint32_t absStride = static_cast<uint32_t>(stride < 0 ? -stride : stride);
                        const uint32_t evenWidth = visibleWidth & ~1u;
                        const uint32_t evenHeight = visibleHeight & ~1u;
                        const size_t yPlaneOffset = static_cast<size_t>(cropY) * absStride + cropX;
                        const size_t uvBaseOffset = static_cast<size_t>(codedHeight) * absStride +
                                                    static_cast<size_t>(cropY / 2) * absStride + (cropX & ~1u);

                        if (evenWidth > 0 && evenHeight > 0 &&
                            uvBaseOffset + static_cast<size_t>(evenHeight / 2) * absStride <= curLen) {
                            DecodedFrameNV12 frame;
                            frame.width = evenWidth;
                            frame.height = evenHeight;
                            frame.fullRange = fullRange;
                            frame.yPlane.resize(static_cast<size_t>(evenWidth) * evenHeight);
                            frame.uvPlane.resize(static_cast<size_t>(evenWidth) * (evenHeight / 2));

                            for (uint32_t r = 0; r < evenHeight; ++r) {
                                std::memcpy(
                                    frame.yPlane.data() + static_cast<size_t>(r) * evenWidth,
                                    ptr + yPlaneOffset + static_cast<size_t>(r) * absStride,
                                    evenWidth);
                            }
                            for (uint32_t r = 0; r < evenHeight / 2; ++r) {
                                std::memcpy(
                                    frame.uvPlane.data() + static_cast<size_t>(r) * evenWidth,
                                    ptr + uvBaseOffset + static_cast<size_t>(r) * absStride,
                                    evenWidth);
                            }
                            outFrames.push_back(std::move(frame));
                        }
                        buf->Unlock();
                    }
                }
                if (ownedSample == nullptr) {
                    sample->Release();
                }
            }
        }
    }
};

H264Decoder::H264Decoder() : impl_(new Impl()) {}

H264Decoder::~H264Decoder() {
    Shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool H264Decoder::Initialize(std::string& outError) {
    Shutdown();

    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        outError = "MFStartup failed: " + HrHex(hr);
        return false;
    }
    impl_->mfStarted = true;

    hr = CoCreateInstance(kClsidMsH264DecoderMft, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&impl_->mft));
    if (FAILED(hr)) {
        outError = "CoCreateInstance(CMSH264DecoderMFT) failed: " + HrHex(hr);
        Shutdown();
        return false;
    }

    // Enable immediate low-latency decoding (no frame reordering queue).
    ComPtr<IMFAttributes> mftAttrs;
    if (SUCCEEDED(impl_->mft->GetAttributes(&mftAttrs))) {
        mftAttrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }
    ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(impl_->mft.As(&codecApi))) {
        VARIANT v{};
        VariantInit(&v);
        v.vt = VT_UI4;
        v.ulVal = 1;
        codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);
    }

    if (!impl_->ConfigureInputType()) {
        outError = "Failed to set H.264 input type on MFT";
        Shutdown();
        return false;
    }
    if (!impl_->ConfigureOutputTypeNV12(outError)) {
        Shutdown();
        return false;
    }

    impl_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    impl_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    impl_->streamActive = true;
    return true;
}

void H264Decoder::Shutdown() {
    if (!impl_) return;
    if (impl_->mft && impl_->streamActive) {
        impl_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        impl_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        impl_->streamActive = false;
    }
    impl_->reusableInputSample.Reset();
    impl_->reusableInputBuffer.Reset();
    impl_->reusableInputCapacity = 0;
    impl_->mft.Reset();
    if (impl_->mfStarted) {
        MFShutdown();
        impl_->mfStarted = false;
    }
    impl_->codedWidth = 0;
    impl_->codedHeight = 0;
    impl_->visibleWidth = 0;
    impl_->visibleHeight = 0;
    impl_->outputBufferBytes = 0;
}

bool H264Decoder::DecodeAccessUnit(
    const uint8_t* annexBData,
    size_t size,
    uint64_t ptsHundredNs,
    std::vector<DecodedFrameNV12>& outFrames,
    std::string& outError) {
    if (!impl_->mft) {
        outError = "H264Decoder not initialized";
        return false;
    }
    if (!annexBData || size == 0) return true;

    const DWORD reqSize = static_cast<DWORD>(size);
    if (!impl_->reusableInputSample) {
        HRESULT hr = MFCreateSample(&impl_->reusableInputSample);
        if (FAILED(hr)) {
            outError = "MFCreateSample failed: " + HrHex(hr);
            return false;
        }
    }
    if (!impl_->reusableInputBuffer || impl_->reusableInputCapacity < reqSize) {
        impl_->reusableInputSample->RemoveAllBuffers();
        impl_->reusableInputBuffer.Reset();
        const DWORD allocBytes = (std::max)(reqSize, static_cast<DWORD>(128 * 1024));
        HRESULT hr = MFCreateMemoryBuffer(allocBytes, &impl_->reusableInputBuffer);
        if (FAILED(hr)) {
            outError = "MFCreateMemoryBuffer failed: " + HrHex(hr);
            return false;
        }
        impl_->reusableInputCapacity = allocBytes;
        impl_->reusableInputSample->AddBuffer(impl_->reusableInputBuffer.Get());
    }

    BYTE* dst = nullptr;
    HRESULT hr = impl_->reusableInputBuffer->Lock(&dst, nullptr, nullptr);
    if (FAILED(hr)) {
        outError = "Input buffer Lock failed: " + HrHex(hr);
        return false;
    }
    std::memcpy(dst, annexBData, size);
    impl_->reusableInputBuffer->Unlock();
    impl_->reusableInputBuffer->SetCurrentLength(reqSize);
    impl_->reusableInputSample->SetSampleTime(static_cast<LONGLONG>(ptsHundredNs));

    hr = impl_->mft->ProcessInput(0, impl_->reusableInputSample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        if (!impl_->DrainOutputs(outFrames, outError)) return false;
        hr = impl_->mft->ProcessInput(0, impl_->reusableInputSample.Get(), 0);
    }
    if (FAILED(hr)) {
        outError = "ProcessInput failed: " + HrHex(hr);
        return false;
    }

    return impl_->DrainOutputs(outFrames, outError);
}

void H264Decoder::Flush() {
    if (impl_ && impl_->mft) {
        impl_->mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
}

} // namespace pcm::video
