#include "ps2_input.hpp"
#include "ps2_flash.hpp"
#include "ps2_iop.hpp"
#include "ps2_net.hpp"
#include "ps2_menu.hpp"
#include "ps2_prof.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <libpad.h>
#include <libmouse.h>
#include <libkbd.h>

namespace sc64::ps2 {

namespace {

alignas(64) char g_pad_buf[2][256];
bool g_pad_opened[2] = {false, false};
bool g_pad_ready[2]  = {false, false};
bool g_act_ready[2]  = {false, false};
bool g_mouse_ready   = false;
bool g_kbd_ready     = false;
std::atomic<bool> g_rumble_enabled{true};
bool g_rumble_state[2] = {false, false};

PadState g_local[2]{};
uint16_t g_prev_n64[2] = {0, 0};
uint16_t g_latched_press[2] = {0, 0};
InputSettings g_cfg{};
std::mutex g_input_mutex;

int8_t shape_stick_axis(int raw, const InputSettings& cfg, bool invert) {
    const int dz = int(cfg.deadzone);
    if (raw > -dz && raw < dz) return 0;
    const int sign = (raw < 0) ? -1 : 1;
    const int mag = (raw < 0 ? -raw : raw) - dz;
    const int span = (127 - dz) > 1 ? (127 - dz) : 1;
    float norm = static_cast<float>(mag) / static_cast<float>(span);
    if (norm > 1.0f) norm = 1.0f;
    // Smooth acceleration blend: (1 - a) * norm + a * norm^2
    const float a = static_cast<float>(cfg.acceleration) / 100.0f;
    const float curved = norm * ((1.0f - a) + a * norm);
    const float sens = static_cast<float>(cfg.sensitivity) / 100.0f;
    int out = static_cast<int>(curved * sens * 127.0f + 0.5f) * sign;
    if (invert) out = -out;
    if (out < -127) out = -127;
    if (out > 127) out = 127;
    return static_cast<int8_t>(out);
}

void ensure_pad_ready(int port) {
    if (!g_pad_opened[port]) return;
    int state = padGetState(port, 0);
    if (state == PAD_STATE_STABLE || state == PAD_STATE_FINDCTP1) {
        if (!g_pad_ready[port]) {
            padSetMainMode(port, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK);
            g_pad_ready[port] = true;
            g_act_ready[port] = false;
        } else if (!g_act_ready[port]) {
            // Enable DualShock 2 small + large vibration actuators for N64 Rumble Pak!
            static char act_align[6] = {0, 1, (char)0xFF, (char)0xFF, (char)0xFF, (char)0xFF};
            if (padInfoAct(port, 0, -1, 0) > 0) {
                padSetActAlign(port, 0, act_align);
            }
            g_act_ready[port] = true;
        }
    } else if (state == PAD_STATE_DISCONN) {
        g_pad_ready[port] = false;
        g_act_ready[port] = false;
    }
}

void apply_rumble_locked(int port, bool on) {
    if (port < 0 || port > 1 || !g_pad_opened[port] || !g_act_ready[port]) return;
    const bool active = on && g_rumble_enabled.load();
    if (g_rumble_state[port] == active) return;
    g_rumble_state[port] = active;
    char act_direct[6] = {
        active ? (char)1 : (char)0,      // Small motor (0 or 1)
        active ? (char)180 : (char)0,    // Large motor (0..255)
        0, 0, 0, 0
    };
    padSetActDirect(port, 0, act_direct);
}

} // namespace

void input_init(bool pad_loaded, bool mouse_loaded, bool kbd_loaded) {
    if (pad_loaded) {
        padInit(0);
        for (int port = 0; port < 2; ++port) {
            if (padPortOpen(port, 0, g_pad_buf[port]) != 0) {
                g_pad_opened[port] = true;
                std::printf("[INPUT] Opened DualShock 2 port %d (Rumble Pak ready)\n", port);
            }
        }
    } else {
        std::printf("[INPUT] freepad IRX not loaded\n");
    }

    if (mouse_loaded) {
        if (PS2MouseInit() >= 0) {
            PS2MouseSetReadMode(PS2MOUSE_READMODE_DIFF);
            g_mouse_ready = true;
            std::printf("[INPUT] PS2 USB Mouse initialized\n");
        }
    }

    if (kbd_loaded) {
        if (PS2KbdInit() >= 0) {
            PS2KbdSetReadmode(PS2KBD_READMODE_NORMAL);
            PS2KbdSetBlockingMode(PS2KBD_NONBLOCKING);
            g_kbd_ready = true;
            std::printf("[INPUT] PS2 USB Keyboard initialized\n");
        }
    }
}

void input_set_rumble(int player, bool on) {
    std::lock_guard<std::mutex> lock(g_input_mutex);
    int port = player;
    if (net_is_in_match()) {
        const auto st = net_get_stats();
        const int local_player = st.is_host ? 0 : 1;
        if (player != local_player) return;
        port = 0;
    }
    apply_rumble_locked(port, on);
}

bool input_rumble_enabled() { return g_rumble_enabled.load(); }
void input_set_rumble_enabled(bool enabled) {
    g_rumble_enabled.store(enabled);
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        g_cfg.rumble = enabled ? 1u : 0u;
        if (!enabled) {
            apply_rumble_locked(0, false);
            apply_rumble_locked(1, false);
        }
    }
}

