#include "ps2_prof.hpp"

#ifdef SC64_PROFILE

#include "ps2_config.hpp"
#include "ps2_gs_backend.hpp"
#include "ps2_menu.hpp"
#include "gfx_core_ps2/gfx.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#ifdef SC64_BENCH_STRESS
extern "C" {
#include "recomp.h"
void sc64_game_80133A38(uint8_t* rdram, recomp_context* ctx); // CreateUnit(unitType, x, y, player)
void sc64_game_80134E88(uint8_t* rdram, recomp_context* ctx); // FinishUnit_Pre + UpdateUnitStrength(unit)
}
#endif

namespace sc64::ps2::prof {

namespace {

using Clock = std::chrono::steady_clock;
Clock::time_point g_epoch{};

std::atomic<uint64_t> g_cur_vi{0};
std::atomic<uint32_t> g_acc_rom_us{0};
std::atomic<uint32_t> g_acc_rom_misses{0};
std::atomic<uint32_t> g_acc_conv_us{0};
std::atomic<uint32_t> g_acc_dma_us{0};
std::atomic<uint32_t> g_acc_vsync_us{0};
std::atomic<uint32_t> g_acc_flip_us{0};
std::atomic<uint32_t> g_acc_pres{0};
std::atomic<uint32_t> g_acc_input_polls{0};
std::atomic<uint32_t> g_acc_guest_reads{0};
std::atomic<uint64_t> g_phase_wait_us[5]{};
std::atomic<uint32_t> g_phase_wait_cnt[5]{};

#ifndef SC64_BENCH_GAMEPLAY
// ===================== STAGE 1 FMV PROFILER =====================
constexpr uint32_t MAX_RECORDS = 3000;

struct FrameRec {
    uint32_t idx;
    uint32_t vi_field;
    uint64_t t_us;
    uint32_t dt_us;
    uint32_t gbi_us;
    uint32_t rsi_us;
    uint32_t rom_us;
    uint32_t rom_misses;
    uint32_t conv_us;
    uint32_t dma_us;
    uint32_t vsync_us;
    uint32_t flip_us;
    uint32_t pres_delta;
    uint32_t aud_rate;
    uint32_t aud_buf;
    uint32_t aud_underruns;
    uint32_t aud_overruns;
    uint64_t aud_frames;
    uint32_t img_hash;
    uint16_t rect_w;
    uint16_t rect_h;
};

FrameRec g_recs[MAX_RECORDS]{};
uint32_t g_count = 0;
bool g_active = false;
bool g_dumped = false;
uint64_t g_fmv_start_us = 0;
uint64_t g_fmv_end_us = 0;
uint64_t g_prev_dl_us = 0;
uint64_t g_aud_start_frames = 0;
uint32_t g_aud_start_underruns = 0;
uint32_t g_aud_start_overruns = 0;
uint32_t g_fmv_start_vi = 0;
uint32_t g_fmv_end_vi = 0;
uint32_t g_end_state = 0;

void dump_fmv_now() {
    if (g_dumped || g_count == 0) return;
    g_dumped = true;
    const uint64_t dur_us = (g_fmv_end_us > g_fmv_start_us) ? (g_fmv_end_us - g_fmv_start_us) : 0;
    std::printf("\n---SC64_PROF_CSV_BEGIN---\n");
    std::printf("#meta,frames=%u,duration_us=%llu,start_vi=%u,end_vi=%u,end_state=%u,aud_rate=%u,aud_start_frames=%llu,aud_start_underruns=%u,aud_start_overruns=%u\n",
                g_count,
                static_cast<unsigned long long>(dur_us),
                g_fmv_start_vi, g_fmv_end_vi, g_end_state,
                g_recs[0].aud_rate,
                static_cast<unsigned long long>(g_aud_start_frames),
                g_aud_start_underruns, g_aud_start_overruns);
    std::printf("idx,vi,t_us,dt_us,gbi_us,rsi_us,rom_us,rom_m,conv_us,dma_us,vsync_us,flip_us,pres,aud_buf,aud_ur,aud_or,aud_frames,hash,w,h\n");
    for (uint32_t i = 0; i < g_count; ++i) {
        const auto& r = g_recs[i];
        std::printf("%u,%u,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%08X,%u,%u\n",
                    r.idx, r.vi_field,
                    static_cast<unsigned long long>(r.t_us),
                    r.dt_us, r.gbi_us, r.rsi_us, r.rom_us, r.rom_misses,
                    r.conv_us, r.dma_us, r.vsync_us, r.flip_us, r.pres_delta,
                    r.aud_buf, r.aud_underruns, r.aud_overruns,
                    static_cast<unsigned long long>(r.aud_frames),
                    r.img_hash, r.rect_w, r.rect_h);
    }
    std::printf("---SC64_PROF_CSV_END---\n");
    std::fflush(stdout);
}

#else
// ===================== STAGE 2 GAMEPLAY DEEP PROFILER =====================
constexpr uint32_t MAX_PHASE_RECS = 600;

struct GameplayRec {
    uint32_t idx;
    uint32_t vi_field;
    uint64_t t_us;
    uint32_t dt_us;
    uint32_t gbi_us;
    uint32_t rsi_us;
    uint32_t rom_us;
    uint32_t rom_misses;
    uint32_t conv_us;
    uint32_t dma_us;
    uint32_t vsync_us;
    uint32_t flip_us;
    uint32_t pres_delta;
    uint32_t input_polls;
    uint32_t guest_reads;
    uint32_t aud_ur;
    uint32_t aud_or;
    uint32_t img_hash;
    uint16_t rects_total;
    uint16_t rects_fill;
    uint16_t rects_untex;
    uint16_t rects_bg_fast;
    uint16_t rects_fallback;
    uint16_t rects_tmem;
    uint16_t rects_filtered;
    uint16_t rects_blended;
    uint16_t rects_ci4;
    uint16_t rects_ci8;
    uint16_t rects_rgba16;
    uint16_t rects_ia_i;
    uint32_t px_fill;
    uint32_t px_untex;
    uint32_t px_bg_fast;
    uint32_t px_fallback;
    uint32_t load_tile_cnt;
    uint32_t load_tlut_cnt;
    uint32_t snapshot_cnt;
    uint32_t input_range_checks;
    uint32_t t_load_tile_us;
    uint32_t t_load_tlut_us;
    uint32_t t_snapshot_us;
    uint32_t t_input_range_us;
    uint32_t t_bg_us;
    uint32_t t_fill_us;
    uint32_t t_untex_us;
    uint32_t t_bg_fast_us;
    uint32_t t_fallback_us;
};

struct PhaseBuf {
    const char* name;
    GameplayRec recs[MAX_PHASE_RECS];
    uint32_t count = 0;
    uint64_t start_us = 0;
    uint64_t end_us = 0;
    uint64_t prev_dl_us = 0;
    uint32_t start_vi = 0;
    uint32_t end_vi = 0;
    uint32_t start_aud_ur = 0;
    uint32_t start_aud_or = 0;
};

PhaseBuf g_menu_buf{"MENU_IDLE"};
PhaseBuf g_game_buf{"WASTELAND_IDLE"};

enum class BenchPhase {
    WAIT_BOOT = 0,
    SKIP_INTRO,
    MENU_IDLE,
    NAV_TO_SP,
    NAV_TO_EP1,
    NAV_TO_WASTELAND,
    WASTELAND_SETTLE,
    WASTELAND_IDLE,
    INPUT_PULSE_TEST,
    DONE
};

std::atomic<int> g_phase{int(BenchPhase::WAIT_BOOT)};
uint64_t g_phase_start_us = 0;
bool g_bench_dumped = false;
uint16_t g_last_guest_mode = 0;
uint32_t g_last_fe_state = 0;

// Short-press test (25 presses x 4 durations = 100 presses)
constexpr uint32_t PULSE_DURS_MS[4] = {50, 100, 150, 250};
constexpr uint32_t PULSES_PER_DUR = 25;
constexpr uint32_t TOTAL_PULSES = 4 * PULSES_PER_DUR;
constexpr uint16_t TEST_PS2_BTN = 0x0008u; // PAD_START? No, PAD_R1=0x0800 -> N64_R=0x0010 (harmless in gameplay!)
constexpr uint16_t TEST_PS2_R1  = 0x0800u;
constexpr uint16_t TEST_N64_R   = 0x0010u;

struct PulseStats {
    uint32_t injected[4]{};
    uint32_t seen[4]{};
    uint32_t dups[4]{};
    uint64_t lat_sum_us[4]{};
    uint32_t lat_max_us[4]{};
};
PulseStats g_pulse_stats{};
std::atomic<int> g_cur_pulse_idx{-1};
std::atomic<uint64_t> g_cur_pulse_start_us{0};
std::atomic<uint32_t> g_cur_pulse_seen_edges{0};
bool g_prev_guest_test_btn = false;

void enter_phase(BenchPhase p, uint64_t t) {
    const BenchPhase old_p = BenchPhase(g_phase.load(std::memory_order_relaxed));
    if (old_p == BenchPhase::MENU_IDLE || old_p == BenchPhase::WASTELAND_IDLE) {
        std::printf("[CPUWAIT:%s] idle=%llu(%u) gpoll=%llu(%u) ai=%llu(%u) line=%llu(%u) wext=%llu(%u) us\n",
                    old_p == BenchPhase::MENU_IDLE ? "MENU" : "WASTELAND",
                    (unsigned long long)g_phase_wait_us[0].load(), g_phase_wait_cnt[0].load(),
                    (unsigned long long)g_phase_wait_us[1].load(), g_phase_wait_cnt[1].load(),
                    (unsigned long long)g_phase_wait_us[2].load(), g_phase_wait_cnt[2].load(),
                    (unsigned long long)g_phase_wait_us[3].load(), g_phase_wait_cnt[3].load(),
                    (unsigned long long)g_phase_wait_us[4].load(), g_phase_wait_cnt[4].load());
    }
    for (int i = 0; i < 5; ++i) { g_phase_wait_us[i].store(0); g_phase_wait_cnt[i].store(0); }
    g_phase.store(int(p), std::memory_order_relaxed);
    g_phase_start_us = t;
    g_acc_rom_us.store(0); g_acc_rom_misses.store(0);
    g_acc_conv_us.store(0); g_acc_dma_us.store(0);
    g_acc_vsync_us.store(0); g_acc_flip_us.store(0);
    g_acc_pres.store(0); g_acc_input_polls.store(0);
    g_acc_guest_reads.store(0);
    std::printf("[BENCH] Phase -> %d at t=%.2fs (guest=%u fe=%u)\n",
                int(p), double(t) / 1e6, unsigned(g_last_guest_mode), g_last_fe_state);
    std::fflush(stdout);
}

void dump_phase_csv(const PhaseBuf& b) {
    const uint64_t dur_us = (b.end_us > b.start_us) ? (b.end_us - b.start_us) : 0;
    std::printf("#phase,name=%s,frames=%u,duration_us=%llu,start_vi=%u,end_vi=%u\n",
                b.name, b.count, static_cast<unsigned long long>(dur_us), b.start_vi, b.end_vi);
    std::printf("idx,vi,t_us,dt_us,gbi_us,rsi_us,rom_us,rom_m,conv_us,dma_us,vsync_us,flip_us,pres,in_poll,in_rd,aud_ur,aud_or,hash,"
                "r_tot,r_fill,r_untex,r_bgf,r_fb,r_tmem,r_filt,r_bld,r_ci4,r_ci8,r_rgba16,r_iai,"
                "px_fill,px_untex,px_bgf,px_fb,lt_cnt,tlut_cnt,snap_cnt,ir_chk,"
                "t_lt,t_tlut,t_snap,t_ir,t_bg,t_fill,t_untex,t_bgf,t_fb\n");
    for (uint32_t i = 0; i < b.count; ++i) {
        const auto& r = b.recs[i];
        std::printf("%u,%u,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%08X,"
                    "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
                    "%u,%u,%u,%u,%u,%u,%u,%u,"
                    "%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
                    r.idx, r.vi_field, static_cast<unsigned long long>(r.t_us),
                    r.dt_us, r.gbi_us, r.rsi_us, r.rom_us, r.rom_misses,
                    r.conv_us, r.dma_us, r.vsync_us, r.flip_us, r.pres_delta,
                    r.input_polls, r.guest_reads, r.aud_ur, r.aud_or, r.img_hash,
                    r.rects_total, r.rects_fill, r.rects_untex, r.rects_bg_fast,
                    r.rects_fallback, r.rects_tmem, r.rects_filtered, r.rects_blended,
                    r.rects_ci4, r.rects_ci8, r.rects_rgba16, r.rects_ia_i,
                    r.px_fill, r.px_untex, r.px_bg_fast, r.px_fallback,
                    r.load_tile_cnt, r.load_tlut_cnt, r.snapshot_cnt, r.input_range_checks,
                    r.t_load_tile_us, r.t_load_tlut_us, r.t_snapshot_us, r.t_input_range_us,
                    r.t_bg_us, r.t_fill_us, r.t_untex_us, r.t_bg_fast_us, r.t_fallback_us);
    }
}

void dump_gameplay_now() {
    if (g_bench_dumped) return;
    g_bench_dumped = true;
    // Measure real EE heap usage and largest contiguous free block
    struct mallinfo mi = mallinfo();
    size_t max_contig_kb = 0;
    for (size_t kb = 8192; kb >= 64; kb -= 64) {
        if (void* p = std::malloc(kb * 1024)) {
            max_contig_kb = kb;
            std::free(p);
            break;
        }
    }
    std::printf("\n---SC64_GAMEPLAY_PROF_BEGIN---\n");
    {
        const auto vs = gs_backend_get_vram_stats();
        const auto& cfg = config_get();
        std::printf("#stage4,preset=%s,mode=%s,aspect=%s,filter=%s,fog=%s,fb_kb=%u,arena_used_kb=%u,arena_total_kb=%u,"
                    "tex_hits=%llu,tex_misses=%llu,clut_hits=%llu,clut_misses=%llu,arena_wraps=%llu,state_saved=%llu\n",
                    config_preset_name(cfg.preset), config_videomode_name(vs.mode),
                    config_aspect_name(cfg.aspect_mode), config_filter_name(cfg.filter_mode),
                    config_fog_name(cfg.fog_filter), vs.fb_front_kb * 2u, vs.arena_used_kb, vs.arena_total_kb,
                    (unsigned long long)vs.tex_hits, (unsigned long long)vs.tex_misses,
                    (unsigned long long)vs.clut_hits, (unsigned long long)vs.clut_misses,
                    (unsigned long long)vs.arena_wraps, (unsigned long long)vs.state_changes_saved);
    }
    std::printf("#mem,arena_kb=%u,uordblks_kb=%u,fordblks_kb=%u,max_contig_kb=%u\n",
                unsigned(mi.arena / 1024), unsigned(mi.uordblks / 1024),
                unsigned(mi.fordblks / 1024), unsigned(max_contig_kb));
    dump_phase_csv(g_menu_buf);
    dump_phase_csv(g_game_buf);
    std::printf("#input_test");
    for (int i = 0; i < 4; ++i) {
        const uint32_t avg_us = g_pulse_stats.seen[i] ? uint32_t(g_pulse_stats.lat_sum_us[i] / g_pulse_stats.seen[i]) : 0;
        std::printf(",d%u_inj=%u,d%u_seen=%u,d%u_dup=%u,d%u_avg_us=%u,d%u_max_us=%u",
                    PULSE_DURS_MS[i], g_pulse_stats.injected[i],
                    PULSE_DURS_MS[i], g_pulse_stats.seen[i],
                    PULSE_DURS_MS[i], g_pulse_stats.dups[i],
                    PULSE_DURS_MS[i], avg_us,
                    PULSE_DURS_MS[i], g_pulse_stats.lat_max_us[i]);
    }
    std::printf("\n---SC64_GAMEPLAY_PROF_END---\n");
    std::fflush(stdout);
}

void record_into(PhaseBuf& b, uint64_t t, uint32_t gbi_us, uint32_t rsi_us,
                 uint32_t img_hash, const AudioSnap& audio, const sc64::gfx::GfxFrameStats* gfx) {
    if (b.count == 0) {
        b.start_us = t;
        b.prev_dl_us = t;
        b.start_vi = static_cast<uint32_t>(g_cur_vi.load(std::memory_order_relaxed));
        b.start_aud_ur = audio.underruns;
        b.start_aud_or = audio.overruns;
    }
    b.end_us = t;
    b.end_vi = static_cast<uint32_t>(g_cur_vi.load(std::memory_order_relaxed));
    if (b.count >= MAX_PHASE_RECS) return;
    GameplayRec& r = b.recs[b.count];
    r.idx = b.count;
    r.vi_field = b.end_vi;
    r.t_us = t - b.start_us;
    r.dt_us = static_cast<uint32_t>(t - b.prev_dl_us);
    r.gbi_us = gbi_us;
    r.rsi_us = rsi_us;
    r.rom_us = g_acc_rom_us.exchange(0, std::memory_order_relaxed);
    r.rom_misses = g_acc_rom_misses.exchange(0, std::memory_order_relaxed);
    r.conv_us = g_acc_conv_us.exchange(0, std::memory_order_relaxed);
    r.dma_us = g_acc_dma_us.exchange(0, std::memory_order_relaxed);
    r.vsync_us = g_acc_vsync_us.exchange(0, std::memory_order_relaxed);
    r.flip_us = g_acc_flip_us.exchange(0, std::memory_order_relaxed);
    r.pres_delta = g_acc_pres.exchange(0, std::memory_order_relaxed);
    r.input_polls = g_acc_input_polls.exchange(0, std::memory_order_relaxed);
    r.guest_reads = g_acc_guest_reads.exchange(0, std::memory_order_relaxed);
    r.aud_ur = audio.underruns - b.start_aud_ur;
    r.aud_or = audio.overruns - b.start_aud_or;
    r.img_hash = img_hash;
    if (gfx) {
        r.rects_total = static_cast<uint16_t>(gfx->rects_total);
        r.rects_fill = static_cast<uint16_t>(gfx->rects_fill);
        r.rects_untex = static_cast<uint16_t>(gfx->rects_untex);
        r.rects_bg_fast = static_cast<uint16_t>(gfx->rects_bg_fast);
        r.rects_fallback = static_cast<uint16_t>(gfx->rects_fallback);
        r.rects_tmem = static_cast<uint16_t>(gfx->rects_tmem);
        r.rects_filtered = static_cast<uint16_t>(gfx->rects_filtered);
        r.rects_blended = static_cast<uint16_t>(gfx->rects_blended);
        r.rects_ci4 = static_cast<uint16_t>(gfx->rects_ci4);
        r.rects_ci8 = static_cast<uint16_t>(gfx->rects_ci8);
        r.rects_rgba16 = static_cast<uint16_t>(gfx->rects_rgba16);
        r.rects_ia_i = static_cast<uint16_t>(gfx->rects_ia_i);
        r.px_fill = static_cast<uint32_t>(gfx->px_fill);
        r.px_untex = static_cast<uint32_t>(gfx->px_untex);
        r.px_bg_fast = static_cast<uint32_t>(gfx->px_bg_fast);
        r.px_fallback = static_cast<uint32_t>(gfx->px_fallback);
        r.load_tile_cnt = gfx->load_tile_cnt;
        r.load_tlut_cnt = gfx->load_tlut_cnt;
        r.snapshot_cnt = gfx->snapshot_cnt;
        r.input_range_checks = gfx->input_range_checks;
        r.t_load_tile_us = gfx->t_load_tile_us;
        r.t_load_tlut_us = gfx->t_load_tlut_us;
        r.t_snapshot_us = gfx->t_snapshot_us;
        r.t_input_range_us = gfx->t_input_range_us;
        r.t_bg_us = gfx->t_bg_us;
        r.t_fill_us = gfx->t_fill_us;
        r.t_untex_us = gfx->t_untex_us;
        r.t_bg_fast_us = gfx->t_bg_fast_us;
        r.t_fallback_us = gfx->t_fallback_us;
    }
    ++b.count;
    b.prev_dl_us = t;
}
#endif

} // namespace

uint64_t now_us() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - g_epoch).count());
}

