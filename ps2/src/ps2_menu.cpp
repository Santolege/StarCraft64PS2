// Stage 4.6/4.7/4.9/4.10: Native PlayStation 2 Sci-Fi Options Menu, 10s Video-Mode Confirmation,
// Performance OSD, and DualShock 2 Context Button Prompt Bar rendered directly on PS2 GS hardware.
#include "ps2_menu.hpp"
#include "ps2_config.hpp"
#include "ps2_flash.hpp"
#include "ps2_font.hpp"
#include "ps2_gs_backend.hpp"
#include "ps2_input.hpp"
#include "ps2_net.hpp"
#include "ps2_rom.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <libpad.h>
#include <malloc.h>

namespace sc64::ps2 {

namespace {

using Clock = std::chrono::steady_clock;

enum class MenuPage : uint8_t {
    Root = 0,
    Graphics,
    Display,
    Controls,
    Audio,
    Gameplay,
    MemoryCard,
    Network,
    SystemInfo,
    About,
};

std::atomic<bool> g_open{false};
uint16_t g_prev_btns = 0;
MenuPage g_page = MenuPage::Root;
int g_cursor = 0;
int g_root_cursor = 0;
int g_ip_octet = 0;
uint32_t g_anim_tick = 0;

// 10-second safe video mode confirmation state
bool g_vid_confirm_active = false;
VideoModeId g_vid_prev_mode = VideoModeId::Ntsc480i;
Clock::time_point g_vid_confirm_start{};

// Live FPS tracker for Performance OSD
Clock::time_point g_osd_last{};
uint32_t g_osd_frames = 0;
float g_osd_fps = 0.0f;

// Legacy 5x7 font only for early boot RGBA32 status screen
static const uint8_t BOOT_FONT5X7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
};

int page_item_count(MenuPage p) {
    switch (p) {
        case MenuPage::Root:       return 11;
        case MenuPage::Graphics:   return 8;
        case MenuPage::Display:    return 8;
        case MenuPage::Controls:   return 9;
        case MenuPage::Audio:      return 2;
        case MenuPage::Gameplay:   return 1;
        case MenuPage::MemoryCard: return 2;
        case MenuPage::Network:    return 5;
        case MenuPage::SystemInfo: return 1;
        case MenuPage::About:      return 1;
    }
    return 1;
}

const char* page_title(MenuPage p) {
    switch (p) {
        case MenuPage::Root:       return "PLAYSTATION 2 OPTIONS";
        case MenuPage::Graphics:   return "OPTIONS / GRAPHICS";
        case MenuPage::Display:    return "OPTIONS / DISPLAY";
        case MenuPage::Controls:   return "OPTIONS / CONTROLS";
        case MenuPage::Audio:      return "OPTIONS / AUDIO";
        case MenuPage::Gameplay:   return "OPTIONS / GAMEPLAY";
        case MenuPage::MemoryCard: return "OPTIONS / MEMORY CARD";
        case MenuPage::Network:    return "OPTIONS / NETWORK";
        case MenuPage::SystemInfo: return "OPTIONS / SYSTEM INFORMATION";
        case MenuPage::About:      return "OPTIONS / ABOUT";
    }
    return "PLAYSTATION 2 OPTIONS";
}

void start_video_confirm(VideoModeId prev_mode, VideoModeId new_mode, int8_t off_x, int8_t off_y) {
    g_vid_prev_mode = prev_mode;
    g_vid_confirm_start = Clock::now();
    g_vid_confirm_active = true;
    gs_backend_apply_video_mode(new_mode, off_x, off_y);
}

void draw_scifi_panel(float x0, float y0, float x1, float y1, const char* title) {
    // Deep cosmic translucent backdrop + Terran metallic steel bezel + cyan accent strips
    gs_hw_draw_solid(x0, y0, x1, y1, 8, 14, 24, 232, true);
    gs_hw_draw_rect_outline(x0, y0, x1, y1, 2.0f, 64, 118, 168, 255);
    gs_hw_draw_rect_outline(x0 + 3.0f, y0 + 3.0f, x1 - 3.0f, y1 - 3.0f, 1.0f, 36, 64, 96, 220);

    // Header metallic bar
    gs_hw_draw_solid(x0 + 2.0f, y0 + 2.0f, x1 - 2.0f, y0 + 30.0f, 18, 38, 64, 245, true);
    gs_hw_draw_solid(x0 + 2.0f, y0 + 30.0f, x1 - 2.0f, y0 + 32.0f, 72, 192, 255, 255, false);

    // Corner rivets
    gs_hw_draw_solid(x0 + 6.0f, y0 + 6.0f, x0 + 10.0f, y0 + 10.0f, 110, 210, 255, 255, false);
    gs_hw_draw_solid(x1 - 10.0f, y0 + 6.0f, x1 - 6.0f, y0 + 10.0f, 110, 210, 255, 255, false);

    gs_hw_draw_text_utf8(x0 + 18.0f, y0 + 9.0f, 2.0f, title, 120, 224, 255, 255, true);
}

void draw_menu_row(float x0, float x1, float y, bool selected, const char* label, const char* value = nullptr) {
    if (selected) {
        const uint8_t pulse = static_cast<uint8_t>(28 + ((g_anim_tick >> 2) & 15));
        gs_hw_draw_solid(x0 + 10.0f, y - 3.0f, x1 - 10.0f, y + 19.0f, 22, pulse + 36, pulse + 72, 220, true);
        gs_hw_draw_rect_outline(x0 + 10.0f, y - 3.0f, x1 - 10.0f, y + 19.0f, 1.0f, 88, 200, 255, 255);
        gs_hw_draw_solid(x0 + 12.0f, y - 1.0f, x0 + 16.0f, y + 17.0f, 96, 224, 255, 255, false);
    }
    const uint8_t r = selected ? 255 : 196;
    const uint8_t g = selected ? 255 : 212;
    const uint8_t b = selected ? 255 : 228;
    gs_hw_draw_text_utf8(x0 + 22.0f, y + 1.0f, 1.6f, label, r, g, b, 255, true);
    if (value && value[0]) {
        const float vw = gs_hw_measure_text_utf8(1.6f, value);
        gs_hw_draw_text_utf8(x1 - 22.0f - vw, y + 1.0f, 1.6f, value,
                             selected ? 110 : 120, selected ? 245 : 200, selected ? 175 : 230, 255, true);
    }
}

void draw_perf_osd(int gs_w, int gs_h) {
    const auto& cfg = config_get();
    if (!cfg.perf_osd) return;
    const auto vs = gs_backend_get_vram_stats();
    struct mallinfo mi = mallinfo();
    const uint64_t th = vs.tex_hits, tm = vs.tex_misses;
    const unsigned hit_pct = (th + tm) ? unsigned((th * 100ULL) / (th + tm)) : 100u;

    const float sc = (cfg.hud_scale == HudScale::Small) ? 1.1f :
                     (cfg.hud_scale == HudScale::Large) ? 1.6f : 1.3f;
    const float margin = static_cast<float>(gs_w) * (100.0f - float(cfg.safe_area_pct)) * 0.005f;
    const float x = margin + 8.0f;
    const float y = static_cast<float>(gs_h) * (100.0f - float(cfg.safe_area_pct)) * 0.005f + 6.0f;
    char l1[96], l2[96];
    std::snprintf(l1, sizeof(l1), "FPS:%4.1f | %s | %s",
                  g_osd_fps, config_preset_name(cfg.preset), config_videomode_name(vs.mode));
    std::snprintf(l2, sizeof(l2), "VRAM:%u/%uKB TEX:%u%% RAM:%uKB",
                  vs.arena_used_kb, vs.arena_total_kb, hit_pct, unsigned(mi.uordblks / 1024));
    const float bw = std::max(gs_hw_measure_text_utf8(sc, l1), gs_hw_measure_text_utf8(sc, l2)) + 14.0f;
    const float bh = 22.0f * sc;
    gs_hw_draw_solid(x, y, x + bw, y + bh, 6, 12, 20, 185, true);
    gs_hw_draw_rect_outline(x, y, x + bw, y + bh, 1.0f, 64, 160, 220, 220);
    gs_hw_draw_text_utf8(x + 7.0f, y + 3.0f * sc, sc, l1, 110, 240, 180, 255, true);
    gs_hw_draw_text_utf8(x + 7.0f, y + 12.0f * sc, sc, l2, 160, 210, 245, 255, true);
}

void draw_prompt_bar(int gs_w, int gs_h) {
    const auto& cfg = config_get();
    if (!cfg.show_prompt_bar || cfg.prompt_style == PromptStyle::OriginalN64) return;
    const float sc = (cfg.hud_scale == HudScale::Small) ? 1.0f :
                     (cfg.hud_scale == HudScale::Large) ? 1.45f : 1.2f;
    const float bh = 16.0f * sc;
    const float y0 = static_cast<float>(gs_h) - bh - 4.0f;
    const float x0 = 18.0f;
    const float x1 = static_cast<float>(gs_w) - 18.0f;
    gs_hw_draw_solid(x0, y0, x1, y0 + bh, 6, 12, 20, 170, true);
    gs_hw_draw_rect_outline(x0, y0, x1, y0 + bh, 1.0f, 56, 110, 160, 190);

    float cx = x0 + 8.0f;
    const float iy = y0 + 2.0f * sc;
    const float ty = y0 + 4.5f * sc;
    const float isz = 12.0f * sc;

    const auto icfg = input_get_settings();
    const bool swap_ab = (icfg.button_preset == 1);
    cx += gs_hw_draw_ds2_icon(cx, iy, isz, swap_ab ? Ds2Icon::Circle : Ds2Icon::Cross);
    gs_hw_draw_text_utf8(cx, ty, sc, "SELECT  ", 220, 235, 250, 255, true);
    cx += gs_hw_measure_text_utf8(sc, "SELECT  ");

    cx += gs_hw_draw_ds2_icon(cx, iy, isz, swap_ab ? Ds2Icon::Cross : Ds2Icon::Circle);
    gs_hw_draw_text_utf8(cx, ty, sc, "ORDER  ", 220, 235, 250, 255, true);
    cx += gs_hw_measure_text_utf8(sc, "ORDER  ");

    cx += gs_hw_draw_ds2_icon(cx, iy, isz, Ds2Icon::L1);
    cx += gs_hw_draw_ds2_icon(cx, iy, isz, Ds2Icon::R1);
    gs_hw_draw_text_utf8(cx, ty, sc, "GROUP  ", 220, 235, 250, 255, true);
    cx += gs_hw_measure_text_utf8(sc, "GROUP  ");

    cx += gs_hw_draw_ds2_icon(cx, iy, isz, Ds2Icon::Select);
    gs_hw_draw_text_utf8(cx, ty, sc, "+R3 PS2 OPTIONS", 120, 215, 255, 255, true);
}

void draw_video_confirm_modal(int gs_w, int gs_h) {
    if (!g_vid_confirm_active) return;
    const auto elapsed_s = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - g_vid_confirm_start).count();
    const int rem = 10 - int(elapsed_s);
    const float w = 440.0f, h = 112.0f;
    const float x0 = (float(gs_w) - w) * 0.5f;
    const float y0 = (float(gs_h) - h) * 0.5f;
    draw_scifi_panel(x0, y0, x0 + w, y0 + h, "CONFIRM VIDEO MODE");
    char msg[80];
    std::snprintf(msg, sizeof(msg), "KEEP %s? (%ds)",
                  config_videomode_name(config_get().video_mode), rem > 0 ? rem : 0);
    gs_hw_draw_text_utf8(x0 + 22.0f, y0 + 44.0f, 1.6f, msg, 255, 240, 140, 255, true);
    float cx = x0 + 22.0f;
    cx += gs_hw_draw_ds2_icon(cx, y0 + 74.0f, 16.0f, Ds2Icon::Cross);
    gs_hw_draw_text_utf8(cx + 2.0f, y0 + 77.0f, 1.5f, "KEEP MODE    ", 120, 255, 160, 255, true);
    cx += gs_hw_measure_text_utf8(1.5f, "KEEP MODE    ") + 4.0f;
    cx += gs_hw_draw_ds2_icon(cx, y0 + 74.0f, 16.0f, Ds2Icon::Circle);
    gs_hw_draw_text_utf8(cx + 2.0f, y0 + 77.0f, 1.5f, "REVERT", 255, 130, 130, 255, true);
}

} // namespace

