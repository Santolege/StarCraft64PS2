#pragma once
#include <cstdint>

namespace sc64::ps2 {

// Standard N64 controller button bitmask (matching libultra CONT_*).
constexpr uint16_t N64_C_RIGHT = 0x0001;
constexpr uint16_t N64_C_LEFT  = 0x0002;
constexpr uint16_t N64_C_DOWN  = 0x0004;
constexpr uint16_t N64_C_UP    = 0x0008;
constexpr uint16_t N64_R       = 0x0010;
constexpr uint16_t N64_L       = 0x0020;
constexpr uint16_t N64_D_RIGHT = 0x0100;
constexpr uint16_t N64_D_LEFT  = 0x0200;
constexpr uint16_t N64_D_DOWN  = 0x0400;
constexpr uint16_t N64_D_UP    = 0x0800;
constexpr uint16_t N64_START   = 0x1000;
constexpr uint16_t N64_Z       = 0x2000;
constexpr uint16_t N64_B       = 0x4000;
constexpr uint16_t N64_A       = 0x8000;

struct PadState {
    uint16_t n64_buttons = 0;
    int8_t stick_x = 0; // -127..127
    int8_t stick_y = 0; // -127..127 (up positive for N64)
    uint16_t raw_ps2_buttons = 0; // active-high PS2 button bitmask
    bool connected = false;
};

struct InputSettings {
    uint32_t magic = 0x494E5031u; // "INP1"
    uint8_t sensitivity = 100;    // 50..200 (%)
    uint8_t acceleration = 20;    // 0..100 (%)
    uint8_t deadzone = 16;        // 4..40
    uint8_t button_preset = 0;    // 0=Standard, 1=Swap A/B, 2=RTS Triggers
    uint8_t invert_x = 0;
    uint8_t invert_y = 0;
    uint8_t rumble = 1;
    uint8_t reserved = 0;
};

void input_init(bool pad_loaded, bool mouse_loaded = false, bool kbd_loaded = false);
void input_poll();
PadState input_get_local(int port); // port 0 or 1

InputSettings input_get_settings();
void input_set_settings(const InputSettings& s);
void input_reset_settings();
bool input_load_settings();
bool input_save_settings();

// Real DualShock 2 vibration mapped from N64 Rumble Pak!
void input_set_rumble(int player, bool on);
bool input_rumble_enabled();
void input_set_rumble_enabled(bool enabled);

// Called by N64ModernRuntime input callback (integrates local pads + USB mouse/kbd + PS2 Netplay!)
bool input_get_n64(int player, uint16_t* buttons, float* x, float* y);
bool input_is_connected(int player);

} // namespace sc64::ps2