void init() {
    g_epoch = Clock::now();
#ifndef SC64_BENCH_GAMEPLAY
    g_count = 0;
    g_active = false;
    g_dumped = false;
#else
    g_phase.store(int(BenchPhase::WAIT_BOOT), std::memory_order_relaxed);
    g_phase_start_us = 0;
    g_bench_dumped = false;
    g_menu_buf.count = 0;
    g_game_buf.count = 0;
    std::memset(&g_pulse_stats, 0, sizeof(g_pulse_stats));
#endif
}

void on_input_poll() {
    g_acc_input_polls.fetch_add(1u, std::memory_order_relaxed);
}

void add_cpu_wait_us(int kind, uint32_t us) {
    if (kind >= 0 && kind < 5) {
        g_phase_wait_us[kind].fetch_add(us, std::memory_order_relaxed);
        g_phase_wait_cnt[kind].fetch_add(1u, std::memory_order_relaxed);
    }
}

void on_guest_input_read(uint16_t n64_buttons) {
    g_acc_guest_reads.fetch_add(1u, std::memory_order_relaxed);
#ifdef SC64_BENCH_GAMEPLAY
    if (BenchPhase(g_phase.load(std::memory_order_relaxed)) == BenchPhase::INPUT_PULSE_TEST) {
        const bool pressed = (n64_buttons & TEST_N64_R) != 0;
        if (pressed && !g_prev_guest_test_btn) {
            const int pidx = g_cur_pulse_idx.load(std::memory_order_relaxed);
            if (pidx >= 0 && pidx < int(TOTAL_PULSES)) {
                const int bucket = pidx / int(PULSES_PER_DUR);
                const uint32_t edges = g_cur_pulse_seen_edges.fetch_add(1u, std::memory_order_relaxed);
                if (edges == 0) {
                    const uint64_t t = now_us();
                    const uint64_t ps = g_cur_pulse_start_us.load(std::memory_order_relaxed);
                    const uint32_t lat = (t >= ps) ? uint32_t(t - ps) : 0;
                    ++g_pulse_stats.seen[bucket];
                    g_pulse_stats.lat_sum_us[bucket] += lat;
                    if (lat > g_pulse_stats.lat_max_us[bucket]) g_pulse_stats.lat_max_us[bucket] = lat;
                } else {
                    ++g_pulse_stats.dups[bucket];
                }
            }
        }
        g_prev_guest_test_btn = pressed;
    } else {
        g_prev_guest_test_btn = false;
    }
#else
    (void)n64_buttons;
#endif
}

