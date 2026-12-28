// Pure PS2 gsKit hardware backend (isolated from N64 ultra64.h to avoid u32 typedef conflict).
// Stage 4.1/4.3: State-change dedup, VRAM telemetry, dynamic video modes (480i/480p/576i/512x448),
// targeted SyncDCache, and native GS hardware overlay rendering.
#include "ps2_gs_backend.hpp"
#include "ps2_config.hpp"
#include "ps2_menu.hpp"
#include "ps2_prof.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <mutex>

extern "C" {
#include <kernel.h>
#include <dmaKit.h>
#include <gsKit.h>
#include <gsInline.h>
}

namespace sc64::ps2 {

namespace {
constexpr int TEX_W = 320;
constexpr int TEX_H = 240;
constexpr int HW_TEX_MAX_BYTES = 640 * 512 * 2; // 640 KiB (covers 640x512 PSMT8 or 640x480 CT16)

GSGLOBAL* g_gs = nullptr;
GSTEXTURE g_fb_tex{};
uint32_t* g_fb_rgba = nullptr;
uint8_t*  g_tex_scratch = nullptr;
uint32_t* g_clut_scratch = nullptr;
uint32_t* g_i8_clut = nullptr;
uint32_t* g_i8_clut_soft = nullptr;
u32 g_arena_base = 0;
u32 g_arena_cur  = 0;
u32 g_arena_end  = 0x3F8000u; // Leave 32 KiB safety margin below 4 MiB GS VRAM top

VideoModeId g_cur_mode = VideoModeId::Ntsc480i;
int g_base_start_x = 0;
int g_base_start_y = 0;
int8_t g_cur_off_x = 0;
int8_t g_cur_off_y = 0;

struct TexCacheEntry {
    uint32_t raw_addr;
    int w, h, pad_w;
    uint32_t hash;
    u32 vram_addr;
    uint32_t last_frame;
};
struct ClutCacheEntry {
    uint32_t hash;
    u32 vram_addr;
    uint32_t last_frame;
};
constexpr int MAX_TEX_CACHE = 48;
constexpr int MAX_CLUT_CACHE = 48;
TexCacheEntry g_tex_cache[MAX_TEX_CACHE]{};
ClutCacheEntry g_clut_cache[MAX_CLUT_CACHE]{};
int g_tex_cache_count = 0;
int g_clut_cache_count = 0;
uint32_t g_hw_frame_id = 0;

// Stage 4.1 GS state-change tracking & VRAM telemetry
bool g_cur_alpha_en = false;
bool g_cur_alpha_reg_set = false;
uint64_t g_tex_hits = 0;
uint64_t g_tex_misses = 0;
uint64_t g_clut_hits = 0;
uint64_t g_clut_misses = 0;
uint64_t g_arena_wraps = 0;
uint64_t g_state_saved = 0;
uint32_t g_frame_draws = 0;
uint32_t g_last_frame_draws = 0;

std::mutex g_gs_mutex;
s32 g_vsync_sema = -1;
int g_vsync_cb_id = -1;

int vblank_sema_cb(int) {
    if (g_vsync_sema >= 0) {
        iSignalSema(g_vsync_sema);
    }
    ExitHandler();
    return 0;
}

inline u32 align256(u32 v) { return (v + 255u) & ~255u; }

void reset_vram_cache() {
    g_arena_cur = g_arena_base;
    g_tex_cache_count = 0;
    g_clut_cache_count = 0;
}

inline void set_alpha_state(bool blend) {
    if (blend == g_cur_alpha_en) {
        ++g_state_saved;
        return;
    }
    g_cur_alpha_en = blend;
    if (blend) {
        g_gs->PrimAlphaEnable = GS_SETTING_ON;
        if (!g_cur_alpha_reg_set) {
            gsKit_set_primalpha(g_gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
            g_cur_alpha_reg_set = true;
        }
    } else {
        g_gs->PrimAlphaEnable = GS_SETTING_OFF;
    }
}

u32 arena_alloc(u32 bytes) {
    bytes = align256(bytes);
    if (g_arena_cur + bytes > g_arena_end) {
        gsKit_queue_exec(g_gs);
        ++g_arena_wraps;
        reset_vram_cache();
    }
    const u32 addr = g_arena_cur;
    g_arena_cur += bytes;
    return addr;
}

u32 get_or_upload_clut(const uint32_t* clut_csm1_256, uint32_t clut_hash) {
    for (int i = 0; i < g_clut_cache_count; ++i) {
        if (g_clut_cache[i].hash == clut_hash) {
            g_clut_cache[i].last_frame = g_hw_frame_id;
            ++g_clut_hits;
            return g_clut_cache[i].vram_addr;
        }
    }
    ++g_clut_misses;
    const u32 clut_bytes = gsKit_texture_size(16, 16, GS_PSM_CT32);
    u32 clut_vram = 0;
    if (g_clut_cache_count < MAX_CLUT_CACHE) {
        clut_vram = arena_alloc(clut_bytes);
        if (g_clut_cache_count < MAX_CLUT_CACHE) {
            g_clut_cache[g_clut_cache_count++] = {clut_hash, clut_vram, g_hw_frame_id};
        }
    } else {
        int victim = 0;
        for (int i = 1; i < MAX_CLUT_CACHE; ++i) {
            if (g_clut_cache[i].last_frame < g_clut_cache[victim].last_frame) victim = i;
        }
        if (g_clut_cache[victim].last_frame == g_hw_frame_id) gsKit_queue_exec(g_gs);
        clut_vram = g_clut_cache[victim].vram_addr;
        g_clut_cache[victim] = {clut_hash, clut_vram, g_hw_frame_id};
    }
    std::memcpy(g_clut_scratch, clut_csm1_256, 256 * sizeof(uint32_t));
    SyncDCache(g_clut_scratch, g_clut_scratch + 256);
    gsKit_texture_send(reinterpret_cast<u32*>(g_clut_scratch), 16, 16,
                       clut_vram, GS_PSM_CT32, 1, GS_CLUT_PALLETE);
    return clut_vram;
}

void emit_t8_sprite(int pad_w, int h, u32 tex_vram, u32 clut_vram,
                    float dx0, float dy0, float dx1, float dy1,
                    float u0, float v0, float u1, float v1,
                    uint8_t mr, uint8_t mg, uint8_t mb, uint8_t ma,
                    bool filter, bool blend) {
    GSTEXTURE tex{};
    tex.Width = pad_w;
    tex.Height = h;
    tex.PSM = GS_PSM_T8;
    tex.ClutPSM = GS_PSM_CT32;
    tex.TBW = static_cast<u32>(pad_w / 64);
    tex.Mem = reinterpret_cast<u32*>(g_tex_scratch);
    tex.Clut = reinterpret_cast<u32*>(g_clut_scratch);
    tex.Vram = tex_vram;
    tex.VramClut = clut_vram;
    tex.Filter = filter ? GS_FILTER_LINEAR : GS_FILTER_NEAREST;
    tex.ClutStorageMode = GS_CLUT_STORAGE_CSM1;
    tex.Delayed = 0;

    set_alpha_state(blend);
    ++g_frame_draws;
    gsKit_prim_sprite_texture(g_gs, &tex,
                              dx0, dy0, u0, v0,
                              dx1, dy1, u1, v1,
                              1, GS_SETREG_RGBAQ(mr, mg, mb, ma, 0x00));
}

void configure_gs_mode_locked(VideoModeId mode, int8_t off_x, int8_t off_y) {
    g_gs->PSM = GS_PSM_CT32;
    g_gs->PSMZ = GS_PSMZ_16S;
    g_gs->ZBuffering = GS_SETTING_OFF;
    g_gs->DoubleBuffering = GS_SETTING_ON;
    g_gs->PrimAlphaEnable = GS_SETTING_OFF;

    switch (mode) {
        case VideoModeId::Ntsc480p:
            g_gs->Mode = GS_MODE_DTV_480P;
            g_gs->Interlace = GS_NONINTERLACED;
            g_gs->Field = GS_FRAME;
            g_gs->Width = 640;
            g_gs->Height = 480;
            break;
        case VideoModeId::Pal576i:
            g_gs->Mode = GS_MODE_PAL;
            g_gs->Interlace = GS_INTERLACED;
            g_gs->Field = GS_FIELD;
            g_gs->Width = 640;
            g_gs->Height = 512;
            break;
        case VideoModeId::Perf480i:
            g_gs->Mode = GS_MODE_NTSC;
            g_gs->Interlace = GS_INTERLACED;
            g_gs->Field = GS_FIELD;
            g_gs->Width = 512;
            g_gs->Height = 448;
            break;
        case VideoModeId::Ntsc480i:
        default:
            g_gs->Mode = GS_MODE_NTSC;
            g_gs->Interlace = GS_INTERLACED;
            g_gs->Field = GS_FIELD;
            g_gs->Width = 640;
            g_gs->Height = 448;
            break;
    }

    gsKit_vram_clear(g_gs);
    gsKit_init_screen(g_gs);
    g_base_start_x = g_gs->StartX;
    g_base_start_y = g_gs->StartY;
    if (off_x != 0 || off_y != 0) {
        gsKit_set_display_offset(g_gs, off_x, off_y);
    }
    gsKit_mode_switch(g_gs, GS_ONESHOT);

    g_cur_mode = mode;
    g_cur_off_x = off_x;
    g_cur_off_y = off_y;
    g_cur_alpha_en = false;
    g_cur_alpha_reg_set = false;

    // Allocate base pointer right after front+back framebuffers (zero overlap guaranteed!)
    g_arena_base = align256(gsKit_vram_alloc(g_gs, 256, GSKIT_ALLOC_USERBUFFER));
    g_fb_tex.Vram = g_arena_base;
    reset_vram_cache();

    const uint32_t fb_kb = uint32_t(g_gs->Width) * uint32_t(g_gs->Height) * 4u / 1024u;
    std::printf("[GFX] Mode=%s (%dx%d %s) | FB=2x%u KiB | VRAM Arena=0x%X..0x%X (%u KiB free)\n",
                config_videomode_name(mode), g_gs->Width, g_gs->Height,
                (g_gs->Interlace == GS_NONINTERLACED) ? "480p" : "interlaced",
                fb_kb, g_arena_base, g_arena_end,
                unsigned((g_arena_end > g_arena_base) ? ((g_arena_end - g_arena_base) / 1024u) : 0u));
}

} // namespace

bool gs_backend_init() {
    std::lock_guard<std::mutex> lock(g_gs_mutex);
    if (g_gs) return true;

    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC,
                D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);