bool menu_is_open() { return g_open.load(); }
void menu_set_open(bool open) {
    g_open.store(open);
    if (open) { g_page = MenuPage::Root; g_cursor = g_root_cursor; }
}
bool menu_bilinear_enabled() {
    return config_get().filter_mode != FilterMode::Nearest;
}

void menu_draw_text(uint32_t* fb, int width, int height, int x, int y, const char* text, uint32_t abgr) {
    while (*text) {
        char c = *text++;
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (c < 32 || c > 95) c = '?';
        const uint8_t* col = BOOT_FONT5X7[c - 32];
        for (int cx = 0; cx < 5; ++cx) {
            uint8_t bits = col[cx];
            for (int cy = 0; cy < 7; ++cy) {
                if (bits & (1u << cy)) {
                    int px = x + cx, py = y + cy;
                    if (px >= 0 && px < width && py >= 0 && py < height) fb[py * width + px] = abgr;
                }
            }
        }
        x += 6;
    }
}

void menu_render_rgba32(uint32_t*, int, int) {
    // All Stage 4 menus and overlays now render natively on PS2 GS hardware via menu_render_gs_overlay()!
}

void menu_update(uint16_t raw_ps2_buttons) {
    ++g_anim_tick;
    const uint16_t pressed = static_cast<uint16_t>(raw_ps2_buttons & ~g_prev_btns);
    g_prev_btns = raw_ps2_buttons;

    // Handle active 10-second Video Mode confirmation dialog first!
    if (g_vid_confirm_active) {
        const auto elapsed_s = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - g_vid_confirm_start).count();
        if (pressed & PAD_CROSS) {
            g_vid_confirm_active = false;
            config_save();
            return;
        }
        if ((pressed & PAD_CIRCLE) || elapsed_s >= 10) {
            g_vid_confirm_active = false;
            Ps2Config c = config_get();
            c.video_mode = g_vid_prev_mode;
            config_set(c);
            gs_backend_apply_video_mode(c.video_mode, c.offset_x, c.offset_y);
            return;
        }
        return;
    }

    // Toggle PlayStation 2 Options Menu with SELECT + R3 (or SELECT + L3)
    if ((raw_ps2_buttons & PAD_SELECT) && (pressed & (PAD_R3 | PAD_L3))) {
        const bool now_open = !g_open.load();
        g_open.store(now_open);
        if (now_open) { g_page = MenuPage::Root; g_cursor = g_root_cursor; }
        return;
    }
    if (!g_open.load()) return;

    const int n = page_item_count(g_page);
    if (pressed & PAD_UP)   g_cursor = (g_cursor + n - 1) % n;
    if (pressed & PAD_DOWN) g_cursor = (g_cursor + 1) % n;

    if (pressed & PAD_CIRCLE) {
        if (g_page == MenuPage::Root) {
            g_open.store(false);
        } else {
            g_page = MenuPage::Root;
            g_cursor = g_root_cursor;
        }
        return;
    }

    Ps2Config c = config_get();
    bool cfg_changed = false;
    const int dir = (pressed & PAD_RIGHT) ? 1 : ((pressed & PAD_LEFT) ? -1 : 0);

    if (g_page == MenuPage::Root) {
        if (pressed & PAD_CROSS) {
            g_root_cursor = g_cursor;
            switch (g_cursor) {
                case 0: g_page = MenuPage::Graphics;   g_cursor = 0; break;
                case 1: g_page = MenuPage::Display;    g_cursor = 0; break;
                case 2: g_page = MenuPage::Controls;   g_cursor = 0; break;
                case 3: g_page = MenuPage::Audio;      g_cursor = 0; break;
                case 4: g_page = MenuPage::Gameplay;   g_cursor = 0; break;
                case 5: g_page = MenuPage::MemoryCard; g_cursor = 0; break;
                case 6: g_page = MenuPage::Network;    g_cursor = 0; break;
                case 7: g_page = MenuPage::SystemInfo; g_cursor = 0; break;
                case 8: g_page = MenuPage::About;      g_cursor = 0; break;
                case 9:
                    config_reset_defaults();
                    input_reset_settings();
                    input_save_settings();
                    config_save();
                    {
                        const auto& nc = config_get();
                        gs_backend_apply_video_mode(nc.video_mode, nc.offset_x, nc.offset_y);
                    }
                    break;
                case 10: g_open.store(false); break;
            }
        }
        return;
    }

    if (g_page == MenuPage::Graphics) {
        if (dir != 0 || (pressed & PAD_CROSS)) {
            const int step = (dir != 0) ? dir : 1;
            switch (g_cursor) {
                case 0: {
                    const auto prev_m = c.video_mode;
                    const auto next_p = GraphicsPreset((int(c.preset) + 3 + step) % 3);
                    config_apply_preset(next_p);
                    config_save();
                    const auto& nc = config_get();
                    if (nc.video_mode != prev_m) {
                        gs_backend_apply_video_mode(nc.video_mode, nc.offset_x, nc.offset_y);
                    }
                    return;
                }
                case 1: c.filter_mode = FilterMode((int(c.filter_mode) + 4 + step) % 4); cfg_changed = true; break;
                case 2: c.fog_filter = FogFilterMode((int(c.fog_filter) + 3 + step) % 3); cfg_changed = true; break;
                case 3: c.enhanced_effects ^= 1u; cfg_changed = true; break;
                case 4: c.enhanced_fonts ^= 1u; cfg_changed = true; break;
                case 5: c.hud_scale = HudScale((int(c.hud_scale) + 3 + step) % 3); cfg_changed = true; break;
                case 6: c.hw_renderer ^= 1u; cfg_changed = true; break;
                case 7: c.perf_osd ^= 1u; cfg_changed = true; break;
            }
        }
    } else if (g_page == MenuPage::Display) {
        if (dir != 0 || (pressed & PAD_CROSS)) {
            const int step = (dir != 0) ? dir : 1;
            switch (g_cursor) {
                case 0: {
                    const VideoModeId prev = c.video_mode;
                    c.video_mode = VideoModeId((int(c.video_mode) + 4 + step) % 4);
                    config_set(c);
                    start_video_confirm(prev, c.video_mode, c.offset_x, c.offset_y);
                    return;
                }
                case 1: c.aspect_mode = AspectMode((int(c.aspect_mode) + 2 + step) % 2); cfg_changed = true; break;
                case 2: c.offset_x = int8_t(c.offset_x + step * 2); cfg_changed = true; break;
                case 3: c.offset_y = int8_t(c.offset_y + step * 2); cfg_changed = true; break;
                case 4: c.overscan_pct = uint8_t(int(c.overscan_pct) + step); cfg_changed = true; break;
                case 5: c.safe_area_pct = uint8_t(int(c.safe_area_pct) + step); cfg_changed = true; break;
                case 6: c.brightness_pct = uint8_t(int(c.brightness_pct) + step * 2); cfg_changed = true; break;
                case 7: c.flicker_filter ^= 1u; cfg_changed = true; break;
            }
        }
    } else if (g_page == MenuPage::Controls) {
        auto icfg = input_get_settings();
        bool icfg_changed = false;
        const int step = (dir != 0) ? dir : ((pressed & PAD_CROSS) ? 1 : 0);
        if (step != 0) {
            switch (g_cursor) {
                case 0: icfg.button_preset = uint8_t((icfg.button_preset + 3 + step) % 3); icfg_changed = true; break;
                case 1: icfg.sensitivity = uint8_t(int(icfg.sensitivity) + step * 10); icfg_changed = true; break;
                case 2: icfg.acceleration = uint8_t(int(icfg.acceleration) + step * 10); icfg_changed = true; break;
                case 3: icfg.deadzone = uint8_t(int(icfg.deadzone) + step * 2); icfg_changed = true; break;
                case 4: icfg.invert_x ^= 1u; icfg_changed = true; break;
                case 5: icfg.invert_y ^= 1u; icfg_changed = true; break;
                case 6: input_set_rumble_enabled(!input_rumble_enabled()); input_save_settings(); break;
                case 7: c.prompt_style = PromptStyle((int(c.prompt_style) + 3 + step) % 3); cfg_changed = true; break;
                case 8: c.show_prompt_bar ^= 1u; cfg_changed = true; break;
            }
        }
        if (icfg_changed) {
            input_set_settings(icfg);
            input_save_settings();
        }
    } else if (g_page == MenuPage::Audio) {
        const int step = (dir != 0) ? dir : ((pressed & PAD_CROSS) ? 1 : 0);
        if (step != 0) {
            if (g_cursor == 0) {
                int v = int(c.master_volume) + step * 5;
                if (v < 0) v = 0; if (v > 100) v = 100;
                c.master_volume = uint8_t(v);
                cfg_changed = true;
            } else if (g_cursor == 1) {
                c.audio_mono ^= 1u;
                cfg_changed = true;
            }
        }
    } else if (g_page == MenuPage::MemoryCard) {
        if (pressed & PAD_CROSS) {
            if (g_cursor == 0) config_save();
            else if (g_cursor == 1) {
                config_load();
                const auto& nc = config_get();
                gs_backend_apply_video_mode(nc.video_mode, nc.offset_x, nc.offset_y);
            }
        }
    } else if (g_page == MenuPage::Network) {
        auto& ncfg = net_config();
        if (g_cursor == 2) {
            if (pressed & PAD_LEFT)  g_ip_octet = (g_ip_octet + 3) % 4;
            if (pressed & PAD_RIGHT) g_ip_octet = (g_ip_octet + 1) % 4;
            if (pressed & PAD_R1)    ncfg.peer_ip[g_ip_octet] = uint8_t(ncfg.peer_ip[g_ip_octet] + 1);
            if (pressed & PAD_L1)    ncfg.peer_ip[g_ip_octet] = uint8_t(ncfg.peer_ip[g_ip_octet] - 1);
            if (pressed & PAD_R2)    ncfg.peer_ip[g_ip_octet] = uint8_t(ncfg.peer_ip[g_ip_octet] + 10);
            if (pressed & PAD_L2)    ncfg.peer_ip[g_ip_octet] = uint8_t(ncfg.peer_ip[g_ip_octet] - 10);
        } else if (g_cursor == 3) {
            if (pressed & PAD_LEFT  && ncfg.input_delay > 1) --ncfg.input_delay;
            if (pressed & PAD_RIGHT && ncfg.input_delay < 6) ++ncfg.input_delay;
        }
        if (pressed & PAD_CROSS) {
            switch (g_cursor) {
                case 0: net_host_start(); break;
                case 1: net_lan_scan(); break;
                case 2: net_save_config(); net_join_start(ncfg.peer_ip); break;
                case 3: net_save_config(); break;
                case 4: net_disconnect(); break;
            }
        }
    }

    if (cfg_changed) {
        config_set(c);
        config_save();
        const auto& nc = config_get();
        gs_backend_apply_video_mode(nc.video_mode, nc.offset_x, nc.offset_y);
    }
}