void on_vi_tick(uint64_t vi_field, uint32_t frontend_state, uint16_t guest_mode) {
    g_cur_vi.store(vi_field, std::memory_order_relaxed);
#ifndef SC64_BENCH_GAMEPLAY
    (void)guest_mode;
    if (g_active && !g_dumped && frontend_state != 25u) {
        g_fmv_end_us = now_us();
        g_fmv_end_vi = static_cast<uint32_t>(vi_field);
        g_end_state = frontend_state;
        g_active = false;
    }
#else
    g_last_guest_mode = guest_mode;
    g_last_fe_state = frontend_state;
    const uint64_t t = now_us();
    const BenchPhase ph = BenchPhase(g_phase.load(std::memory_order_relaxed));
    switch (ph) {
        case BenchPhase::WAIT_BOOT:
            if (guest_mode == 4 && frontend_state == 25) enter_phase(BenchPhase::SKIP_INTRO, t);
            else if (guest_mode == 4 && frontend_state == 0) enter_phase(BenchPhase::MENU_IDLE, t);
            break;
        case BenchPhase::SKIP_INTRO:
            if (guest_mode == 4 && frontend_state == 0) enter_phase(BenchPhase::MENU_IDLE, t);
            break;
        case BenchPhase::MENU_IDLE:
#ifdef SC64_BENCH_STAGE4_PRESET
            {
                static bool s_preset_applied = false;
                if (!s_preset_applied) {
                    s_preset_applied = true;
                    const auto p = GraphicsPreset(SC64_BENCH_STAGE4_PRESET);
                    config_apply_preset(p);
                    if (p == GraphicsPreset::Enhanced) {
                        Ps2Config c = config_get();
                        c.perf_osd = 1;
                        config_set(c);
                    }
                    config_save();
                    const auto& nc = config_get();
                    gs_backend_apply_video_mode(nc.video_mode, nc.offset_x, nc.offset_y);
                    std::printf("[STAGE4] Applied preset=%s mode=%s filter=%s fog=%s\n",
                                config_preset_name(nc.preset), config_videomode_name(nc.video_mode),
                                config_filter_name(nc.filter_mode), config_fog_name(nc.fog_filter));
                    std::fflush(stdout);
                }
            }
#endif
#if defined(SC64_BENCH_SCENARIO) || defined(SC64_BENCH_STRESS)
            if (t - g_phase_start_us >= 1'500'000ULL) enter_phase(BenchPhase::NAV_TO_SP, t);
#else
            if (t - g_phase_start_us >= 15'000'000ULL) enter_phase(BenchPhase::NAV_TO_SP, t);
#endif
            break;
        case BenchPhase::NAV_TO_SP:
            if (guest_mode == 4 && frontend_state == 6) enter_phase(BenchPhase::NAV_TO_EP1, t);
            break;
        case BenchPhase::NAV_TO_EP1:
            if (frontend_state == 7 || guest_mode == 12 || guest_mode == 1 || guest_mode == 3)
                enter_phase(BenchPhase::NAV_TO_WASTELAND, t);
            break;
        case BenchPhase::NAV_TO_WASTELAND:
            if (guest_mode == 3) enter_phase(BenchPhase::WASTELAND_SETTLE, t);
            break;
        case BenchPhase::WASTELAND_SETTLE:
            if (t - g_phase_start_us >= 3'000'000ULL) enter_phase(BenchPhase::WASTELAND_IDLE, t);
            break;
        case BenchPhase::WASTELAND_IDLE:
#ifdef SC64_BENCH_STRESS
            // 5 progressive live battle tiers (25, 50, 100, 150, 200 units x 20s = 100s + margin)
            if (t - g_phase_start_us >= 112'000'000ULL) enter_phase(BenchPhase::DONE, t);
#elif defined(SC64_BENCH_SCENARIO)
            // 6-minute continuous 1v4 Hunters AI stress run (6 tiers x 60s: ~25 -> 50 -> 100 -> 150 -> 200 units)
            if (t - g_phase_start_us >= 360'000'000ULL) enter_phase(BenchPhase::DONE, t);
#else
            if (t - g_phase_start_us >= 15'000'000ULL) enter_phase(BenchPhase::INPUT_PULSE_TEST, t);
#endif
            break;
        case BenchPhase::INPUT_PULSE_TEST:
            break;
        case BenchPhase::DONE:
            break;
    }
#endif
}