    g_gs = gsKit_init_global();
    if (!g_gs) return false;

    g_fb_rgba = reinterpret_cast<uint32_t*>(memalign(64, size_t(TEX_W) * TEX_H * sizeof(uint32_t)));
    g_tex_scratch = reinterpret_cast<uint8_t*>(memalign(64, HW_TEX_MAX_BYTES));
    g_clut_scratch = reinterpret_cast<uint32_t*>(memalign(64, 256 * sizeof(uint32_t)));
    g_i8_clut = reinterpret_cast<uint32_t*>(memalign(64, 256 * sizeof(uint32_t)));
    g_i8_clut_soft = reinterpret_cast<uint32_t*>(memalign(64, 256 * sizeof(uint32_t)));
    if (!g_fb_rgba || !g_tex_scratch || !g_clut_scratch || !g_i8_clut || !g_i8_clut_soft) return false;
    std::memset(g_fb_rgba, 0, size_t(TEX_W) * TEX_H * sizeof(uint32_t));

    // Pre-build CSM1-swizzled I8 CLUTs for Fog of War:
    // 1. Standard linear alpha (authentic N64)
    // 2. Soft smoothstep alpha (smoother visual fog transitions; preserves 0=clear and 255=shroud exactly)
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t csm1 = (i & 0xE7u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
        const uint32_t a_lin = (i * 128u + 127u) / 255u;
        g_i8_clut[csm1] = (a_lin << 24) | 0x00FFFFFFu;

        const float t = static_cast<float>(i) / 255.0f;
        const float sm = t * t * (3.0f - 2.0f * t);
        const uint32_t a_soft = static_cast<uint32_t>(sm * 128.0f + 0.5f);
        g_i8_clut_soft[csm1] = (a_soft << 24) | 0x00FFFFFFu;
    }