InputSettings input_get_settings() {
    std::lock_guard<std::mutex> lock(g_input_mutex);
    return g_cfg;
}

void input_set_settings(const InputSettings& s) {
    std::lock_guard<std::mutex> lock(g_input_mutex);
    g_cfg = s;
    g_cfg.magic = 0x494E5031u;
    g_rumble_enabled.store(g_cfg.rumble != 0);
    if (!g_cfg.rumble) {
        apply_rumble_locked(0, false);
        apply_rumble_locked(1, false);
    }
}

void input_reset_settings() {
    input_set_settings(InputSettings{});
}

bool input_load_settings() {
    const std::string dir = flash_save_dir();
    if (dir.empty()) return false;
    const std::string path = (dir.back() == ':') ? (dir + "input.cfg") : (dir + "/input.cfg");
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    InputSettings loaded{};
    const size_t n = std::fread(&loaded, 1, sizeof(loaded), fp);
    std::fclose(fp);
    if (n == sizeof(loaded) && loaded.magic == 0x494E5031u &&
        loaded.sensitivity >= 50 && loaded.sensitivity <= 200 &&
        loaded.deadzone >= 4 && loaded.deadzone <= 40) {
        input_set_settings(loaded);
        std::printf("[INPUT] Loaded settings from %s (sens=%u%% dz=%u accel=%u%% preset=%u)\n",
                    path.c_str(), loaded.sensitivity, loaded.deadzone, loaded.acceleration, loaded.button_preset);
        return true;
    }
    return false;
}

bool input_save_settings() {
    const std::string dir = flash_save_dir();
    if (dir.empty() || dir == "host:") return false;
    const std::string path = (dir.back() == ':') ? (dir + "input.cfg") : (dir + "/input.cfg");
    const InputSettings s = input_get_settings();
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const size_t wr = std::fwrite(&s, 1, sizeof(s), fp);
    const int rc = std::fclose(fp);
    if (wr == sizeof(s) && rc == 0) {
        std::printf("[INPUT] Saved settings to %s\n", path.c_str());
        return true;
    }
    return false;
}