#ifdef SC64_BENCH_GAMEPLAY
bool bench_get_virtual_pad(uint16_t& raw_ps2_buttons, int8_t& stick_x, int8_t& stick_y) {
    raw_ps2_buttons = 0;
    stick_x = 0;
    stick_y = 0;
    const uint64_t t = now_us();
    const uint64_t elapsed_ms = (t >= g_phase_start_us) ? ((t - g_phase_start_us) / 1000ULL) : 0;
    const BenchPhase ph = BenchPhase(g_phase.load(std::memory_order_relaxed));

    constexpr uint16_t PS2_START = 0x0008u;
    constexpr uint16_t PS2_CROSS = 0x4000u;

    switch (ph) {
        case BenchPhase::SKIP_INTRO:
            // Press Start for 1200ms every 2500ms to skip splash & intro FMV reliably even at slow frame rates
            if (elapsed_ms > 500 && ((elapsed_ms % 2500) < 1200)) raw_ps2_buttons = PS2_START;
            return true;
        case BenchPhase::NAV_TO_SP:
            // Exercise Main Menu navigation (Down -> Down -> Up -> Up) then confirm Single Player with Cross!
            if (elapsed_ms >= 300 && elapsed_ms < 450) raw_ps2_buttons = 0x0040u;       // PAD_DOWN
            else if (elapsed_ms >= 750 && elapsed_ms < 900) raw_ps2_buttons = 0x0040u;  // PAD_DOWN
            else if (elapsed_ms >= 1200 && elapsed_ms < 1350) raw_ps2_buttons = 0x0010u;// PAD_UP
            else if (elapsed_ms >= 1650 && elapsed_ms < 1800) raw_ps2_buttons = 0x0010u;// PAD_UP
            else if (elapsed_ms >= 2200 && (((elapsed_ms - 2200) % 3000) < 1000)) raw_ps2_buttons = PS2_CROSS;
            return true;
        case BenchPhase::NAV_TO_EP1:
#ifdef SC64_BENCH_STRESS
            // Wait 2.5s for Single Player slide-in -> PAD_RIGHT (Scenario tab) -> 1x PAD_DOWN (1v1 Blood Bath) -> Cross!
            // Player 0 (Terran) vs Player 1 (Hostile Computer AI), zero briefings/tutorials!
            if (elapsed_ms >= 2500 && elapsed_ms < 2750) {
                raw_ps2_buttons = 0x0020u; // PAD_RIGHT -> Scenario tab
            } else if (elapsed_ms >= 3800 && elapsed_ms < 4000) {
                raw_ps2_buttons = 0x0040u; // 1x PAD_DOWN -> "1v1 Blood Bath"
            } else if (elapsed_ms >= 4800 && (((elapsed_ms - 4800) % 2500) < 600)) {
                raw_ps2_buttons = PS2_CROSS; // Launch 1v1 Blood Bath!
            }
            return true;
#elif defined(SC64_BENCH_SCENARIO)
            // Wait 2.5s for Episode I slide-in -> PAD_RIGHT (Scenario tab) -> 9x PAD_DOWN (1v4 Hunters) -> Cross!
            if (elapsed_ms >= 2500 && elapsed_ms < 2750) {
                raw_ps2_buttons = 0x0020u; // PAD_RIGHT -> Scenario tab
            } else if (elapsed_ms >= 4200 && elapsed_ms < 7800) {
                const uint64_t step = (elapsed_ms - 4200) % 400;
                if (step < 150) raw_ps2_buttons = 0x0040u; // 9x PAD_DOWN -> "1v4 Hunters"
            } else if (elapsed_ms >= 8200 && (((elapsed_ms - 8200) % 2500) < 600)) {
                raw_ps2_buttons = PS2_CROSS; // Launch 1v4 Hunters!
            }
            return true;
#else
            // Single Player menu: Episode I is default or top selection; hold Cross 1200ms every 3000ms
            if (elapsed_ms > 1500 && ((elapsed_ms % 3000) < 1200)) raw_ps2_buttons = PS2_CROSS;
            return true;
#endif
        case BenchPhase::NAV_TO_WASTELAND:
#ifdef SC64_BENCH_STRESS
            // Only press Cross to confirm scenario launch (NEVER press Start, which pauses gameplay!)
            if (elapsed_ms > 1000 && ((elapsed_ms % 2500) < 500)) {
                raw_ps2_buttons = PS2_CROSS;
            }
            return true;
#else
            // Mission location / Briefing: alternate Start & Cross to advance to Mission 1 Wasteland
            if (elapsed_ms > 1500) {
                const uint64_t slot = elapsed_ms % 4000;
                if (slot < 1200) raw_ps2_buttons = PS2_CROSS;
                else if (slot >= 2000 && slot < 3200) raw_ps2_buttons = PS2_START;
            }
            return true;
#endif
        case BenchPhase::WASTELAND_IDLE:
#ifdef SC64_BENCH_STRESS
            // Keep camera steady on the active battle arena so all 25..200 units fight in full view!
            return true;
#elif defined(SC64_BENCH_SCENARIO)
            // Continuous 1v4 Hunters stress: gently pan camera across map every 15s to observe AI bases & battles,
            // and also click Command Center / train SCVs occasionally while 4 AIs build 25 -> 200 units!
            {
                const uint64_t cyc = elapsed_ms % 20000;
                if (cyc >= 2000 && cyc < 3500)      { stick_x = 127;  stick_y = 0; }
                else if (cyc >= 7000 && cyc < 8500) { stick_x = 0;    stick_y = -127; }
                else if (cyc >= 12000 && cyc < 13500) { stick_x = -127; stick_y = 0; }
                else if (cyc >= 17000 && cyc < 18500) { stick_x = 0;    stick_y = 127; }
            }
            return true;
#else
            // Active gameplay exercise: move cursor in all directions, select unit, issue move order, scroll map!
            if (elapsed_ms >= 2000 && elapsed_ms < 3500) { stick_x = 100; stick_y = 0; }
            else if (elapsed_ms >= 3500 && elapsed_ms < 5000) { stick_x = 0; stick_y = -100; }
            else if (elapsed_ms >= 5000 && elapsed_ms < 6500) { stick_x = -100; stick_y = 0; }
            else if (elapsed_ms >= 6500 && elapsed_ms < 8000) { stick_x = 0; stick_y = 100; }
            else if (elapsed_ms >= 8500 && elapsed_ms < 8800) { raw_ps2_buttons = PS2_CROSS; } // Select
            else if (elapsed_ms >= 9500 && elapsed_ms < 10500) { stick_x = 120; stick_y = -60; } // Move cursor
            else if (elapsed_ms >= 10600 && elapsed_ms < 10900) { raw_ps2_buttons = 0x2000u; } // Circle (B = order)
            else if (elapsed_ms >= 11500 && elapsed_ms < 13500) { stick_x = -127; stick_y = -127; } // Edge map scroll
            return true;
#endif
        case BenchPhase::INPUT_PULSE_TEST: {
            // 100 timed pulses (25x50ms, 25x100ms, 25x150ms, 25x250ms), each followed by 150ms gap
            uint64_t cursor_ms = 500; // initial settle
            int active_idx = -1;
            bool btn_down = false;
            for (uint32_t i = 0; i < TOTAL_PULSES; ++i) {
                const uint32_t dur = PULSE_DURS_MS[i / PULSES_PER_DUR];
                const uint64_t end_on = cursor_ms + dur;
                const uint64_t end_gap = end_on + 150;
                if (elapsed_ms >= cursor_ms && elapsed_ms < end_gap) {
                    active_idx = int(i);
                    btn_down = (elapsed_ms < end_on);
                    break;
                }
                cursor_ms = end_gap;
            }
            if (active_idx < 0 && elapsed_ms >= cursor_ms) {
                g_cur_pulse_idx.store(-1, std::memory_order_relaxed);
                enter_phase(BenchPhase::DONE, t);
                return true;
            }
            const int prev_idx = g_cur_pulse_idx.load(std::memory_order_relaxed);
            if (active_idx != prev_idx && active_idx >= 0) {
                g_cur_pulse_idx.store(active_idx, std::memory_order_relaxed);
                g_cur_pulse_start_us.store(t, std::memory_order_relaxed);
                g_cur_pulse_seen_edges.store(0, std::memory_order_relaxed);
                ++g_pulse_stats.injected[active_idx / PULSES_PER_DUR];
            }
            if (btn_down) raw_ps2_buttons = TEST_PS2_R1;
            return true;
        }
        default:
            return true;
    }
}
#endif