    std::memset(&g_fb_tex, 0, sizeof(g_fb_tex));
    g_fb_tex.Width   = TEX_W;
    g_fb_tex.Height  = TEX_H;
    g_fb_tex.PSM     = GS_PSM_CT32;
    g_fb_tex.Mem     = reinterpret_cast<u32*>(g_fb_rgba);
    g_fb_tex.Filter  = GS_FILTER_LINEAR;
    g_fb_tex.TBW     = TEX_W / 64;
    g_fb_tex.Delayed = 0;

    const auto& cfg = config_get();
    configure_gs_mode_locked(cfg.video_mode, cfg.offset_x, cfg.offset_y);

    ee_sema_t sema{};
    sema.init_count = 0;
    sema.max_count = 1;
    sema.option = 0;
    g_vsync_sema = CreateSema(&sema);
    if (g_vsync_sema >= 0) {
        g_vsync_cb_id = gsKit_add_vsync_handler(vblank_sema_cb);
    }

    std::printf("[GFX] PS2 GS ready (vsync_irq=%d)\n", g_vsync_cb_id);
    return true;
}

bool gs_backend_apply_video_mode(VideoModeId mode, int8_t offset_x, int8_t offset_y) {
    std::lock_guard<std::mutex> lock(g_gs_mutex);
    if (!g_gs) return false;
    if (mode == g_cur_mode && offset_x == g_cur_off_x && offset_y == g_cur_off_y) return true;
    gsKit_queue_exec(g_gs);
    if (mode == g_cur_mode) {
        g_gs->StartX = g_base_start_x;
        g_gs->StartY = g_base_start_y;
        gsKit_set_display_offset(g_gs, offset_x, offset_y);
        g_cur_off_x = offset_x;
        g_cur_off_y = offset_y;
        return true;
    }
    configure_gs_mode_locked(mode, offset_x, offset_y);
    return true;
}

GsVramStats gs_backend_get_vram_stats() {
    GsVramStats s{};
    if (!g_gs) return s;
    s.width = g_gs->Width;
    s.height = g_gs->Height;
    s.mode = g_cur_mode;
    const uint32_t fb_kb = uint32_t(g_gs->Width) * uint32_t(g_gs->Height) * 4u / 1024u;
    s.fb_front_kb = fb_kb;
    s.fb_back_kb = fb_kb;
    s.zbuf_kb = 0;
    s.arena_base_addr = g_arena_base;
    s.arena_total_kb = (g_arena_end > g_arena_base) ? ((g_arena_end - g_arena_base) / 1024u) : 0u;
    s.arena_used_kb = (g_arena_cur > g_arena_base) ? ((g_arena_cur - g_arena_base) / 1024u) : 0u;
    s.tex_cache_slots = static_cast<uint32_t>(g_tex_cache_count);
    s.clut_cache_slots = static_cast<uint32_t>(g_clut_cache_count);
    s.tex_hits = g_tex_hits;
    s.tex_misses = g_tex_misses;
    s.clut_hits = g_clut_hits;
    s.clut_misses = g_clut_misses;
    s.arena_wraps = g_arena_wraps;
    s.state_changes_saved = g_state_saved;
    s.last_frame_draws = g_last_frame_draws;
    return s;
}

void gs_backend_shutdown() {
    std::lock_guard<std::mutex> lock(g_gs_mutex);
    if (g_vsync_cb_id >= 0) {
        gsKit_remove_vsync_handler(g_vsync_cb_id);
        g_vsync_cb_id = -1;
    }
    if (g_vsync_sema >= 0) {
        DeleteSema(g_vsync_sema);
        g_vsync_sema = -1;
    }
    if (g_fb_rgba)      { free(g_fb_rgba); g_fb_rgba = nullptr; }
    if (g_tex_scratch)  { free(g_tex_scratch); g_tex_scratch = nullptr; }
    if (g_clut_scratch) { free(g_clut_scratch); g_clut_scratch = nullptr; }
    if (g_i8_clut)      { free(g_i8_clut); g_i8_clut = nullptr; }
    if (g_i8_clut_soft) { free(g_i8_clut_soft); g_i8_clut_soft = nullptr; }
    if (g_gs) {
        gsKit_deinit_global(g_gs);
        g_gs = nullptr;
    }
}

bool gs_backend_valid() {
    return g_gs != nullptr && g_fb_rgba != nullptr;
}

uint32_t* gs_backend_lock_fb(int& out_w, int& out_h) {
    g_gs_mutex.lock();
    out_w = TEX_W;
    out_h = TEX_H;
    return g_fb_rgba;
}

void gs_backend_unlock_only() {
    g_gs_mutex.unlock();
}

void gs_backend_present_and_unlock(int src_w, int src_h, uint32_t conv_us, bool is_ct16) {
    if (g_gs && g_fb_rgba) {
        reset_vram_cache();
        const auto& cfg = config_get();
        g_cur_alpha_en = false;
        g_cur_alpha_reg_set = false;
        g_gs->PrimAlphaEnable = GS_SETTING_OFF;
        gsKit_clear(g_gs, GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x00, 0x00));

        g_fb_tex.Width  = src_w;
        g_fb_tex.Height = src_h;
        g_fb_tex.PSM    = is_ct16 ? GS_PSM_CT16 : GS_PSM_CT32;
        g_fb_tex.TBW    = src_w / 64;
        g_fb_tex.Vram   = g_arena_base;
        g_fb_tex.Filter = (cfg.filter_mode == FilterMode::Nearest) ? GS_FILTER_NEAREST : GS_FILTER_LINEAR;

        // Compute viewport honoring aspect ratio (4:3 vs 16:9 Safe Pillarbox) & overscan
        const float gw = static_cast<float>(g_gs->Width);
        const float gh = static_cast<float>(g_gs->Height);
        const float ov = static_cast<float>(cfg.overscan_pct) / 100.0f;
        float vw = gw * ov;
        float vh = gh * ov;
        if (cfg.aspect_mode == AspectMode::Widescreen16x9Safe) {
            // Preserve exact 4:3 proportions inside 16:9 output (width = 75% of 16:9 frame)
            vw = vw * 0.75f;
        }
        const float vx0 = (gw - vw) * 0.5f;
        const float vy0 = (gh - vh) * 0.5f;
        const uint8_t br = static_cast<uint8_t>((uint32_t(cfg.brightness_pct) * 128u) / 100u);

#ifdef SC64_PROFILE
        const uint64_t t0 = prof::now_us();
#endif
        const size_t fb_bytes = size_t(src_w) * size_t(src_h) * (is_ct16 ? 2u : 4u);
        SyncDCache(g_fb_rgba, reinterpret_cast<uint8_t*>(g_fb_rgba) + fb_bytes);
        gsKit_texture_upload(g_gs, &g_fb_tex);
        gsKit_prim_sprite_texture(
            g_gs, &g_fb_tex,
            vx0, vy0, 0.0f, 0.0f,
            vx0 + vw, vy0 + vh,
            static_cast<float>(src_w), static_cast<float>(src_h),
            1, GS_SETREG_RGBAQ(br, br, br, 0x80, 0x00));

        // Render native GS hardware overlay (PS2 Options Menu, OSD, Prompts) right on top!
        menu_render_gs_overlay(g_gs->Width, g_gs->Height);

        gsKit_queue_exec(g_gs);
#ifdef SC64_PROFILE
        const uint64_t t1 = prof::now_us();
#endif
        if (g_vsync_sema >= 0 && g_vsync_cb_id >= 0) {
            WaitSema(g_vsync_sema);
#ifdef SC64_PROFILE
            const uint64_t t2 = prof::now_us();
#endif
            gsKit_display_buffer(g_gs);
            gsKit_switch_context(g_gs);
#ifdef SC64_PROFILE
            const uint64_t t3 = prof::now_us();
            prof::add_present_metrics(conv_us,
                                      static_cast<uint32_t>(t1 - t0),
                                      static_cast<uint32_t>(t2 - t1),
                                      static_cast<uint32_t>(t3 - t2));
#endif
        } else {
            gsKit_sync_flip(g_gs);
        }
    }
    (void)conv_us;
    g_gs_mutex.unlock();
}

