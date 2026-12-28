#include "ps2_menu.hpp"
#include "ps2_flash.hpp"
#include "ps2_input.hpp"
#include "ps2_net.hpp"
#include "ps2_rom.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <libpad.h>

namespace sc64::ps2 {

namespace {

std::atomic<bool> g_open{false};
std::atomic<bool> g_bilinear{true};
uint16_t g_prev_btns = 0;
int g_cursor = 0;
int g_ip_octet = 0;

// Compact 5x7 uppercase/ASCII bitmap font for PS2 overlay (covers 0x20..0x5F)
static const uint8_t FONT5X7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
    {0x23,0x13,0x08,0x64,0x62}, // '%'
    {0x36,0x49,0x55,0x22,0x50}, // '&'
    {0x00,0x05,0x03,0x00,0x00}, // '''
    {0x00,0x1C,0x22,0x41,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00}, // ')'
    {0x14,0x08,0x3E,0x08,0x14}, // '*'
    {0x08,0x08,0x3E,0x08,0x08}, // '+'
    {0x00,0x50,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08}, // '-'
    {0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02}, // '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // '0'
    {0x00,0x42,0x7F,0x40,0x00}, // '1'
    {0x42,0x61,0x51,0x49,0x46}, // '2'
    {0x21,0x41,0x45,0x4B,0x31}, // '3'
    {0x18,0x14,0x12,0x7F,0x10}, // '4'
    {0x27,0x45,0x45,0x45,0x39}, // '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // '6'
    {0x01,0x71,0x09,0x05,0x03}, // '7'
    {0x36,0x49,0x49,0x49,0x36}, // '8'
    {0x06,0x49,0x49,0x29,0x1E}, // '9'
    {0x00,0x36,0x36,0x00,0x00}, // ':'
    {0x00,0x56,0x36,0x00,0x00}, // ';'
    {0x08,0x14,0x22,0x41,0x00}, // '<'
    {0x14,0x14,0x14,0x14,0x14}, // '='
    {0x00,0x41,0x22,0x14,0x08}, // '>'
    {0x02,0x01,0x51,0x09,0x06}, // '?'
    {0x32,0x49,0x79,0x41,0x3E}, // '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 'E'
    {0x7F,0x09,0x09,0x09,0x01}, // 'F'
    {0x3E,0x41,0x49,0x49,0x7A}, // 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 'L'
    {0x7F,0x02,0x0C,0x02,0x7F}, // 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
    {0x3F,0x40,0x38,0x40,0x3F}, // 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 'X'
    {0x07,0x08,0x70,0x08,0x07}, // 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // '['
    {0x02,0x04,0x08,0x10,0x20}, // '\'
    {0x00,0x41,0x41,0x7F,0x00}, // ']'
    {0x04,0x02,0x01,0x02,0x04}, // '^'
    {0x40,0x40,0x40,0x40,0x40}, // '_'
};

void fill_rect(uint32_t* fb, int w, int h, int x0, int y0, int x1, int y1, uint32_t abgr) {
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > w) x1 = w; if (y1 > h) y1 = h;
    for (int y = y0; y < y1; ++y) {
        uint32_t* row = fb + y * w;
        for (int x = x0; x < x1; ++x) row[x] = abgr;
    }
}

void draw_char(uint32_t* fb, int w, int h, int x, int y, char c, uint32_t abgr) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (c < 32 || c > 95) c = '?';
    const uint8_t* col = FONT5X7[c - 32];
    for (int cx = 0; cx < 5; ++cx) {
        uint8_t bits = col[cx];
        for (int cy = 0; cy < 7; ++cy) {
            if (bits & (1u << cy)) {
                int px = x + cx, py = y + cy;
                if (px >= 0 && px < w && py >= 0 && py < h) {
                    fb[py * w + px] = abgr;
                }
            }
        }
    }
}

void draw_text(uint32_t* fb, int w, int h, int x, int y, const char* s, uint32_t abgr) {
    while (*s) {
        draw_char(fb, w, h, x, y, *s++, abgr);
        x += 6;
    }
}

constexpr int MENU_ITEMS = 12;

} // namespace

bool menu_is_open() { return g_open.load(); }
void menu_set_open(bool open) { g_open.store(open); }
bool menu_bilinear_enabled() { return g_bilinear.load(); }
void menu_draw_text(uint32_t* fb, int width, int height, int x, int y, const char* text, uint32_t abgr) {
    draw_text(fb, width, height, x, y, text, abgr);
}

