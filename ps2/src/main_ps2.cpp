#include "ps2_iop.hpp"
#include "ps2_config.hpp"
#include "ps2_rom.hpp"
#include "ps2_flash.hpp"
#include "ps2_audio.hpp"
#include "ps2_input.hpp"
#include "ps2_net.hpp"
#include "ps2_menu.hpp"
#include "ps2_prof.hpp"
#include "ps2_gfx.hpp"
#include "ps2_gs_backend.hpp"

#include "guest_poll.hpp"
#include <librecomp/game.hpp>
#include <librecomp/overlays.hpp>
#include <librecomp/rsp.hpp>
#include <ultramodern/ultramodern.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

extern "C" {
#include "funcs.h"
#include "recomp_overlays.inl"
}

namespace {

using Clock = std::chrono::steady_clock;
Clock::time_point g_started;
std::atomic<uint64_t> g_fields{0};
std::atomic<uint32_t> g_idle_polls{0}, g_guest_polls{0}, g_ai_polls{0}, g_line_polls{0};
uint8_t* g_rdram_ptr = nullptr;

uint32_t quick_rdram_checksum(const uint8_t* rdram) {
    if (!rdram) return 0;
    // Fast deterministic sample hash of game state memory for PS2 netplay desync detection
    uint32_t h = 2166136261u;
    const uint32_t* w = reinterpret_cast<const uint32_t*>(rdram + 0x100000);
    for (uint32_t i = 0; i < 4096; i += 16) {
        h ^= w[i];
        h *= 16777619u;
    }
    return h;
}

void on_vi() {
    const uint64_t f = ++g_fields;
#ifdef SC64_PROFILE
    const uint32_t fe_state = g_rdram_ptr ? *reinterpret_cast<const uint32_t*>(g_rdram_ptr + 0x000D1170u) : 0u;
    const uint16_t g_mode = g_rdram_ptr ? *reinterpret_cast<const uint16_t*>(g_rdram_ptr + 0x000A5AB6u) : 0u;
    sc64::ps2::prof::on_vi_tick(f, fe_state, g_mode);
#else
    (void)f;
#endif
    // Poll physical DualShock 2 at guaranteed 60 Hz on VI thread so 50ms button taps are never missed!
    sc64::ps2::input_poll();
    const auto p0 = sc64::ps2::input_get_local(0);
    sc64::ps2::NetInputFrame local_in{p0.n64_buttons, p0.stick_x, p0.stick_y};
    sc64::ps2::net_tick_frame(local_in, quick_rdram_checksum(g_rdram_ptr));
}

extern "C" void ps2_present_if_dirty(void);

void on_update(void*) {
    sc64::ps2::input_poll();
    sc64::ps2::menu_update(sc64::ps2::input_get_local(0).raw_ps2_buttons);
    sc64::ps2::flash_tick();
    ps2_present_if_dirty();
#ifdef SC64_PROFILE
    const uint32_t fe_state = g_rdram_ptr ? *reinterpret_cast<const uint32_t*>(g_rdram_ptr + 0x000D1170u) : 0u;
    const uint16_t g_mode = g_rdram_ptr ? *reinterpret_cast<const uint16_t*>(g_rdram_ptr + 0x000A5AB6u) : 0u;
    sc64::ps2::prof::maybe_dump_if_finished(fe_state, g_mode);
#endif
}

void on_error(const char* message) {
    std::printf("[RUNTIME ERROR] %s\n", message ? message : "(null)");
}

ultramodern::input::connected_device_info_t device_info(int player) {
    using namespace ultramodern::input;
    const bool connected = sc64::ps2::input_is_connected(player);
    return {connected ? Device::Controller : Device::None,
            connected ? Pak::RumblePak : Pak::None};
}

void boot_callback(uint8_t* rdram, recomp_context*) {
    g_rdram_ptr = rdram;
    std::printf("[SC64] boot_callback entered (rdram=%p) - launching StarCraft 64 entrypoint!\n", (void*)rdram);
    // Match observed cold N64 OS globals for StarCraft 64 (USA)
    MEM_W(0, int64_t(int32_t(0x80000314))) = 1;
}

} // namespace

// --- Required C hooks referenced by StarCraft 64 N64Recomp recipe & patched runtime ---
extern "C" void sc64_capture_submit(uint8_t*, const OSTask*) {}
extern "C" void sc64_idle_poll(uint8_t* rdram)  {
    ++g_idle_polls;
#ifdef SC64_PROFILE
    const uint64_t t0 = sc64::ps2::prof::now_us();
    sc64::runtime::idle_boundary(rdram);
    sc64::ps2::prof::add_cpu_wait_us(0, uint32_t(sc64::ps2::prof::now_us() - t0));
#else
    sc64::runtime::idle_boundary(rdram);
#endif
}
extern "C" void sc64_guest_poll(uint8_t* rdram) {
    const uint32_t c = ++g_guest_polls;
    // Only hit external-message queue & yield every 16th spin iteration to avoid 2000/s mutex/yield thrash
    if ((c & 15u) != 0u) return;
#ifdef SC64_PROFILE
    const uint64_t t0 = sc64::ps2::prof::now_us();
    sc64::runtime::busy_wait_boundary(rdram);
    sc64::ps2::prof::add_cpu_wait_us(1, uint32_t(sc64::ps2::prof::now_us() - t0));
#else
    sc64::runtime::busy_wait_boundary(rdram);
#endif
}
extern "C" uint32_t sc64_ai_status(uint8_t* rdram) {
    ++g_ai_polls;
#ifdef SC64_PROFILE
    const uint64_t t0 = sc64::ps2::prof::now_us();
    const uint32_t r = sc64::runtime::ai_status_boundary(rdram, [] { return sc64::ps2::audio_ai_status(); });
    sc64::ps2::prof::add_cpu_wait_us(2, uint32_t(sc64::ps2::prof::now_us() - t0));
    return r;
#else
    return sc64::runtime::ai_status_boundary(rdram, [] { return sc64::ps2::audio_ai_status(); });
#endif
}
extern "C" void osViGetCurrentLine_recomp(uint8_t* rdram, recomp_context* ctx) {
    ++g_line_polls;
#ifdef SC64_PROFILE
    const uint64_t t0 = sc64::ps2::prof::now_us();
    sc64::runtime::guest_boundary(rdram, 0);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - g_started).count();
    ctx->r2 = sc64::runtime::vi_current_line(elapsed, g_fields.load());
    sc64::ps2::prof::add_cpu_wait_us(3, uint32_t(sc64::ps2::prof::now_us() - t0));