// ===================== NATIVE PS2 HARDWARE GS RENDERER =====================

const uint32_t* gs_hw_i8_clut(bool soft_smooth) {
    return soft_smooth ? g_i8_clut_soft : g_i8_clut;
}
uint8_t* gs_hw_get_tex_scratch() { return g_tex_scratch; }

bool gs_hw_begin_frame(int& out_gs_w, int& out_gs_h) {
    g_gs_mutex.lock();
    if (!g_gs || !g_tex_scratch) {
        g_gs_mutex.unlock();
        return false;
    }
    ++g_hw_frame_id;
    g_frame_draws = 0;
    out_gs_w = g_gs->Width;
    out_gs_h = g_gs->Height;
    g_cur_alpha_en = false;
    g_cur_alpha_reg_set = false;
    g_gs->PrimAlphaEnable = GS_SETTING_OFF;
    gsKit_set_clamp(g_gs, GS_CMODE_CLAMP);
    gsKit_clear(g_gs, GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x00, 0x00));
    return true;
}

void gs_hw_draw_solid(float x0, float y0, float x1, float y1,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool blend) {
    set_alpha_state(blend);
    const uint32_t pa = (uint32_t(a) * 128u + 127u) / 255u;
    ++g_frame_draws;
    gsKit_prim_sprite(g_gs, x0, y0, x1, y1, 1, GS_SETREG_RGBAQ(r, g, b, pa, 0x00));
}

