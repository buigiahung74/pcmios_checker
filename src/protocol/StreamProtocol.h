#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace pcm::protocol {

// Little-endian wire magic tags.
inline constexpr uint32_t kVideoMagic = 0x564D4350u; // 'PCMV'
inline constexpr uint32_t kTouchMagic = 0x544D4350u; // 'PCMT'
inline constexpr uint32_t kTouchAckMagic = 0x4B434150u; // 'PACK'

enum class TouchAction : uint8_t {
    Down = 0,
    Move = 1,
    Up = 2,
    ReleaseAll = 3,
};

enum class VideoOrientation : uint8_t {
    Portrait = 0,
    LandscapeRight = 1,
    PortraitUpsideDown = 2,
    LandscapeLeft = 3,
};

#pragma pack(push, 1)
struct VideoFrameHeader {
    uint32_t magic;       // kVideoMagic
    uint16_t width;       // Encoded width in pixels
    uint16_t height;      // Encoded height in pixels
    uint32_t flags;       // bit0: keyframe, bit1: hasSpsPps, bits2..3: VideoOrientation
    uint32_t payloadSize; // Byte length of Annex-B H.264 payload
};

struct TouchPacket {
    uint32_t magic;    // kTouchMagic
    uint8_t fingerId;  // 0..9
    uint8_t action;    // TouchAction
    uint16_t reserved; // 0
    float xNorm;       // [0.0f, 1.0f]
    float yNorm;       // [0.0f, 1.0f]
};

struct TouchAckPacket {
    uint32_t magic;    // kTouchAckMagic
    uint8_t orient;    // UIInterfaceOrientation executed
    uint8_t success;   // 1 if synthesizeEvent succeeded
    uint16_t reserved;
    float ptX;         // executed X in iOS points
    float ptY;         // executed Y in iOS points
    float screenW;     // active screen width in iOS points
    float screenH;     // active screen height in iOS points
};
#pragma pack(pop)

static_assert(sizeof(VideoFrameHeader) == 16, "VideoFrameHeader must be 16 bytes");
static_assert(sizeof(TouchPacket) == 16, "TouchPacket must be 16 bytes");
static_assert(sizeof(TouchAckPacket) == 24, "TouchAckPacket must be 24 bytes");

inline bool IsKeyframe(const VideoFrameHeader& hdr) {
    return (hdr.flags & 0x1u) != 0;
}

inline VideoOrientation GetOrientation(const VideoFrameHeader& hdr) {
    return static_cast<VideoOrientation>((hdr.flags >> 2) & 0x3u);
}

inline TouchPacket MakeTouchPacket(uint8_t fingerId, TouchAction action, float xNorm, float yNorm) {
    if (xNorm < 0.0f) xNorm = 0.0f;
    if (xNorm > 1.0f) xNorm = 1.0f;
    if (yNorm < 0.0f) yNorm = 0.0f;
    if (yNorm > 1.0f) yNorm = 1.0f;

    TouchPacket pkt{};
    pkt.magic = kTouchMagic;
    pkt.fingerId = fingerId;
    pkt.action = static_cast<uint8_t>(action);
    pkt.reserved = 0;
    pkt.xNorm = xNorm;
    pkt.yNorm = yNorm;
    return pkt;
}

// Incremental stream parser for VideoFrameHeader + Annex-B payload over TCP.
class VideoStreamParser {
public:
    struct Frame {
        VideoFrameHeader header{};
        std::vector<uint8_t> payload;
    };

    void Reset() {
        buffer_.clear();
    }

    bool PushBytes(const uint8_t* data, size_t len, uint32_t maxPayloadBytes, std::vector<Frame>& outFrames) {
        if (len == 0) return true;
        buffer_.insert(buffer_.end(), data, data + len);

        size_t offset = 0;
        while (buffer_.size() - offset >= sizeof(VideoFrameHeader)) {
            VideoFrameHeader hdr{};
            std::memcpy(&hdr, buffer_.data() + offset, sizeof(VideoFrameHeader));

            if (hdr.magic != kVideoMagic) {
                // Re-sync by scanning forward for magic if stream got misaligned.
                ++offset;
                continue;
            }
            if (hdr.payloadSize == 0 || hdr.payloadSize > maxPayloadBytes || hdr.width == 0 || hdr.height == 0) {
                // Corrupt header; drop everything and signal protocol error.
                buffer_.clear();
                return false;
            }
            const size_t totalSize = sizeof(VideoFrameHeader) + static_cast<size_t>(hdr.payloadSize);
            if (buffer_.size() - offset < totalSize) {
                break; // Wait for more bytes
            }

            Frame frame;
            frame.header = hdr;
            frame.payload.assign(
                buffer_.data() + offset + sizeof(VideoFrameHeader),
                buffer_.data() + offset + totalSize);
            outFrames.push_back(std::move(frame));
            offset += totalSize;
        }

        if (offset > 0) {
            buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<ptrdiff_t>(offset));
        }
        return true;
    }

private:
    std::vector<uint8_t> buffer_;
};

// Coalesce Move packets per finger while evicting oldest queued Moves above maxQueuedMoves (preserving Down/Up/ReleaseAll).
inline void CoalesceTouchQueue(
    std::vector<TouchPacket>& queue,
    const std::vector<TouchPacket>& incoming,
    size_t maxQueuedMoves = 12) {
    constexpr size_t kMaxHardQueueSize = 512;
    const uint8_t moveAct = static_cast<uint8_t>(TouchAction::Move);
    const uint8_t releaseAllAct = static_cast<uint8_t>(TouchAction::ReleaseAll);

    size_t queuedMoves = 0;
    for (const auto& q : queue) {
        if (q.action == moveAct) ++queuedMoves;
    }

    for (const auto& ev : incoming) {
        if (ev.action == releaseAllAct) {
            queue.clear();
            queuedMoves = 0;
            queue.push_back(ev);
            continue;
        }
        if (ev.action == moveAct) {
            bool replaced = false;
            for (size_t i = queue.size(); i-- > 0;) {
                if (queue[i].action == releaseAllAct) {
                    break;
                }
                if (queue[i].fingerId == ev.fingerId) {
                    if (queue[i].action == moveAct) {
                        queue[i] = ev;
                        replaced = true;
                    }
                    break;
                }
            }
            if (replaced) continue;

            while (maxQueuedMoves > 0 && queuedMoves >= maxQueuedMoves) {
                auto it = std::find_if(queue.begin(), queue.end(), [&](const TouchPacket& p) {
                    return p.action == moveAct;
                });
                if (it == queue.end()) break;
                queue.erase(it);
                --queuedMoves;
            }
            ++queuedMoves;
        }
        if (queue.size() >= kMaxHardQueueSize) {
            auto it = std::find_if(queue.begin(), queue.end(), [&](const TouchPacket& p) {
                return p.action == moveAct;
            });
            if (it != queue.end()) {
                queue.erase(it);
                if (queuedMoves > 0) --queuedMoves;
            }
        }
        queue.push_back(ev);
    }
}

} // namespace pcm::protocol