void menu_update(uint16_t raw_ps2_buttons) {
    const uint16_t pressed = static_cast<uint16_t>(raw_ps2_buttons & ~g_prev_btns);
    g_prev_btns = raw_ps2_buttons;

    // Toggle PS2 Overlay Menu with SELECT + R3 (or SELECT + L3)
    if ((raw_ps2_buttons & PAD_SELECT) && (pressed & (PAD_R3 | PAD_L3))) {
        g_open.store(!g_open.load());
        return;
    }
    if (!g_open.load()) return;

    if (pressed & PAD_CIRCLE) {
        g_open.store(false);
        return;
    }
    if (pressed & PAD_UP)   g_cursor = (g_cursor + MENU_ITEMS - 1) % MENU_ITEMS;
    if (pressed & PAD_DOWN) g_cursor = (g_cursor + 1) % MENU_ITEMS;

    auto& cfg = net_config();
    auto icfg = input_get_settings();
    bool icfg_changed = false;
    if (g_cursor == 3) { // Peer IP editor
        if (pressed & PAD_LEFT)  g_ip_octet = (g_ip_octet + 3) % 4;
        if (pressed & PAD_RIGHT) g_ip_octet = (g_ip_octet + 1) % 4;
        if (pressed & PAD_R1)    cfg.peer_ip[g_ip_octet] = uint8_t(cfg.peer_ip[g_ip_octet] + 1);
        if (pressed & PAD_L1)    cfg.peer_ip[g_ip_octet] = uint8_t(cfg.peer_ip[g_ip_octet] - 1);
        if (pressed & PAD_R2)    cfg.peer_ip[g_ip_octet] = uint8_t(cfg.peer_ip[g_ip_octet] + 10);
        if (pressed & PAD_L2)    cfg.peer_ip[g_ip_octet] = uint8_t(cfg.peer_ip[g_ip_octet] - 10);
    } else if (g_cursor == 4) { // Input delay
        if (pressed & PAD_LEFT  && cfg.input_delay > 1) --cfg.input_delay;
        if (pressed & PAD_RIGHT && cfg.input_delay < 6) ++cfg.input_delay;
    } else if (g_cursor == 7) { // Cursor sensitivity
        if (pressed & PAD_LEFT  && icfg.sensitivity > 50)  { icfg.sensitivity -= 10; icfg_changed = true; }
        if (pressed & PAD_RIGHT && icfg.sensitivity < 200) { icfg.sensitivity += 10; icfg_changed = true; }
    } else if (g_cursor == 8) { // Deadzone
        if (pressed & PAD_LEFT  && icfg.deadzone > 4)  { icfg.deadzone -= 2; icfg_changed = true; }
        if (pressed & PAD_RIGHT && icfg.deadzone < 40) { icfg.deadzone += 2; icfg_changed = true; }
    } else if (g_cursor == 9) { // Acceleration
        if (pressed & PAD_LEFT  && icfg.acceleration >= 10) { icfg.acceleration -= 10; icfg_changed = true; }
        if (pressed & PAD_RIGHT && icfg.acceleration <= 90) { icfg.acceleration += 10; icfg_changed = true; }
    } else if (g_cursor == 10) { // Button preset / Invert
        if (pressed & PAD_LEFT)  { icfg.button_preset = uint8_t((icfg.button_preset + 2) % 3); icfg_changed = true; }
        if (pressed & PAD_RIGHT) { icfg.button_preset = uint8_t((icfg.button_preset + 1) % 3); icfg_changed = true; }
        if (pressed & PAD_L1)    { icfg.invert_x ^= 1u; icfg_changed = true; }
        if (pressed & PAD_R1)    { icfg.invert_y ^= 1u; icfg_changed = true; }
    }
    if (icfg_changed) {
        input_set_settings(icfg);
        input_save_settings();
    }

    if (pressed & PAD_CROSS) {
        switch (g_cursor) {
            case 0: g_open.store(false); break;
            case 1: net_host_start(); break;
            case 2: net_lan_scan(); break;
            case 3: net_save_config(); net_join_start(cfg.peer_ip); break;
            case 4: net_save_config(); break;
            case 5: g_bilinear.store(!g_bilinear.load()); break;
            case 6: input_set_rumble_enabled(!input_rumble_enabled()); input_save_settings(); break;
            case 10: input_reset_settings(); input_save_settings(); break;
            case 11: net_disconnect(); break;
            default: input_save_settings(); break;
        }
    }
}

