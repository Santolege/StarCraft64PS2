#pragma once
#include <cstdint>

namespace sc64::ps2 {

enum class Ds2Icon : uint8_t {
    Cross = 0,
    Circle,
    Square,
    Triangle,
    L1,
    R1,
    L2,
    R2,
    Start,
    Select,
    DPad,
    LStick,
};

// Native PS2 GS hardware UTF-8 text renderer (ASCII + Russian/Ukrainian Cyrillic: Ёё Іі Її Єє Ґґ).
// Renders crisp pixel-aligned glyphs with optional 1px drop shadow directly via GS hardware quads.
void gs_hw_draw_text_utf8(float x, float y, float scale, const char* utf8,
                          uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255, bool shadow = true);

float gs_hw_measure_text_utf8(float scale, const char* utf8);

// Renders classic DualShock 2 colored button icons directly on GS hardware:
// Cross (blue), Circle (red), Square (pink), Triangle (green), plus shoulder/system pills.
// Returns horizontal advance width in pixels.
float gs_hw_draw_ds2_icon(float x, float y, float size, Ds2Icon icon);

} // namespace sc64::ps2