void gs_hw_draw_rect_outline(float x0, float y0, float x1, float y1, float thick,
                             uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const bool blend = (a < 255);
    gs_hw_draw_solid(x0, y0, x1, y0 + thick, r, g, b, a, blend);
    gs_hw_draw_solid(x0, y1 - thick, x1, y1, r, g, b, a, blend);
    gs_hw_draw_solid(x0, y0 + thick, x0 + thick, y1 - thick, r, g, b, a, blend);
    gs_hw_draw_solid(x1 - thick, y0 + thick, x1, y1 - thick, r, g, b, a, blend);
}

bool gs_hw_draw_t8_if_cached(uint32_t raw_addr, int w, int h, int pad_w, uint32_t tex_hash,
                             const uint32_t* clut_csm1_256, uint32_t clut_hash,
                             float dx0, float dy0, float dx1, float dy1,
                             float u0, float v0, float u1, float v1,
                             uint8_t mr, uint8_t mg, uint8_t mb, uint8_t ma,
                             bool filter, bool blend) {
    for (int i = 0; i < g_tex_cache_count; ++i) {
        auto& e = g_tex_cache[i];
        if (e.raw_addr == raw_addr && e.w == w && e.h == h && e.pad_w == pad_w && e.hash == tex_hash) {
            e.last_frame = g_hw_frame_id;
            ++g_tex_hits;
            const u32 tex_vram = e.vram_addr;
            const u32 clut_vram = get_or_upload_clut(clut_csm1_256, clut_hash);
            if (g_tex_cache_count == 0) return false;
            emit_t8_sprite(pad_w, h, tex_vram, clut_vram,
                           dx0, dy0, dx1, dy1, u0, v0, u1, v1,
                           mr, mg, mb, ma, filter, blend);
            return true;
        }
    }
    return false;
}