#else
    sc64::runtime::guest_boundary(rdram, 0);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - g_started).count();
    ctx->r2 = sc64::runtime::vi_current_line(elapsed, g_fields.load());
#endif
}

// Desktop UI observer hooks (no-ops on PS2 since PS2 renders native N64 UI directly)
extern "C" void sc64_ui_font(uint8_t*, recomp_context*, unsigned) {}
extern "C" void sc64_ui_blit(uint8_t*, recomp_context*) {}
extern "C" void sc64_ui_briefing(uint8_t*, recomp_context*, unsigned) {}
extern "C" void sc64_ui_hud_begin(uint8_t*, recomp_context*) {}
extern "C" void sc64_ui_hud_font(uint8_t*, recomp_context*, unsigned) {}
extern "C" void sc64_ui_hud_end(uint8_t*, recomp_context*) {}
extern "C" void sc64_ui_hud_present(uint8_t*, recomp_context*) {}
extern "C" void sc64_ui_main(uint8_t*, recomp_context*, unsigned) {}
extern "C" void sc64_ui_pick(uint8_t*, recomp_context*, unsigned) {}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    std::printf("\n========================================\n");
    std::printf("  StarCraft 64 - Native PlayStation 2 Port\n");
    std::printf("  Static Recompilation (MIPS R5900 EE)\n");
    std::printf("========================================\n");

    sc64::ps2::prof::init();
    const auto iop = sc64::ps2::init_iop_modules();
    sc64::ps2::gfx_init();
    sc64::ps2::gfx_show_status_screen("STARCRAFT 64 PS2", "Initializing PS2 hardware...");

    sc64::ps2::input_init(iop.pad_loaded, iop.mouse_loaded, iop.kbd_loaded);
    sc64::ps2::audio_init(iop.audsrv_loaded);

    std::string save_path;
    sc64::ps2::flash_init(iop.mc_loaded, save_path);
    sc64::ps2::input_load_settings();
    sc64::ps2::config_load();
    sc64::ps2::input_poll();
    sc64::ps2::config_check_boot_safe_mode(sc64::ps2::input_get_local(0).raw_ps2_buttons);
    {
        const auto& cfg = sc64::ps2::config_get();
        sc64::ps2::gs_backend_apply_video_mode(cfg.video_mode, cfg.offset_x, cfg.offset_y);
    }

    // Initialize PS2 Network Adapter (SMAP/DEV9 + ps2ip lwIP)
    sc64::ps2::net_init(iop.net_loaded);

    std::string rom_path, rom_err;
    if (!sc64::ps2::rom_open_auto(rom_path, rom_err)) {
        std::printf("[FATAL] %s\n", rom_err.c_str());
        sc64::ps2::menu_set_open(true);
        while (true) {
            sc64::ps2::input_poll();
            sc64::ps2::gfx_show_status_screen("STARCRAFT 64 PS2 - ROM NOT FOUND",
                                              rom_err.c_str(),
                                              "Place SC64.Z64 on DVD, USB (mass:), or host:");
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    recomp::overlays::register_overlays(
        {section_table, ARRLEN(section_table), ARRLEN(section_table)},
        {nullptr, 0});

    recomp::GameEntry game{};
    game.rom_hash = 0;
    game.internal_name = "STARCRAFT64";
    game.display_name = "StarCraft 64 PS2";
    game.game_id = u8"sc64-ntsc-u";
    game.save_type = recomp::SaveType::Flashram;
    game.is_enabled = true;
    game.entrypoint_address = int64_t(int32_t(0x80000400));
    game.entrypoint = recomp_entrypoint;
    game.on_init_callback = boot_callback;
    recomp::register_game(game);

    recomp::Configuration config{};
    config.project_version = {1, 0, 0};
    config.window_handle = reinterpret_cast<void*>(1);
    config.renderer_callbacks.create_render_context = sc64::ps2::create_ps2_renderer;
    config.rsp_callbacks.get_rsp_microcode = [](const OSTask*) -> RspUcodeFunc* { return nullptr; };
    config.audio_callbacks = {
        sc64::ps2::audio_queue_samples,
        sc64::ps2::audio_samples_remaining,
        sc64::ps2::audio_set_frequency
    };
    config.input_callbacks.get_input = sc64::ps2::input_get_n64;
    config.input_callbacks.set_rumble = sc64::ps2::input_set_rumble;
    config.input_callbacks.get_connected_device_info = device_info;
    config.events_callbacks.vi_callback = on_vi;
    config.error_handling_callbacks.message_box = on_error;
    config.gfx_callbacks.update_gfx = on_update;

    g_started = Clock::now();
    recomp::start_game(game.game_id, "");
    recomp::start(config);

    sc64::ps2::net_shutdown();
    sc64::ps2::audio_shutdown();
    sc64::ps2::rom_close();
    sc64::ps2::gfx_shutdown();
    return 0;
}
