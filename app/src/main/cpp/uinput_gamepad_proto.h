#pragma once

#include <cstdint>

namespace uinput_gamepad {

constexpr uint8_t PROTO_MAGIC = 0x55; // 'U'
constexpr uint8_t MAX_CONTROLLERS = 16;

enum Command : uint8_t {
    CMD_ALLOC = 1,
    CMD_UPDATE = 2,
    CMD_FREE = 3,
    CMD_SHUTDOWN = 4,
    CMD_MOUSE_REL = 5, // lsX = relX, lsY = relY
};

// Moonlight / Sunshine buttonFlags (matches platf::* in platform/common.h)
constexpr uint32_t BTN_FLAG_DPAD_UP = 0x0001;
constexpr uint32_t BTN_FLAG_DPAD_DOWN = 0x0002;
constexpr uint32_t BTN_FLAG_DPAD_LEFT = 0x0004;
constexpr uint32_t BTN_FLAG_DPAD_RIGHT = 0x0008;
constexpr uint32_t BTN_FLAG_START = 0x0010;
constexpr uint32_t BTN_FLAG_BACK = 0x0020;
constexpr uint32_t BTN_FLAG_LEFT_STICK = 0x0040;
constexpr uint32_t BTN_FLAG_RIGHT_STICK = 0x0080;
constexpr uint32_t BTN_FLAG_LEFT_BUTTON = 0x0100;
constexpr uint32_t BTN_FLAG_RIGHT_BUTTON = 0x0200;
constexpr uint32_t BTN_FLAG_HOME = 0x0400;
constexpr uint32_t BTN_FLAG_A = 0x1000;
constexpr uint32_t BTN_FLAG_B = 0x2000;
constexpr uint32_t BTN_FLAG_X = 0x4000;
constexpr uint32_t BTN_FLAG_Y = 0x8000;

#pragma pack(push, 1)
struct Packet {
    uint8_t magic;
    uint8_t cmd;
    uint8_t controller;
    uint8_t reserved;
    uint32_t buttonFlags;
    uint8_t lt;
    uint8_t rt;
    int16_t lsX;
    int16_t lsY;
    int16_t rsX;
    int16_t rsY;
};
#pragma pack(pop)

static_assert(sizeof(Packet) == 18, "Packet must be 18 bytes");

} // namespace uinput_gamepad