void gs_hw_draw_t8_scratch(uint32_t raw_addr, int w, int h, int pad_w, uint32_t tex_hash,
                           const uint32_t* clut_csm1_256, uint32_t clut_hash,
                           float dx0, float dy0, float dx1, float dy1,
                           float u0, float v0, float u1, float v1,
                           uint8_t mr, uint8_t mg, uint8_t mb, uint8_t ma,
                           bool filter, bool blend) {
    if (w <= 0 || h <= 0 || pad_w <= 0 || pad_w * h > HW_TEX_MAX_BYTES) return;
    ++g_tex_misses;

    u32 tex_vram = 0;
    int existing_slot = -1;
    if (raw_addr != 0) {
        for (int i = 0; i < g_tex_cache_count; ++i) {
            if (g_tex_cache[i].raw_addr == raw_addr &&
                g_tex_cache[i].pad_w == pad_w && g_tex_cache[i].h == h) {
                existing_slot = i;
                break;
            }
        }
    }

    if (existing_slot >= 0) {
        if (g_tex_cache[existing_slot].last_frame == g_hw_frame_id) {
            gsKit_queue_exec(g_gs);
        }
        tex_vram = g_tex_cache[existing_slot].vram_addr;
        g_tex_cache[existing_slot].w = w;
        g_tex_cache[existing_slot].hash = tex_hash;
        g_tex_cache[existing_slot].last_frame = g_hw_frame_id;
    } else {
        const u32 tex_bytes = gsKit_texture_size(pad_w, h, GS_PSM_T8);
        tex_vram = arena_alloc(tex_bytes);
        if (raw_addr != 0 && g_tex_cache_count < MAX_TEX_CACHE) {
            g_tex_cache[g_tex_cache_count++] = {raw_addr, w, h, pad_w, tex_hash, tex_vram, g_hw_frame_id};
        }
    }

    const u32 clut_vram = get_or_upload_clut(clut_csm1_256, clut_hash);
    if (g_tex_cache_count == 0 && raw_addr != 0) {
        const u32 tex_bytes = gsKit_texture_size(pad_w, h, GS_PSM_T8);
        tex_vram = arena_alloc(tex_bytes);
        g_tex_cache[g_tex_cache_count++] = {raw_addr, w, h, pad_w, tex_hash, tex_vram, g_hw_frame_id};
    }

    SyncDCache(g_tex_scratch, g_tex_scratch + pad_w * h);
    gsKit_texture_send(reinterpret_cast<u32*>(g_tex_scratch), pad_w, h,
                       tex_vram, GS_PSM_T8, static_cast<u32>(pad_w / 64), GS_CLUT_TEXTURE);

    emit_t8_sprite(pad_w, h, tex_vram, clut_vram,
                   dx0, dy0, dx1, dy1, u0, v0, u1, v1,
                   mr, mg, mb, ma, filter, blend);
}