void add_rom_read_us(uint32_t us, uint32_t misses) {
#ifndef SC64_BENCH_GAMEPLAY
    if (!g_active) return;
#endif
    g_acc_rom_us.fetch_add(us, std::memory_order_relaxed);
    g_acc_rom_misses.fetch_add(misses, std::memory_order_relaxed);
}

void add_present_metrics(uint32_t conv_us, uint32_t dma_us, uint32_t vsync_us, uint32_t flip_us) {
#ifndef SC64_BENCH_GAMEPLAY
    if (!g_active) return;
#endif
    g_acc_conv_us.fetch_add(conv_us, std::memory_order_relaxed);
    g_acc_dma_us.fetch_add(dma_us, std::memory_order_relaxed);
    g_acc_vsync_us.fetch_add(vsync_us, std::memory_order_relaxed);
    g_acc_flip_us.fetch_add(flip_us, std::memory_order_relaxed);
    g_acc_pres.fetch_add(1u, std::memory_order_relaxed);
}

void on_dl_complete(uint32_t gbi_us, uint32_t rsi_us, uint32_t rect_w, uint32_t rect_h,
                    uint32_t img_hash, uint32_t frontend_state, const AudioSnap& audio,
                    uint16_t guest_mode, const sc64::gfx::GfxFrameStats* gfx) {
#ifndef SC64_BENCH_GAMEPLAY
    (void)guest_mode; (void)gfx;
    if (g_dumped) return;
    const uint64_t t = now_us();
    const bool is_fmv_rect = (rect_w >= 300 && rect_w <= 320 && rect_h >= 90 && rect_h <= 110);
    if (!g_active) {
        if (is_fmv_rect) {
            g_active = true;
            g_count = 0;
            g_fmv_start_us = t;
            g_prev_dl_us = t;
            g_fmv_start_vi = static_cast<uint32_t>(g_cur_vi.load(std::memory_order_relaxed));
            g_aud_start_frames = audio.total_stereo_frames;
            g_aud_start_underruns = audio.underruns;
            g_aud_start_overruns = audio.overruns;
            g_acc_rom_us.store(0); g_acc_rom_misses.store(0);
            g_acc_conv_us.store(0); g_acc_dma_us.store(0);
            g_acc_vsync_us.store(0); g_acc_flip_us.store(0);
            g_acc_pres.store(0);
        } else {
            return;
        }
    } else if (frontend_state != 25u && !is_fmv_rect && g_count >= 50) {
        g_fmv_end_us = t;
        g_fmv_end_vi = static_cast<uint32_t>(g_cur_vi.load(std::memory_order_relaxed));
        g_end_state = frontend_state;
        g_active = false;
        return;
    }

    if (g_count < MAX_RECORDS) {
        FrameRec& r = g_recs[g_count];
        r.idx = g_count;
        r.vi_field = static_cast<uint32_t>(g_cur_vi.load(std::memory_order_relaxed));
        r.t_us = t - g_fmv_start_us;
        r.dt_us = static_cast<uint32_t>(t - g_prev_dl_us);
        r.gbi_us = gbi_us;
        r.rsi_us = rsi_us;
        r.rom_us = g_acc_rom_us.exchange(0, std::memory_order_relaxed);
        r.rom_misses = g_acc_rom_misses.exchange(0, std::memory_order_relaxed);
        r.conv_us = g_acc_conv_us.exchange(0, std::memory_order_relaxed);
        r.dma_us = g_acc_dma_us.exchange(0, std::memory_order_relaxed);
        r.vsync_us = g_acc_vsync_us.exchange(0, std::memory_order_relaxed);
        r.flip_us = g_acc_flip_us.exchange(0, std::memory_order_relaxed);
        r.pres_delta = g_acc_pres.exchange(0, std::memory_order_relaxed);
        r.aud_rate = audio.sample_rate;
        r.aud_buf = audio.buffered_samples;
        r.aud_underruns = audio.underruns - g_aud_start_underruns;
        r.aud_overruns = audio.overruns - g_aud_start_overruns;
        r.aud_frames = audio.total_stereo_frames - g_aud_start_frames;
        r.img_hash = img_hash;
        r.rect_w = static_cast<uint16_t>(rect_w);
        r.rect_h = static_cast<uint16_t>(rect_h);
        ++g_count;
        g_prev_dl_us = t;
    } else {
        g_fmv_end_us = t;
        g_fmv_end_vi = static_cast<uint32_t>(g_cur_vi.load(std::memory_order_relaxed));
        g_end_state = frontend_state;
        g_active = false;
    }
#else
    (void)rect_w; (void)rect_h; (void)frontend_state; (void)guest_mode;
    const uint64_t t = now_us();
    const BenchPhase ph = BenchPhase(g_phase.load(std::memory_order_relaxed));
    if (ph == BenchPhase::MENU_IDLE) {
        record_into(g_menu_buf, t, gbi_us, rsi_us, img_hash, audio, gfx);
    } else if (ph == BenchPhase::WASTELAND_IDLE) {
#ifdef SC64_BENCH_STRESS
        static constexpr uint32_t STRESS_TARGETS[5] = {25, 50, 100, 150, 200};
        static uint32_t s_btier = 0;
        static uint64_t s_btier_start_us = 0;
        static uint64_t s_btier_prev_us = 0;
        static uint32_t s_btier_frames = 0;
        static uint32_t s_btier_unique = 0;
        static uint32_t s_btier_prev_hash = 0;
        static uint64_t s_btier_gbi_sum = 0;
        static uint64_t s_btier_rsi_sum = 0;
        static uint32_t s_btier_rom_m = 0;
        static uint32_t s_btier_start_ur = 0;
        static uint32_t s_btier_start_or = 0;
        static uint32_t s_btier_dts[1024];
        static uint32_t s_btier_dt_n = 0;
        extern std::atomic<uint32_t> g_stress_active_total;
        extern std::atomic<uint32_t> g_stress_p0_combat;
        extern std::atomic<uint32_t> g_stress_p1_combat;
        extern std::atomic<uint32_t> g_stress_spawned_tier;
        extern std::atomic<uint32_t> g_stress_cur_tier;
        if (s_btier < 5) {
            if (s_btier_start_us == 0) {
                s_btier_start_us = t;
                s_btier_prev_us = t;
                s_btier_prev_hash = img_hash;
                s_btier_start_ur = audio.underruns;
                s_btier_start_or = audio.overruns;
            }
            const uint32_t dt = uint32_t(t - s_btier_prev_us);
            s_btier_prev_us = t;
            ++s_btier_frames;
            if (s_btier_frames > 2 && s_btier_dt_n < 1024) {
                s_btier_dts[s_btier_dt_n++] = dt;
            }
            if (img_hash != s_btier_prev_hash) { ++s_btier_unique; s_btier_prev_hash = img_hash; }
            s_btier_gbi_sum += gbi_us;
            s_btier_rsi_sum += rsi_us;
            s_btier_rom_m += g_acc_rom_misses.exchange(0, std::memory_order_relaxed);
            g_acc_rom_us.store(0, std::memory_order_relaxed);
            if (t - s_btier_start_us >= 20'000'000ULL) {
                const double dur_s = double(t - s_btier_start_us) / 1e6;
                uint32_t p95 = 0, p99 = 0, worst = 0;
                if (s_btier_dt_n > 0) {
                    std::sort(s_btier_dts, s_btier_dts + s_btier_dt_n);
                    p95 = s_btier_dts[(s_btier_dt_n * 95) / 100];
                    p99 = s_btier_dts[(s_btier_dt_n * 99) / 100];
                    worst = s_btier_dts[s_btier_dt_n - 1];
                }
                struct mallinfo mi = mallinfo();
                const uint32_t spawned = g_stress_spawned_tier.exchange(0, std::memory_order_relaxed);
                std::printf("[BATTLE_TIER] tier=%u target=%u active=%u p0=%u p1=%u spawned=%u dur_s=%.2f "
                            "frames=%u unique=%u dl_fps=%.2f unique_fps=%.2f "
                            "dt_mean_ms=%.2f dt_p95_ms=%.2f dt_p99_ms=%.2f dt_worst_ms=%.2f "
                            "gbi_ms=%.3f rsi_ms=%.3f rom_m=%u aud_ur=%u aud_or=%u heap_kb=%u\n",
                            s_btier, STRESS_TARGETS[s_btier],
                            g_stress_active_total.load(std::memory_order_relaxed),
                            g_stress_p0_combat.load(std::memory_order_relaxed),
                            g_stress_p1_combat.load(std::memory_order_relaxed),
                            spawned, dur_s, s_btier_frames, s_btier_unique,
                            double(s_btier_frames) / dur_s, double(s_btier_unique) / dur_s,
                            (dur_s * 1000.0) / double(s_btier_frames ? s_btier_frames : 1),
                            double(p95) / 1000.0, double(p99) / 1000.0, double(worst) / 1000.0,
                            double(s_btier_gbi_sum) / 1000.0 / double(s_btier_frames ? s_btier_frames : 1),
                            double(s_btier_rsi_sum) / 1000.0 / double(s_btier_frames ? s_btier_frames : 1),
                            s_btier_rom_m, audio.underruns - s_btier_start_ur, audio.overruns - s_btier_start_or,
                            unsigned(mi.uordblks / 1024));
                std::fflush(stdout);
                ++s_btier;
                g_stress_cur_tier.store(s_btier, std::memory_order_relaxed);
                s_btier_start_us = t;
                s_btier_frames = 0; s_btier_unique = 0; s_btier_dt_n = 0;
                s_btier_gbi_sum = 0; s_btier_rsi_sum = 0; s_btier_rom_m = 0;
                s_btier_start_ur = audio.underruns;
                s_btier_start_or = audio.overruns;
            }
        }
#elif defined(SC64_BENCH_SCENARIO)
        // Log per-60s stress tier summary (T0..T5) with zero per-frame printf!
        static uint32_t s_tier = 0;
        static uint64_t s_tier_start_us = 0;
        static uint64_t s_tier_prev_us = 0;
        static uint32_t s_tier_frames = 0;
        static uint32_t s_tier_unique = 0;
        static uint32_t s_tier_prev_hash = 0;
        static uint64_t s_tier_gbi_sum = 0;
        static uint64_t s_tier_rsi_sum = 0;
        static uint32_t s_tier_worst_dt = 0;
        static uint32_t s_tier_rom_m = 0;
        static uint32_t s_tier_start_ur = 0;
        static uint32_t s_tier_start_or = 0;
        if (s_tier_start_us == 0) {
            s_tier_start_us = t;
            s_tier_prev_us = t;
            s_tier_prev_hash = img_hash;
            s_tier_start_ur = audio.underruns;
            s_tier_start_or = audio.overruns;
        }
        const uint32_t dt = uint32_t(t - s_tier_prev_us);
        s_tier_prev_us = t;
        ++s_tier_frames;
        if (img_hash != s_tier_prev_hash) { ++s_tier_unique; s_tier_prev_hash = img_hash; }
        s_tier_gbi_sum += gbi_us;
        s_tier_rsi_sum += rsi_us;
        if (dt > s_tier_worst_dt && s_tier_frames > 2) s_tier_worst_dt = dt;
        s_tier_rom_m += g_acc_rom_misses.exchange(0, std::memory_order_relaxed);
        g_acc_rom_us.store(0, std::memory_order_relaxed);
        if (t - s_tier_start_us >= 60'000'000ULL) {
            const double dur_s = double(t - s_tier_start_us) / 1e6;
            struct mallinfo mi = mallinfo();
            std::printf("[STRESS_TIER] tier=T%u dur_s=%.2f frames=%u unique=%u dl_fps=%.2f unique_fps=%.2f "
                        "dt_mean_ms=%.2f dt_worst_ms=%.2f gbi_ms=%.3f rsi_ms=%.3f rom_m=%u aud_ur=%u aud_or=%u heap_kb=%u\n",
                        s_tier, dur_s, s_tier_frames, s_tier_unique,
                        double(s_tier_frames) / dur_s, double(s_tier_unique) / dur_s,
                        (dur_s * 1000.0) / double(s_tier_frames ? s_tier_frames : 1),
                        double(s_tier_worst_dt) / 1000.0,
                        double(s_tier_gbi_sum) / 1000.0 / double(s_tier_frames ? s_tier_frames : 1),
                        double(s_tier_rsi_sum) / 1000.0 / double(s_tier_frames ? s_tier_frames : 1),
                        s_tier_rom_m, audio.underruns - s_tier_start_ur, audio.overruns - s_tier_start_or,
                        unsigned(mi.uordblks / 1024));
            std::fflush(stdout);
            ++s_tier;
            s_tier_start_us = t;
            s_tier_frames = 0; s_tier_unique = 0;
            s_tier_gbi_sum = 0; s_tier_rsi_sum = 0;
            s_tier_worst_dt = 0; s_tier_rom_m = 0;
            s_tier_start_ur = audio.underruns;
            s_tier_start_or = audio.overruns;
        }
#endif
        record_into(g_game_buf, t, gbi_us, rsi_us, img_hash, audio, gfx);
    }
#endif
}

