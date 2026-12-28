#pragma once
#include <cstdint>

namespace sc64::ps2 {

bool menu_is_open();
void menu_set_open(bool open);
void menu_update(uint16_t raw_ps2_buttons);

// Native PS2 GS Hardware Overlay renderer (Sci-Fi Options Menu, 10s Video Confirm, Perf OSD, DS2 Prompts)
void menu_render_gs_overlay(int gs_w, int gs_h);

// Legacy RGBA32 helper used only for early boot status screens before gameplay starts
void menu_render_rgba32(uint32_t* fb, int width, int height);
void menu_draw_text(uint32_t* fb, int width, int height, int x, int y, const char* text, uint32_t abgr);

bool menu_bilinear_enabled();

} // namespace sc64::ps2