void menu_render_gs_overlay(int gs_w, int gs_h) {
    // Update live OSD FPS counter (~2x/sec)
    ++g_osd_frames;
    const auto now = Clock::now();
    if (g_osd_last.time_since_epoch().count() == 0) g_osd_last = now;
    const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_osd_last).count();
    if (dt_ms >= 500) {
        g_osd_fps = float(g_osd_frames) * 1000.0f / float(dt_ms);
        g_osd_frames = 0;
        g_osd_last = now;
    }

    // 1. Always render Performance OSD when enabled
    draw_perf_osd(gs_w, gs_h);

    // 2. When menu is closed: render Netplay badge, DS2 Prompt Bar, and/or 10s Video Confirm modal
    if (!g_open.load()) {
        const auto st = net_get_stats();
        if (st.state == NetState::InMatch) {
            char badge[64];
            std::snprintf(badge, sizeof(badge), "NET %s %ums%s",
                          st.is_host ? "P1" : "P2", st.rtt_ms,
                          st.desync_detected ? " DESYNC!" : "");
            gs_hw_draw_solid(8.0f, 8.0f, 220.0f, 26.0f, 6, 12, 20, 190, true);
            gs_hw_draw_text_utf8(14.0f, 12.0f, 1.3f, badge,
                                 st.desync_detected ? 255 : 80, st.desync_detected ? 70 : 255, 110, 255, true);
        }
        draw_prompt_bar(gs_w, gs_h);
        draw_video_confirm_modal(gs_w, gs_h);
        return;
    }

    // 3. Full Sci-Fi PLAYSTATION 2 OPTIONS overlay
    const float pad_x = (gs_w >= 600) ? 46.0f : 22.0f;
    const float pad_y = 28.0f;
    const float x0 = pad_x, y0 = pad_y;
    const float x1 = float(gs_w) - pad_x, y1 = float(gs_h) - pad_y;
    draw_scifi_panel(x0, y0, x1, y1, page_title(g_page));

    const auto& c = config_get();
    const float row_y0 = y0 + 44.0f;
    const float row_step = 26.0f;
    char val[80];

    if (g_page == MenuPage::Root) {
        const char* items[11] = {
            "1. GRAPHICS",
            "2. DISPLAY",
            "3. CONTROLS",
            "4. AUDIO",
            "5. GAMEPLAY",
            "6. MEMORY CARD",
            "7. NETWORK",
            "8. SYSTEM INFORMATION",
            "9. ABOUT",
            "10. RESTORE DEFAULTS",
            "11. RETURN TO GAME",
        };
        for (int i = 0; i < 11; ++i) {
            const char* hint = nullptr;
            if (i == 0) hint = config_preset_name(c.preset);
            else if (i == 1) hint = config_videomode_name(c.video_mode);
            draw_menu_row(x0, x1, row_y0 + i * 25.0f, i == g_cursor, items[i], hint);
        }
    } else if (g_page == MenuPage::Graphics) {
        draw_menu_row(x0, x1, row_y0 + 0 * row_step, g_cursor == 0, "GRAPHICS PRESET", config_preset_name(c.preset));
        draw_menu_row(x0, x1, row_y0 + 1 * row_step, g_cursor == 1, "TEXTURE FILTERING", config_filter_name(c.filter_mode));
        draw_menu_row(x0, x1, row_y0 + 2 * row_step, g_cursor == 2, "FOG OF WAR FILTER", config_fog_name(c.fog_filter));
        draw_menu_row(x0, x1, row_y0 + 3 * row_step, g_cursor == 3, "ENHANCED EFFECTS", c.enhanced_effects ? "ON" : "OFF");
        draw_menu_row(x0, x1, row_y0 + 4 * row_step, g_cursor == 4, "ENHANCED PS2 FONTS", c.enhanced_fonts ? "ON" : "OFF");
        draw_menu_row(x0, x1, row_y0 + 5 * row_step, g_cursor == 5, "PS2 HUD / OSD SCALE", config_hud_scale_name(c.hud_scale));
        draw_menu_row(x0, x1, row_y0 + 6 * row_step, g_cursor == 6, "HARDWARE GS RENDERER", c.hw_renderer ? "ON (NATIVE GS)" : "OFF (SOFTWARE)");
        draw_menu_row(x0, x1, row_y0 + 7 * row_step, g_cursor == 7, "PERFORMANCE OSD", c.perf_osd ? "ON" : "OFF");
    } else if (g_page == MenuPage::Display) {
        draw_menu_row(x0, x1, row_y0 + 0 * row_step, g_cursor == 0, "VIDEO MODE (10S CONFIRM)", config_videomode_name(c.video_mode));
        draw_menu_row(x0, x1, row_y0 + 1 * row_step, g_cursor == 1, "ASPECT RATIO", config_aspect_name(c.aspect_mode));
        std::snprintf(val, sizeof(val), "%+d PX", int(c.offset_x));
        draw_menu_row(x0, x1, row_y0 + 2 * row_step, g_cursor == 2, "SCREEN OFFSET X", val);
        std::snprintf(val, sizeof(val), "%+d PX", int(c.offset_y));
        draw_menu_row(x0, x1, row_y0 + 3 * row_step, g_cursor == 3, "SCREEN OFFSET Y", val);
        std::snprintf(val, sizeof(val), "%u%%", unsigned(c.overscan_pct));
        draw_menu_row(x0, x1, row_y0 + 4 * row_step, g_cursor == 4, "OVERSCAN", val);
        std::snprintf(val, sizeof(val), "%u%%", unsigned(c.safe_area_pct));
        draw_menu_row(x0, x1, row_y0 + 5 * row_step, g_cursor == 5, "SCREEN SAFE AREA", val);
        std::snprintf(val, sizeof(val), "%u%%", unsigned(c.brightness_pct));
        draw_menu_row(x0, x1, row_y0 + 6 * row_step, g_cursor == 6, "BRIGHTNESS", val);
        draw_menu_row(x0, x1, row_y0 + 7 * row_step, g_cursor == 7, "FLICKER FILTER", c.flicker_filter ? "ON" : "OFF");
    } else if (g_page == MenuPage::Controls) {
        const auto icfg = input_get_settings();
        const char* layouts[3] = {"STANDARD (X=A, O=B)", "SWAP A/B (O=A, X=B)", "RTS-R2"};
        draw_menu_row(x0, x1, row_y0 + 0 * row_step, g_cursor == 0, "CONTROLLER LAYOUT", layouts[icfg.button_preset % 3]);
        std::snprintf(val, sizeof(val), "%u%%", unsigned(icfg.sensitivity));
        draw_menu_row(x0, x1, row_y0 + 1 * row_step, g_cursor == 1, "CURSOR SPEED", val);
        std::snprintf(val, sizeof(val), "%u%%", unsigned(icfg.acceleration));
        draw_menu_row(x0, x1, row_y0 + 2 * row_step, g_cursor == 2, "CURSOR ACCELERATION", val);
        std::snprintf(val, sizeof(val), "%u", unsigned(icfg.deadzone));
        draw_menu_row(x0, x1, row_y0 + 3 * row_step, g_cursor == 3, "ANALOG DEADZONE", val);
        draw_menu_row(x0, x1, row_y0 + 4 * row_step, g_cursor == 4, "INVERT STICK X", icfg.invert_x ? "ON" : "OFF");
        draw_menu_row(x0, x1, row_y0 + 5 * row_step, g_cursor == 5, "INVERT STICK Y", icfg.invert_y ? "ON" : "OFF");
        draw_menu_row(x0, x1, row_y0 + 6 * row_step, g_cursor == 6, "DUALSHOCK 2 VIBRATION", input_rumble_enabled() ? "ON" : "OFF");
        draw_menu_row(x0, x1, row_y0 + 7 * row_step, g_cursor == 7, "BUTTON PROMPT STYLE", config_prompt_style_name(c.prompt_style));
        draw_menu_row(x0, x1, row_y0 + 8 * row_step, g_cursor == 8, "ON-SCREEN PROMPT BAR", c.show_prompt_bar ? "ON" : "OFF");
    } else if (g_page == MenuPage::Audio) {
        std::snprintf(val, sizeof(val), "%u%%", unsigned(c.master_volume));
        draw_menu_row(x0, x1, row_y0 + 0 * row_step, g_cursor == 0, "MASTER VOLUME (SPU2)", val);
        draw_menu_row(x0, x1, row_y0 + 1 * row_step, g_cursor == 1, "OUTPUT MODE", c.audio_mono ? "MONO" : "STEREO");
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 3.0f * row_step, 1.3f,
                             "NOTE: STARCRAFT 64 MIXES MUSIC, SFX & VOICES", 150, 175, 200, 255, true);
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 3.8f * row_step, 1.3f,
                             "INTO ONE STREAM; ADJUST SUB-MIX IN GAME OPTIONS.", 150, 175, 200, 255, true);
    } else if (g_page == MenuPage::Gameplay) {
        draw_menu_row(x0, x1, row_y0, true, "SIMULATION SPEED", "100% AUTHENTIC N64");
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 44.0f, 1.4f, "EXPANSION PAK: 8 MIB ENABLED (BROOD WAR READY)", 160, 220, 255, 255, true);
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 68.0f, 1.4f, "FLASHRAM 128K: MC0:/STARCRAFT64/SC64.FLA", 160, 220, 255, 255, true);
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 92.0f, 1.4f, "SAFE VIDEO RESET: HOLD L1 + R1 + SELECT AT BOOT", 220, 220, 140, 255, true);
    } else if (g_page == MenuPage::MemoryCard) {
        const auto fst = flash_get_status();
        draw_menu_row(x0, x1, row_y0 + 0 * row_step, g_cursor == 0, "SAVE PS2 OPTIONS TO MEMORY CARD", "[X]");
        draw_menu_row(x0, x1, row_y0 + 1 * row_step, g_cursor == 1, "RELOAD PS2 OPTIONS FROM STORAGE", "[X]");
        char line[96];
        std::snprintf(line, sizeof(line), "FLASHRAM: %s", fst.status_msg);
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 74.0f, 1.35f, line, 120, 235, 190, 255, true);
        const std::string sdir = flash_save_dir();
        std::snprintf(line, sizeof(line), "CONFIG PATH: %s/SC64_PS2.CFG",
                      sdir.empty() ? "HOST:" : sdir.c_str());
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 98.0f, 1.35f, line, 175, 205, 235, 255, true);
    } else if (g_page == MenuPage::Network) {
        const auto& ncfg = net_config();
        const auto st = net_get_stats();
        draw_menu_row(x0, x1, row_y0 + 0 * row_step, g_cursor == 0, "HOST 2P LOCKSTEP GAME (P1)", "[X]");
        draw_menu_row(x0, x1, row_y0 + 1 * row_step, g_cursor == 1, "SCAN LAN HOSTS", "[X]");
        std::snprintf(val, sizeof(val), "%u.%u.%u.%u [OCT %d]",
                      ncfg.peer_ip[0], ncfg.peer_ip[1], ncfg.peer_ip[2], ncfg.peer_ip[3], g_ip_octet + 1);
        draw_menu_row(x0, x1, row_y0 + 2 * row_step, g_cursor == 2, "JOIN PEER IP (L1/R1 EDIT)", val);
        std::snprintf(val, sizeof(val), "%u FRAMES", ncfg.input_delay);
        draw_menu_row(x0, x1, row_y0 + 3 * row_step, g_cursor == 3, "LOCKSTEP INPUT DELAY", val);
        draw_menu_row(x0, x1, row_y0 + 4 * row_step, g_cursor == 4, "DISCONNECT", "[X]");
        char line[96];
        std::snprintf(line, sizeof(line), "STATUS: %s", st.status_msg);
        gs_hw_draw_text_utf8(x0 + 22.0f, row_y0 + 150.0f, 1.35f, line, 130, 240, 160, 255, true);
    } else if (g_page == MenuPage::SystemInfo) {
        const auto vs = gs_backend_get_vram_stats();
        const auto rc = rom_cache_stats();
        const auto fst = flash_get_status();
        const auto nst = net_get_stats();
        struct mallinfo mi = mallinfo();
        const uint64_t th = vs.tex_hits, tm = vs.tex_misses;
        const unsigned thit = (th + tm) ? unsigned((th * 100ULL) / (th + tm)) : 100u;
        char ln[96];
        float sy = row_y0;
        const float dy = 21.0f;
        std::snprintf(ln, sizeof(ln), "PORT VERSION:   STAGE 4 NATIVE PS2 (%s)", __DATE__);
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 130, 230, 255, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "VIDEO MODE:     %s (%dx%d)", config_videomode_name(vs.mode), vs.width, vs.height);
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "EE HEAP USED:   %u KIB (FREE ARENA: %u KIB)", unsigned(mi.uordblks / 1024), unsigned(mi.fordblks / 1024));
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "GS VRAM MAP:    FB 2X%uK + ARENA %u/%uK (Z=0K)", vs.fb_front_kb, vs.arena_used_kb, vs.arena_total_kb);
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 140, 250, 180, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "GS TEX CACHE:   %u SLOTS | HIT %u%% | SAVED %llu ST", vs.tex_cache_slots, thit, (unsigned long long)vs.state_changes_saved);
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "ROM CACHE:      10 MIB | %llu HITS / %llu MISSES", (unsigned long long)rc.hits, (unsigned long long)rc.misses);
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "RENDERER:       %s", c.hw_renderer ? "PS2 HARDWARE GS (PSMT8 + CSM1)" : "CPU SOFTWARE FALLBACK");
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "CONTROLLERS:    P1=%s | P2=%s", input_is_connected(0) ? "DS2 OK" : "NONE", input_is_connected(1) ? "DS2 OK" : "NONE");
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "MEMORY CARD:    %s", fst.status_msg);
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true); sy += dy;
        std::snprintf(ln, sizeof(ln), "NETWORK:        %s", nst.status_msg);
        gs_hw_draw_text_utf8(x0 + 20.0f, sy, 1.35f, ln, 220, 235, 250, 255, true);
    } else if (g_page == MenuPage::About) {
        float sy = row_y0 + 10.0f;
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 2.0f, "STARCRAFT 64", 120, 225, 255, 255, true); sy += 28.0f;
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 1.7f, "PLAYSTATION 2 NATIVE PORT", 240, 248, 255, 255, true); sy += 32.0f;
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 1.6f, "NATIVE PS2 PORT BY SANTOLEGE", 120, 255, 175, 255, true); sy += 24.0f;
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 1.5f, "2026  -  UNOFFICIAL FAN PROJECT", 255, 225, 120, 255, true); sy += 36.0f;
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 1.3f, "ORIGINAL GAME (C) BLIZZARD ENTERTAINMENT.", 175, 195, 215, 255, true); sy += 20.0f;
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 1.3f, "NINTENDO 64 VERSION BY MASS MEDIA & NINTENDO.", 175, 195, 215, 255, true); sy += 20.0f;
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 1.3f, "REQUIRES USER-PROVIDED ORIGINAL N64 ROM.", 175, 195, 215, 255, true); sy += 26.0f;
        // Verify Cyrillic UTF-8 rendering layer readiness (Stage 4.5):
        gs_hw_draw_text_utf8(x0 + 24.0f, sy, 1.25f, "UNICODE FONT: EN / РУССКИЙ (Ё) / УКРАЇНСЬКА (ІЇЄҐ')", 130, 190, 230, 255, true);
    }

    // Footer bar with colored DualShock 2 button icons
    const float fy = y1 - 30.0f;
    gs_hw_draw_solid(x0 + 2.0f, fy - 4.0f, x1 - 2.0f, fy - 2.0f, 52, 100, 148, 220, false);
    float fx = x0 + 16.0f;
    fx += gs_hw_draw_ds2_icon(fx, fy + 2.0f, 18.0f, Ds2Icon::Cross);
    gs_hw_draw_text_utf8(fx + 2.0f, fy + 5.0f, 1.4f, "SELECT   ", 220, 235, 250, 255, true);
    fx += gs_hw_measure_text_utf8(1.4f, "SELECT   ") + 4.0f;
    fx += gs_hw_draw_ds2_icon(fx, fy + 2.0f, 18.0f, Ds2Icon::Circle);
    gs_hw_draw_text_utf8(fx + 2.0f, fy + 5.0f, 1.4f, (g_page == MenuPage::Root) ? "CLOSE   " : "BACK   ", 220, 235, 250, 255, true);
    fx += gs_hw_measure_text_utf8(1.4f, "CLOSE   ") + 4.0f;
    fx += gs_hw_draw_ds2_icon(fx, fy + 2.0f, 18.0f, Ds2Icon::DPad);
    gs_hw_draw_text_utf8(fx + 2.0f, fy + 5.0f, 1.4f, "NAVIGATE / ADJUST", 160, 200, 235, 255, true);

    draw_video_confirm_modal(gs_w, gs_h);
}

} // namespace sc64::ps2