void menu_render_rgba32(uint32_t* fb, int width, int height) {
    const auto st = net_get_stats();
    if (!g_open.load()) {
        // Draw tiny non-intrusive status badge when connected in PS2 Netplay
        if (st.state == NetState::InMatch) {
            char badge[48];
            std::snprintf(badge, sizeof(badge), "NET %s %ums%s",
                          st.is_host ? "P1" : "P2", st.rtt_ms,
                          st.desync_detected ? " DESYNC!" : "");
            fill_rect(fb, width, height, 4, 4, 148, 15, 0x80000000u);
            draw_text(fb, width, height, 7, 6, badge,
                      st.desync_detected ? 0xFF3030FFu : 0xFF40FF60u);
        }
        return;
    }

    const int px = 16, py = 16, pw = width - 32, ph = height - 32;
    fill_rect(fb, width, height, px, py, px + pw, py + ph, 0xFF28140Cu);
    fill_rect(fb, width, height, px, py, px + pw, py + 16, 0xFF603010u);
    draw_text(fb, width, height, px + 6, py + 4, "STARCRAFT 64 PS2 - NETPLAY & MENU", 0xFF00E0FFu);

    char line[64];
    std::snprintf(line, sizeof(line), "NET: %s", st.status_msg);
    draw_text(fb, width, height, px + 8, py + 22, line, 0xFF80FF80u);

    const auto& cfg = net_config();
    const auto icfg = input_get_settings();
    const auto fst = flash_get_status();
    const char* presets[3] = {"STD", "SWAP-AB", "RTS-R2"};
    const char* labels[MENU_ITEMS] = {
        "RESUME GAME",
        "NETPLAY: HOST 2P GAME (P1)",
        "NETPLAY: SCAN LAN HOSTS",
        nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr,
        "NETPLAY: DISCONNECT"
    };

    for (int i = 0; i < MENU_ITEMS; ++i) {
        char buf[64];
        const char* text = labels[i];
        if (i == 3) {
            std::snprintf(buf, sizeof(buf), "JOIN IP: %u.%u.%u.%u [OCT %d]",
                          cfg.peer_ip[0], cfg.peer_ip[1], cfg.peer_ip[2], cfg.peer_ip[3], g_ip_octet + 1);
            text = buf;
        } else if (i == 4) {
            std::snprintf(buf, sizeof(buf), "LOCKSTEP DELAY: %u FRAMES (< / >)", cfg.input_delay);
            text = buf;
        } else if (i == 5) {
            std::snprintf(buf, sizeof(buf), "GS FILTER: %s", g_bilinear.load() ? "BILINEAR" : "NEAREST");
            text = buf;
        } else if (i == 6) {
            std::snprintf(buf, sizeof(buf), "RUMBLE PAK (DS2): %s", input_rumble_enabled() ? "ON" : "OFF");
            text = buf;
        } else if (i == 7) {
            std::snprintf(buf, sizeof(buf), "STICK SENS: %u%% (< / >)", icfg.sensitivity);
            text = buf;
        } else if (i == 8) {
            std::snprintf(buf, sizeof(buf), "DEADZONE: %u  (< / >)", icfg.deadzone);
            text = buf;
        } else if (i == 9) {
            std::snprintf(buf, sizeof(buf), "CURSOR ACCEL: %u%% (< / >)", icfg.acceleration);
            text = buf;
        } else if (i == 10) {
            std::snprintf(buf, sizeof(buf), "PAD: %s INV:%c%c [X:RESET]",
                          presets[icfg.button_preset % 3],
                          icfg.invert_x ? 'X' : '-', icfg.invert_y ? 'Y' : '-');
            text = buf;
        }
        const int y = py + 34 + i * 11;
        if (i == g_cursor) {
            fill_rect(fb, width, height, px + 6, y - 1, px + pw - 6, y + 9, 0xFF804018u);
        }
        draw_text(fb, width, height, px + 10, y, text, i == g_cursor ? 0xFFFFFFFFu : 0xFFCCCCCCu);
    }

    std::snprintf(line, sizeof(line), "SAVE: %s", fst.status_msg);
    draw_text(fb, width, height, px + 8, py + 170, line, 0xFF00E0FFu);

    const auto hosts = net_lan_hosts();
    if (!hosts.empty()) {
        std::snprintf(line, sizeof(line), "LAN: %s (%s)", hosts[0].ip_str, hosts[0].host_name);
        draw_text(fb, width, height, px + 8, py + 181, line, 0xFFE0E0E0u);
    }

    const auto rc = rom_cache_stats();
    std::snprintf(line, sizeof(line), "ROM CACHE: %llu HITS / %llu MISS  [X:OK O:CLOSE]",
                  static_cast<unsigned long long>(rc.hits),
                  static_cast<unsigned long long>(rc.misses));
    draw_text(fb, width, height, px + 8, py + ph - 14, line, 0xFFAAAAAAu);
}

} // namespace sc64::ps2
