#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pcm::video {

struct DecodedFrameNV12 {
    uint32_t width = 0;
    uint32_t height = 0;
    bool fullRange = false;
    std::vector<uint8_t> yPlane;  // width * height bytes (tightly packed)
    std::vector<uint8_t> uvPlane; // width * (height / 2) bytes (tightly packed NV12)
};

// Low-latency Windows Media Foundation H.264 decoder (outputs tightly-packed NV12).
class H264Decoder {
public:
    H264Decoder();
    ~H264Decoder();

    H264Decoder(const H264Decoder&) = delete;
    H264Decoder& operator=(const H264Decoder&) = delete;

    bool Initialize(std::string& outError);
    void Shutdown();

    // Feeds one Annex-B access unit (SPS/PPS + slice) and produces 0 or more decoded frames.
    bool DecodeAccessUnit(
        const uint8_t* annexBData,
        size_t size,
        uint64_t ptsHundredNs,
        std::vector<DecodedFrameNV12>& outFrames,
        std::string& outError);

    void Flush();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace pcm::video
