#pragma once

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

inline constexpr uint32_t kPcmNativeHidAbiVersion = 1u;

// Plain C-ABI mirror of pcm::protocol::TouchPacket (16 bytes) for zero-copy DLL handoff.
#pragma pack(push, 1)
struct PcmNativeTouchPacket {
    uint32_t magic;    // 'PCMT' (0x544D4350)
    uint8_t fingerId;  // 0=WASD, 1/9=Look, 2=Fire, 3..8=Tap/Swipe/Zoom, 9=Direct
    uint8_t action;    // 0=Down, 1=Move, 2=Up, 3=ReleaseAll
    uint16_t reserved; // bits 0..1 = VideoOrientation
    float xNorm;       // [0.0f, 1.0f]
    float yNorm;       // [0.0f, 1.0f]
};
#pragma pack(pop)

static_assert(sizeof(PcmNativeTouchPacket) == 16, "PcmNativeTouchPacket must match TouchPacket layout");

typedef void* PcmHidHandle;

// Exported symbol signatures expected from optional pcm_ios_hid.dll (Step 2 Rust/idevice backend).
typedef uint32_t(__cdecl* PcmHidAbiVersionFn)(void);
typedef PcmHidHandle(__cdecl* PcmHidCreateFn)(const char* serialUtf8);
typedef int(__cdecl* PcmHidConnectFn)(PcmHidHandle handle, char* errBuf, int errBufLen);
typedef int(__cdecl* PcmHidSendBatchFn)(
    PcmHidHandle handle,
    const PcmNativeTouchPacket* packets,
    uint32_t count,
    char* errBuf,
    int errBufLen);
typedef int(__cdecl* PcmHidReleaseAllFn)(PcmHidHandle handle);
typedef void(__cdecl* PcmHidDestroyFn)(PcmHidHandle handle);

#ifdef __cplusplus
}
#endif