void input_poll() {
    // Rate-limit SIF RPC pad/USB polling to ~60 Hz (16ms) instead of 250 Hz (4ms)
    using Clock = std::chrono::steady_clock;
    static auto s_last_poll = Clock::now() - std::chrono::milliseconds(20);
    const auto now = Clock::now();
    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - s_last_poll).count() < 12) {
        return;
    }
    s_last_poll = now;

    std::lock_guard<std::mutex> lock(g_input_mutex);
    prof::on_input_poll();
    static uint32_t poll_cnt = 0;
    ++poll_cnt;
    for (int port = 0; port < 2; ++port) {
        ensure_pad_ready(port);
        PadState st{};
        if (g_pad_opened[port]) {
            struct padButtonStatus btns{};
            if (padRead(port, 0, &btns) != 0) {
                st.connected = true;
                const uint16_t p = static_cast<uint16_t>(0xFFFFu ^ btns.btns);
                st.raw_ps2_buttons = p;
                const int lx = static_cast<int>(btns.ljoy_h) - 128;
                const int ly = 128 - static_cast<int>(btns.ljoy_v);
                st.stick_x = shape_stick_axis(lx, g_cfg, g_cfg.invert_x != 0);
                st.stick_y = shape_stick_axis(ly, g_cfg, g_cfg.invert_y != 0);
                const int rx = static_cast<int>(btns.rjoy_h) - 128;
                const int ry = static_cast<int>(btns.rjoy_v) - 128;
                uint16_t c_btns = 0;
                if (rx < -48) c_btns |= N64_C_LEFT;
                if (rx >  48) c_btns |= N64_C_RIGHT;
                if (ry < -48) c_btns |= N64_C_UP;
                if (ry >  48) c_btns |= N64_C_DOWN;
                st.n64_buttons = c_btns;
            }
        }
#ifdef SC64_BENCH_GAMEPLAY
        if (port == 0) {
            uint16_t vp = 0;
            int8_t vx = 0, vy = 0;
            if (prof::bench_get_virtual_pad(vp, vx, vy)) {
                st.connected = true;
                st.raw_ps2_buttons = vp;
                st.stick_x = vx;
                st.stick_y = vy;
                st.n64_buttons = 0;
            }
        }
#endif
        if (st.connected) {
            const uint16_t p = st.raw_ps2_buttons;
            uint16_t n64 = st.n64_buttons;
            if (g_cfg.button_preset == 1) {
                if (p & PAD_CROSS)    n64 |= N64_B;
                if (p & PAD_CIRCLE)   n64 |= N64_A;
                if (p & PAD_L2)       n64 |= N64_Z;
                if (p & PAD_R2)       n64 |= N64_Z;
            } else if (g_cfg.button_preset == 2) {
                if (p & PAD_CROSS)    n64 |= N64_A;
                if (p & PAD_CIRCLE)   n64 |= N64_B;
                if (p & PAD_R2)       n64 |= N64_A;
                if (p & PAD_L2)       n64 |= N64_Z;
            } else {
                if (p & PAD_CROSS)    n64 |= N64_A;
                if (p & PAD_CIRCLE)   n64 |= N64_B;
                if (p & PAD_L2)       n64 |= N64_Z;
                if (p & PAD_R2)       n64 |= N64_Z;
            }
            if (p & PAD_L1)       n64 |= N64_L;
            if (p & PAD_R1)       n64 |= N64_R;
            if (p & PAD_START)    n64 |= N64_START;
            if (p & PAD_UP)       n64 |= N64_D_UP;
            if (p & PAD_DOWN)     n64 |= N64_D_DOWN;
            if (p & PAD_LEFT)     n64 |= N64_D_LEFT;
            if (p & PAD_RIGHT)    n64 |= N64_D_RIGHT;
            if (p & PAD_SQUARE)   n64 |= N64_C_LEFT;
            if (p & PAD_TRIANGLE) n64 |= N64_C_UP;
            st.n64_buttons = n64;
        }
        const uint16_t rising = static_cast<uint16_t>(st.n64_buttons & ~g_prev_n64[port]);
        g_latched_press[port] |= rising;
        g_prev_n64[port] = st.n64_buttons;
        g_local[port] = st;
    }

    // Merge PS2 USB Mouse into Player 1 (check PS2MouseEnum once at startup to avoid mid-FMV IOP RPC stalls)
    static bool s_mouse_present = false;
    if (g_mouse_ready && poll_cnt > 180) {
        if (poll_cnt == 181u) {
            s_mouse_present = (PS2MouseEnum() > 0);
        }
        if (s_mouse_present && (poll_cnt & 1u) == 0u) {
            PS2MouseData md{};
            if (PS2MouseRead(&md) > 0) {
                g_local[0].connected = true;
                if (md.buttons & PS2MOUSE_BTN1) g_local[0].n64_buttons |= N64_A;
                if (md.buttons & PS2MOUSE_BTN2) g_local[0].n64_buttons |= N64_B;
                if (md.buttons & PS2MOUSE_BTN3) g_local[0].n64_buttons |= N64_Z;
                if (md.x != 0) {
                    int sx = static_cast<int>(md.x) * 8;
                    if (sx < -127) sx = -127;
                    if (sx > 127) sx = 127;
                    g_local[0].stick_x = static_cast<int8_t>(sx);
                }
                if (md.y != 0) {
                    int sy = -static_cast<int>(md.y) * 8;
                    if (sy < -127) sy = -127;
                    if (sy > 127) sy = 127;
                    g_local[0].stick_y = static_cast<int8_t>(sy);
                }
            }
        }
    }

    // Merge PS2 USB Keyboard shortcuts into Player 1 (throttle to every 4th poll to avoid SIF RPC stalls)
    if (g_kbd_ready && poll_cnt > 180 && (poll_cnt & 3u) == 0u) {
        char ch = 0;
        while (PS2KbdRead(&ch) > 0) {
            g_local[0].connected = true;
            switch (ch) {
                case 'w': case 'W': g_local[0].n64_buttons |= N64_D_UP; break;
                case 's': case 'S': g_local[0].n64_buttons |= N64_D_DOWN; break;
                case 'a': case 'A': g_local[0].n64_buttons |= N64_D_LEFT; break;
                case 'd': case 'D': g_local[0].n64_buttons |= N64_D_RIGHT; break;
                case ' ':           g_local[0].n64_buttons |= N64_A; break;
                case 27: case '\b': g_local[0].n64_buttons |= N64_B; break;
                case '\r': case '\n': g_local[0].n64_buttons |= N64_START; break;
                case 'z': case 'Z': g_local[0].n64_buttons |= N64_Z; break;
                case 'q': case 'Q': g_local[0].n64_buttons |= N64_L; break;
                case 'e': case 'E': g_local[0].n64_buttons |= N64_R; break;
                default: break;
            }
        }
    }
}

