// Pure PS2 gsKit hardware backend (isolated from N64 ultra64.h to avoid u32 typedef conflict).
#include "ps2_gs_backend.hpp"
#include "ps2_menu.hpp"
#include "ps2_prof.hpp"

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
constexpr int HW_TEX_MAX_BYTES = 640 * 512 * 2; // 640 KiB (covers 640x480 PSMT8 or 640x480 CT16)

GSGLOBAL* g_gs = nullptr;
GSTEXTURE g_fb_tex{};
uint32_t* g_fb_rgba = nullptr;
uint8_t*  g_tex_scratch = nullptr;
uint32_t* g_clut_scratch = nullptr;
uint32_t* g_i8_clut = nullptr;
u32 g_arena_base = 0;
u32 g_arena_cur  = 0;
u32 g_arena_end  = 0x3F8000u; // Leave 32 KiB safety margin below 4 MiB GS VRAM top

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

u32 arena_alloc(u32 bytes) {
    bytes = align256(bytes);
    if (g_arena_cur + bytes > g_arena_end) {
        // Flush queued GS draws so previous VRAM textures are consumed before reusing VRAM
        gsKit_queue_exec(g_gs);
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
            return g_clut_cache[i].vram_addr;
        }
    }
    const u32 clut_bytes = gsKit_texture_size(16, 16, GS_PSM_CT32);
    u32 clut_vram = 0;
    if (g_clut_cache_count < MAX_CLUT_CACHE) {
        clut_vram = arena_alloc(clut_bytes);
        if (g_clut_cache_count < MAX_CLUT_CACHE) {
            g_clut_cache[g_clut_cache_count++] = {clut_hash, clut_vram, g_hw_frame_id};
        }
    } else {
        // Evict oldest unused slot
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

    if (blend) {
        g_gs->PrimAlphaEnable = GS_SETTING_ON;
        gsKit_set_primalpha(g_gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    } else {
        g_gs->PrimAlphaEnable = GS_SETTING_OFF;
    }

    gsKit_prim_sprite_texture(g_gs, &tex,
                              dx0, dy0, u0, v0,
                              dx1, dy1, u1, v1,
                              1, GS_SETREG_RGBAQ(mr, mg, mb, ma, 0x00));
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

    g_gs->PSM = GS_PSM_CT32;
    g_gs->PSMZ = GS_PSMZ_16S;
    g_gs->ZBuffering = GS_SETTING_OFF;
    g_gs->DoubleBuffering = GS_SETTING_ON;
    g_gs->PrimAlphaEnable = GS_SETTING_OFF;

    gsKit_init_screen(g_gs);
    gsKit_mode_switch(g_gs, GS_ONESHOT);

    g_fb_rgba = reinterpret_cast<uint32_t*>(memalign(64, size_t(TEX_W) * TEX_H * sizeof(uint32_t)));
    g_tex_scratch = reinterpret_cast<uint8_t*>(memalign(64, HW_TEX_MAX_BYTES));
    g_clut_scratch = reinterpret_cast<uint32_t*>(memalign(64, 256 * sizeof(uint32_t)));
    g_i8_clut = reinterpret_cast<uint32_t*>(memalign(64, 256 * sizeof(uint32_t)));
    if (!g_fb_rgba || !g_tex_scratch || !g_clut_scratch || !g_i8_clut) return false;
    std::memset(g_fb_rgba, 0, size_t(TEX_W) * TEX_H * sizeof(uint32_t));

    // Pre-build CSM1-swizzled I8 CLUT (white RGB, alpha = intensity * 128 / 255) for Fog of War
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t csm1 = (i & 0xE7u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
        const uint32_t a = (i * 128u + 127u) / 255u;
        g_i8_clut[csm1] = (a << 24) | 0x00FFFFFFu;
    }

    std::memset(&g_fb_tex, 0, sizeof(g_fb_tex));
    g_fb_tex.Width   = TEX_W;
    g_fb_tex.Height  = TEX_H;
    g_fb_tex.PSM     = GS_PSM_CT32;
    g_fb_tex.Mem     = reinterpret_cast<u32*>(g_fb_rgba);
    g_fb_tex.Filter  = GS_FILTER_LINEAR;
    g_fb_tex.TBW     = TEX_W / 64;
    g_fb_tex.Delayed = 0;
    g_arena_base = gsKit_vram_alloc(g_gs, gsKit_texture_size(TEX_W, TEX_H, GS_PSM_CT32), GSKIT_ALLOC_USERBUFFER);
    g_fb_tex.Vram = g_arena_base;
    g_arena_cur = g_arena_base;

    ee_sema_t sema{};
    sema.init_count = 0;
    sema.max_count = 1;
    sema.option = 0;
    g_vsync_sema = CreateSema(&sema);
    if (g_vsync_sema >= 0) {
        g_vsync_cb_id = gsKit_add_vsync_handler(vblank_sema_cb);
    }

    std::printf("[GFX] PS2 GS initialized (%dx%d, VRAM arena=0x%X..0x%X (%u KiB), vsync_irq=%d)\n",
                g_gs->Width, g_gs->Height, g_arena_base, g_arena_end,
                unsigned((g_arena_end - g_arena_base) / 1024u), g_vsync_cb_id);
    return true;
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
        if (!is_ct16) {
            menu_render_rgba32(g_fb_rgba, src_w, src_h);
        }

        g_gs->PrimAlphaEnable = GS_SETTING_OFF;
        g_fb_tex.Width  = src_w;
        g_fb_tex.Height = src_h;
        g_fb_tex.PSM    = is_ct16 ? GS_PSM_CT16 : GS_PSM_CT32;
        g_fb_tex.TBW    = src_w / 64;
        g_fb_tex.Vram   = g_arena_base;
        g_fb_tex.Filter = menu_bilinear_enabled() ? GS_FILTER_LINEAR : GS_FILTER_NEAREST;

#ifdef SC64_PROFILE
        const uint64_t t0 = prof::now_us();
#endif
        FlushCache(0);
        gsKit_texture_upload(g_gs, &g_fb_tex);
        gsKit_prim_sprite_texture(
            g_gs, &g_fb_tex,
            0.0f, 0.0f, 0.0f, 0.0f,
            static_cast<float>(g_gs->Width), static_cast<float>(g_gs->Height),
            static_cast<float>(src_w), static_cast<float>(src_h),
            1, GS_SETREG_RGBAQ(0x80, 0x80, 0x80, 0x80, 0x00));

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

const uint32_t* gs_hw_i8_clut() { return g_i8_clut; }
uint8_t* gs_hw_get_tex_scratch() { return g_tex_scratch; }

bool gs_hw_begin_frame(int& out_gs_w, int& out_gs_h) {
    g_gs_mutex.lock();
    if (!g_gs || !g_tex_scratch) {
        g_gs_mutex.unlock();
        return false;
    }
    ++g_hw_frame_id;
    out_gs_w = g_gs->Width;
    out_gs_h = g_gs->Height;
    g_gs->PrimAlphaEnable = GS_SETTING_OFF;
    gsKit_set_clamp(g_gs, GS_CMODE_CLAMP);
    gsKit_clear(g_gs, GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x00, 0x00));
    return true;
}

void gs_hw_draw_solid(float x0, float y0, float x1, float y1,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool blend) {
    if (blend) {
        g_gs->PrimAlphaEnable = GS_SETTING_ON;
        gsKit_set_primalpha(g_gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    } else {
        g_gs->PrimAlphaEnable = GS_SETTING_OFF;
    }
    const uint32_t pa = (uint32_t(a) * 128u + 127u) / 255u;
    gsKit_prim_sprite(g_gs, x0, y0, x1, y1, 1, GS_SETREG_RGBAQ(r, g, b, pa, 0x00));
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
            const u32 tex_vram = e.vram_addr;
            const u32 clut_vram = get_or_upload_clut(clut_csm1_256, clut_hash);
            // If get_or_upload_clut overflowed the arena and cleared cache, miss cleanly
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
        // Arena wrapped during CLUT alloc; re-allocate texture slot cleanly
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

    if (blend) {
        g_gs->PrimAlphaEnable = GS_SETTING_ON;
        gsKit_set_primalpha(g_gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    } else {
        g_gs->PrimAlphaEnable = GS_SETTING_OFF;
    }

    gsKit_prim_sprite_texture(g_gs, &tex,
                              dx0, dy0, u0, v0,
                              dx1, dy1, u1, v1,
                              1, GS_SETREG_RGBAQ(mr, mg, mb, ma, 0x00));
}

void gs_hw_end_frame(uint32_t prep_us) {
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
