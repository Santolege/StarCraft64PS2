#pragma once
#include <cstdint>

namespace sc64::ps2 {

bool menu_is_open();
void menu_set_open(bool open);
void menu_update(uint16_t raw_ps2_buttons);

// Renders either the full PS2 Overlay / Network Lobby Menu or a compact netplay badge
// directly into an RGBA32 framebuffer (width x height, 4 bytes/pixel).
void menu_render_rgba32(uint32_t* fb, int width, int height);
void menu_draw_text(uint32_t* fb, int width, int height, int x, int y, const char* text, uint32_t abgr);

// Video settings toggled from the PS2 menu
bool menu_bilinear_enabled();

} // namespace sc64::ps2