void maybe_dump_if_finished(uint32_t frontend_state, uint16_t guest_mode) {
#ifndef SC64_BENCH_GAMEPLAY
    (void)guest_mode;
    if (!g_active && !g_dumped && g_count > 0) {
        if (g_end_state == 0) g_end_state = frontend_state;
        dump_fmv_now();
    }
#else
    (void)frontend_state; (void)guest_mode;
    if (BenchPhase(g_phase.load(std::memory_order_relaxed)) == BenchPhase::DONE && !g_bench_dumped) {
        dump_gameplay_now();
    }
#endif
}

#ifdef SC64_BENCH_STRESS
std::atomic<uint32_t> g_stress_active_total{0};
std::atomic<uint32_t> g_stress_p0_combat{0};
std::atomic<uint32_t> g_stress_p1_combat{0};
std::atomic<uint32_t> g_stress_spawned_tier{0};
std::atomic<uint32_t> g_stress_cur_tier{0};
#endif

} // namespace sc64::ps2::prof

#ifdef SC64_STRESS_FUNC_PROF
namespace {
struct FnProfSlot {
    uint32_t fn;
    uint32_t calls;
    uint64_t self_cyc;
    uint64_t total_cyc;
};
constexpr uint32_t FN_PROF_MASK = 8191u; // 8192 slots > 4245 funcs
static FnProfSlot g_fn_prof_tab[FN_PROF_MASK + 1u]{};
struct FnProfFrame {
    uint32_t fn;
    uint32_t start_c;
    uint64_t child_c;
};
constexpr int FN_PROF_MAX_DEPTH = 128;
static FnProfFrame g_fn_stack[FN_PROF_MAX_DEPTH];
static int g_fn_depth = 0;
static uint32_t g_guest_sp_ref = 0;
static std::atomic<bool> g_fn_prof_on{false};
static bool g_fn_prof_dumped = false;

static inline uint32_t ee_read_sp() {
    uint32_t sp;
    asm volatile("move %0, $sp" : "=r"(sp));
    return sp;
}

static inline uint32_t ee_read_count() {
    uint32_t c;
    asm volatile("mfc0 %0, $9" : "=r"(c));
    return c;
}

static inline FnProfSlot* fn_prof_find(uint32_t fn) {
    uint32_t idx = ((fn >> 2) * 2654435761u) & FN_PROF_MASK;
    for (uint32_t i = 0; i < 64; ++i) {
        FnProfSlot& s = g_fn_prof_tab[(idx + i) & FN_PROF_MASK];
        if (s.fn == fn) return &s;
        if (s.fn == 0) { s.fn = fn; return &s; }
    }
    return nullptr;
}

static void fn_prof_dump(uint32_t frames) {
    if (g_fn_prof_dumped) return;
    g_fn_prof_dumped = true;
    g_fn_prof_on.store(false, std::memory_order_relaxed);
    static FnProfSlot sorted[FN_PROF_MASK + 1u];
    uint32_t n = 0;
    uint64_t sum_self = 0;
    for (uint32_t i = 0; i <= FN_PROF_MASK; ++i) {
        if (g_fn_prof_tab[i].fn != 0 && g_fn_prof_tab[i].calls > 0) {
            sorted[n++] = g_fn_prof_tab[i];
            sum_self += g_fn_prof_tab[i].self_cyc;
        }
    }
    std::sort(sorted, sorted + n, [](const FnProfSlot& a, const FnProfSlot& b) {
        return a.self_cyc > b.self_cyc;
    });
    std::printf("\n---SC64_FUNC_PROF_BEGIN (frames=%u total_self_ms=%.1f)---\n",
                frames, double(sum_self) / 294912.0);
    const uint32_t lim = (n < 35) ? n : 35;
    for (uint32_t i = 0; i < lim; ++i) {
        const auto& s = sorted[i];
        const double pct = sum_self ? (100.0 * double(s.self_cyc) / double(sum_self)) : 0.0;
        const double self_ms = double(s.self_cyc) / 294912.0;
        const double tot_ms = double(s.total_cyc) / 294912.0;
        std::printf("[FPROF] #%02u fn=0x%08X self_pct=%5.2f%% self_ms=%7.1f tot_ms=%7.1f calls=%u\n",
                    i + 1, s.fn, pct, self_ms, tot_ms, s.calls);
    }
    std::printf("---SC64_FUNC_PROF_END---\n");
    std::fflush(stdout);
}
} // namespace

