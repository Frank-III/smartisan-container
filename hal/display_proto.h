#pragma once

#include <atomic>
#include <cstdint>

namespace smtdisplay {

constexpr uint32_t DISPLAY_MAGIC = 0x534D4450;  // "SMDP"
constexpr uint32_t MAX_WIDTH = 1440;
constexpr uint32_t MAX_HEIGHT = 3200;

struct DisplayShmHeader {
    uint32_t magic;
    uint32_t width;
    uint32_t height;
    uint32_t stride;               // bytes per row (width * 4)
    std::atomic<uint32_t> frame_seq;
    std::atomic<uint32_t> ready;   // 1 once guest composer attached
    uint32_t reserved[10];
    // Pixel buffer follows immediately at offset 64: RGBA_8888 (uint32_t per pixel, ABGR in little-endian).
};

static_assert(sizeof(DisplayShmHeader) == 64, "Header must be 64 bytes");

enum InputType : uint32_t {
    INPUT_TOUCH_DOWN = 1,
    INPUT_TOUCH_MOVE = 2,
    INPUT_TOUCH_UP = 3,
    INPUT_KEY_BACK = 10,
    INPUT_KEY_HOME = 11,
    INPUT_KEY_RECENTS = 12,
    INPUT_RESIZE = 20,
};

struct InputPacket {
    uint32_t type;
    int32_t x;       // or new width on INPUT_RESIZE
    int32_t y;       // or new height on INPUT_RESIZE
    int32_t param;   // pointer_id or keycode
};

}  // namespace smtdisplay
