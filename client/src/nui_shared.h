#pragma once

// The NUI host (prisonmp_nui.exe) and the game proxy share one file mapping:
// this header, then two BGRA frame buffers of kNuiMaxWidth x kNuiMaxHeight.
// The host fills the buffer the game is not reading, then publishes it by
// writing front and bumping serial. Control and input travel as text lines
// over a named pipe (see docs/architecture.md).

#include <cstddef>
#include <cstdint>

namespace prisonmp {

constexpr uint32_t kNuiFrameMagic = 0x49554E50; // "PNUI"
constexpr uint32_t kNuiFrameVersion = 1;
constexpr uint32_t kNuiMaxWidth = 3840;
constexpr uint32_t kNuiMaxHeight = 2160;
constexpr size_t kNuiHeaderBytes = 4096;
constexpr size_t kNuiBufferBytes = static_cast<size_t>(kNuiMaxWidth) * kNuiMaxHeight * 4;
constexpr size_t kNuiMappingBytes = kNuiHeaderBytes + 2 * kNuiBufferBytes;
// One pipe line at most: a JSON payload plus its framing words.
constexpr size_t kNuiMaxLineBytes = 80 * 1024;

struct NuiFrameHeader {
    uint32_t magic;
    uint32_t version;
    volatile long front;
    uint32_t width[2];
    uint32_t height[2];
    volatile long long serial;
};

} // namespace prisonmp