extern "C" void __attribute__((no_instrument_function))
__cyg_profile_func_enter(void* this_fn, void* /*call_site*/) {
    if (!g_fn_prof_on.load(std::memory_order_relaxed)) return;
    if (((ee_read_sp() ^ g_guest_sp_ref) >> 16) != 0) return;
    if (g_fn_depth < FN_PROF_MAX_DEPTH) {
        g_fn_stack[g_fn_depth].fn = uint32_t(uintptr_t(this_fn));
        g_fn_stack[g_fn_depth].start_c = ee_read_count();
        g_fn_stack[g_fn_depth].child_c = 0;
    }
    ++g_fn_depth;
}

extern "C" void __attribute__((no_instrument_function))
__cyg_profile_func_exit(void* /*this_fn*/, void* /*call_site*/) {
    if (!g_fn_prof_on.load(std::memory_order_relaxed)) return;
    if (((ee_read_sp() ^ g_guest_sp_ref) >> 16) != 0) return;
    if (g_fn_depth <= 0) return;
    --g_fn_depth;
    if (g_fn_depth < FN_PROF_MAX_DEPTH) {
        const uint32_t end_c = ee_read_count();
        const auto& f = g_fn_stack[g_fn_depth];
        const uint64_t tot = uint32_t(end_c - f.start_c);
        const uint64_t self = (tot > f.child_c) ? (tot - f.child_c) : 0;
        if (g_fn_depth > 0) g_fn_stack[g_fn_depth - 1].child_c += tot;
        if (FnProfSlot* slot = fn_prof_find(f.fn)) {
            ++slot->calls;
            slot->self_cyc += self;
            slot->total_cyc += tot;
        }
    }
}
#endif