void gs_hw_draw_ct16_scratch(int w, int h, int pad_w,
                             float dx0, float dy0, float dx1, float dy1,
                             float u0, float v0, float u1, float v1,
                             uint8_t mr, uint8_t mg, uint8_t mb, uint8_t ma,
                             bool filter, bool blend) {
    if (w <= 0 || h <= 0 || pad_w <= 0 || pad_w * h * 2 > HW_TEX_MAX_BYTES) return;
    ++g_tex_misses;

    const u32 tex_bytes = gsKit_texture_size(pad_w, h, GS_PSM_CT16);
    const u32 tex_vram = arena_alloc(tex_bytes);

    SyncDCache(g_tex_scratch, g_tex_scratch + pad_w * h * 2);
    gsKit_texture_send(reinterpret_cast<u32*>(g_tex_scratch), pad_w, h,
                       tex_vram, GS_PSM_CT16, static_cast<u32>(pad_w / 64), GS_CLUT_NONE);

    GSTEXTURE tex{};
    tex.Width = pad_w;
    tex.Height = h;
    tex.PSM = GS_PSM_CT16;
    tex.TBW = static_cast<u32>(pad_w / 64);
    tex.Mem = reinterpret_cast<u32*>(g_tex_scratch);
    tex.Vram = tex_vram;
    tex.Filter = filter ? GS_FILTER_LINEAR : GS_FILTER_NEAREST;
    tex.Delayed = 0;

    set_alpha_state(blend);
    ++g_frame_draws;
    gsKit_prim_sprite_texture(g_gs, &tex,
                              dx0, dy0, u0, v0,
                              dx1, dy1, u1, v1,
                              1, GS_SETREG_RGBAQ(mr, mg, mb, ma, 0x00));
}

void gs_hw_end_frame(uint32_t prep_us) {
    // Draw native PS2 hardware overlay (Options Menu, Perf OSD, DualShock 2 Prompts, 10s Confirm)
    menu_render_gs_overlay(g_gs->Width, g_gs->Height);
    g_last_frame_draws = g_frame_draws;

#ifdef SC64_PROFILE
    const uint64_t t0 = prof::now_us();
#endif
    gsKit_queue_exec(g_gs);
#ifdef SC64_PROFILE
    const uint64_t t1 = prof::now_us();
#endif
    if (g_vsync_sema >= 0 && g_vsync_cb_id >= 0) {
        WaitSema(g_vsync_sema);
#ifdef SC64_PROFILE
        const uint64_t t2 = prof::now_us();
#endif
        gsKit_display_buffer(g_gs);
        gsKit_switch_context(g_gs);
#ifdef SC64_PROFILE
        const uint64_t t3 = prof::now_us();
        prof::add_present_metrics(prep_us,
                                  static_cast<uint32_t>(t1 - t0),
                                  static_cast<uint32_t>(t2 - t1),
                                  static_cast<uint32_t>(t3 - t2));
#endif
    } else {
        gsKit_sync_flip(g_gs);
    }
    (void)prep_us;
    g_gs_mutex.unlock();
}

} // namespace sc64::ps2