PadState input_get_local(int port) {
    std::lock_guard<std::mutex> lock(g_input_mutex);
    if (port < 0 || port > 1) return {};
    return g_local[port];
}

bool input_is_connected(int player) {
    if (player == 0) return true;
    if (player == 1) {
        if (net_is_in_match()) return true;
        return input_get_local(1).connected;
    }
    return false;
}

bool input_get_n64(int player, uint16_t* buttons, float* x, float* y) {
    if (player < 0 || player > 1) return false;

    if (menu_is_open()) {
        *buttons = 0;
        *x = 0.0f;
        *y = 0.0f;
        return true;
    }

    if (net_is_in_match()) {
        NetInputFrame frame{};
        if (net_get_player_input(player, frame)) {
            *buttons = frame.buttons;
            *x = static_cast<float>(frame.stick_x) / 127.0f;
            *y = static_cast<float>(frame.stick_y) / 127.0f;
            return true;
        }
    }

    PadState st{};
    uint16_t latched = 0;
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        st = g_local[player];
        latched = g_latched_press[player];
        g_latched_press[player] = 0;
    }
    if (player == 1 && !st.connected) return false;
    *buttons = static_cast<uint16_t>(st.n64_buttons | latched);
    *x = static_cast<float>(st.stick_x) / 127.0f;
    *y = static_cast<float>(st.stick_y) / 127.0f;
    if (player == 0) prof::on_guest_input_read(*buttons);
    return true;
}

} // namespace sc64::ps2