#ifdef SC64_BENCH_STRESS
extern "C" void sc64_bench_stress_guest_tick(uint8_t* rdram, recomp_context* ctx) {
    using namespace sc64::ps2::prof;
    if (BenchPhase(g_phase.load(std::memory_order_relaxed)) != BenchPhase::WASTELAND_IDLE) return;
    if (g_last_guest_mode != 3) return;

    static constexpr uint32_t TARGETS[5] = {25, 50, 100, 150, 200};
    const uint32_t tier = g_stress_cur_tier.load(std::memory_order_relaxed);
    if (tier >= 5) return;

    static bool s_arena_init = false;
    static int32_t s_arena_x = 0, s_arena_y = 0;
    static uint8_t s_human_pl = 0;
    static uint8_t s_enemy_pl = 1;
    static int32_t s_last_tier = -1;
    static uint32_t s_grid_idx = 0;

    // 1. Walk both unit lists (0x80114630 = visible/active, 0x80114648 = hidden/secondary)
    uint32_t active_total = uint32_t(MEM_W(0x4690, int32_t(0x80110000)));
    const uint32_t head30 = uint32_t(MEM_W(0x4630, int32_t(0x80110000)));
    const uint32_t head48 = uint32_t(MEM_W(0x4648, int32_t(0x80110000)));
    const uint32_t heads[2] = {head30, head48};

    // One-time scan to discover exact human & hostile enemy playerIds in 1v1 Blood Bath
    static bool s_probed = false;
    if (!s_probed) {
        s_probed = true;
        uint32_t pl_counts[12] = {};
        for (int li = 0; li < 2; ++li) {
            uint32_t u = heads[li];
            for (uint32_t guard = 0; guard < 200 && u >= 0x80000000u && u < 0x80800000u; ++guard) {
                const uint8_t pl = uint8_t(MEM_BU(0x4C, int32_t(u)));
                if (pl < 12) ++pl_counts[pl];
                u = uint32_t(MEM_W(0x4, int32_t(u)));
            }
        }
        int found = 0;
        for (uint8_t p = 0; p < 8; ++p) {
            if (pl_counts[p] > 0) {
                if (found == 0) { s_human_pl = p; found = 1; }
                else if (found == 1) { s_enemy_pl = p; found = 2; break; }
            }
        }
        if (found < 2) { s_human_pl = 0; s_enemy_pl = 1; }
        std::printf("[STRESS_PROBE] active=%u human_pl=%u enemy_pl=%u pl_counts=[%u,%u,%u,%u,%u,%u,%u,%u]\n",
                    active_total, unsigned(s_human_pl), unsigned(s_enemy_pl),
                    pl_counts[0], pl_counts[1], pl_counts[2], pl_counts[3],
                    pl_counts[4], pl_counts[5], pl_counts[6], pl_counts[7]);
        std::fflush(stdout);
    }

    uint32_t p0_c = 0, p1_c = 0;
    for (int li = 0; li < 2; ++li) {
        uint32_t u = heads[li];
        for (uint32_t guard = 0; guard < 1000 && u >= 0x80000000u && u < 0x80800000u; ++guard) {
            const uint8_t pl = uint8_t(MEM_BU(0x4C, int32_t(u)));
            const uint16_t ut = uint16_t(MEM_HU(0x64, int32_t(u)));
            const int32_t hp = int32_t(MEM_W(0x8, int32_t(u)));
            if (hp > 0 && ut < 0x6Au) {
                if (pl == s_human_pl) {
                    ++p0_c;
                    if (!s_arena_init) {
                        const uint32_t spr = uint32_t(MEM_W(0xC, int32_t(u)));
                        if (spr >= 0x80000000u && spr < 0x80800000u) {
                            s_arena_x = int16_t(MEM_H(0x14, int32_t(spr)));
                            s_arena_y = int16_t(MEM_H(0x16, int32_t(spr)));
                            s_arena_init = true;
                        }
                    }
                } else if (pl == s_enemy_pl) {
                    ++p1_c;
                }
            }
            u = uint32_t(MEM_W(0x4, int32_t(u)));
        }
    }
    g_stress_active_total.store(active_total, std::memory_order_relaxed);
    g_stress_p0_combat.store(p0_c, std::memory_order_relaxed);
    g_stress_p1_combat.store(p1_c, std::memory_order_relaxed);

    if (!s_arena_init) return;

    const uint32_t target = TARGETS[tier];
    const uint32_t target_p0 = (target + 1) / 2;
    const uint32_t target_p1 = target / 2;

    if (int32_t(tier) != s_last_tier) {
        s_last_tier = int32_t(tier);
        s_grid_idx = 0;
#ifdef SC64_STRESS_FUNC_PROF
        if (tier == 2) {
            g_guest_sp_ref = ee_read_sp();
            g_fn_depth = 0;
            g_fn_prof_on.store(true, std::memory_order_relaxed);
        } else if (tier == 3 && !g_fn_prof_dumped) {
            fn_prof_dump(170);
        }
#endif
        std::printf("[STRESS_SPAWN] tier=%u target=%u enemy_pl=%u arena=(%d,%d) cur_active=%u cur_p0=%u cur_p1=%u\n",
                    tier, target, unsigned(s_enemy_pl), int(s_arena_x), int(s_arena_y), active_total, p0_c, p1_c);
        std::fflush(stdout);
    }

    if ((p0_c >= target_p0 && p1_c >= target_p1) || active_total >= 820) return;

    int32_t map_w = int32_t(MEM_HU(0x2ECC, int32_t(0x800A0000)));
    int32_t map_h = int32_t(MEM_HU(0x2ECE, int32_t(0x800A0000)));
    if (map_w < 512) map_w = 3072;
    if (map_h < 512) map_h = 3072;

    static constexpr uint16_t TERRAN_TYPES[4] = {0x00, 0x00, 0x20, 0x02}; // Marine, Marine, Firebat, Vulture
    static constexpr uint16_t ZERG_TYPES[4]   = {0x25, 0x25, 0x26, 0x26}; // Zergling, Zergling, Hydralisk, Hydralisk

    auto spawn_one = [&](uint16_t utype, int32_t sx, int32_t sy, uint8_t player) -> bool {
        if (sx < 96) sx = 96;
        if (sx > map_w - 96) sx = map_w - 96;
        if (sy < 96) sy = 96;
        if (sy > map_h - 96) sy = map_h - 96;
        recomp_context saved = *ctx;
        ctx->r29 = ADD32(ctx->r29, -0x40);
        ctx->r4 = utype;
        ctx->r5 = uint32_t(sx);
        ctx->r6 = uint32_t(sy);
        ctx->r7 = player;
        sc64_game_80133A38(rdram, ctx);
        const uint32_t unit_ptr = uint32_t(ctx->r2);
        if (unit_ptr != 0) {
            ctx->r4 = unit_ptr;
            sc64_game_80134E88(rdram, ctx);
        }
        *ctx = saved;
        return unit_ptr != 0;
    };

    // Spawn up to 12 units per frame, alternating Terran (left) and Zerg (right) right in camera view!
    uint32_t spawned_now = 0;
    for (uint32_t k = 0; k < 12 && active_total < 820; ++k) {
        const bool need_p0 = (p0_c < target_p0);
        const bool need_p1 = (p1_c < target_p1);
        if (!need_p0 && !need_p1) break;
        const bool do_p0 = need_p0 && (!need_p1 || (p0_c <= p1_c));
        const uint32_t slot = s_grid_idx++;
        const int32_t row = int32_t(slot % 12) - 6;
        const int32_t col = int32_t((slot / 12) % 8);
        if (do_p0) {
            const int32_t sx = s_arena_x - 24 - col * 16;
            const int32_t sy = s_arena_y + row * 16;
            if (spawn_one(TERRAN_TYPES[slot & 3], sx, sy, s_human_pl)) {
                ++p0_c; ++active_total; ++spawned_now;
            }
        } else {
            const int32_t sx = s_arena_x + 24 + col * 16;
            const int32_t sy = s_arena_y + row * 16;
            if (spawn_one(ZERG_TYPES[slot & 3], sx, sy, s_enemy_pl)) {
                ++p1_c; ++active_total; ++spawned_now;
            }
        }
    }
    if (spawned_now > 0) {
        g_stress_spawned_tier.fetch_add(spawned_now, std::memory_order_relaxed);
    }
}
#endif

#endif
