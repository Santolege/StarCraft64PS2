#pragma once
#include "ps2_config.hpp"
#include <cstdint>

namespace sc64::ps2 {

struct GsVramStats {
    int width;
    int height;
    VideoModeId mode;
    uint32_t fb_front_kb;
    uint32_t fb_back_kb;
    uint32_t zbuf_kb;
    uint32_t arena_base_addr;
    uint32_t arena_total_kb;
    uint32_t arena_used_kb;
    uint32_t tex_cache_slots;
    uint32_t clut_cache_slots;
    uint64_t tex_hits;
    uint64_t tex_misses;
    uint64_t clut_hits;
    uint64_t clut_misses;
    uint64_t arena_wraps;
    uint64_t state_changes_saved;
    uint32_t last_frame_draws;
};

bool gs_backend_init();
void gs_backend_shutdown();
bool gs_backend_valid();

// Dynamic PS2 Video Mode switching (480i, 480p, PAL 576i, 512x448 Perf) + screen offset
bool gs_backend_apply_video_mode(VideoModeId mode, int8_t offset_x, int8_t offset_y);
GsVramStats gs_backend_get_vram_stats();

// Software-framebuffer fallback path (CPU-drawn splash screens / unsupported DLs)
uint32_t* gs_backend_lock_fb(int& out_w, int& out_h);
void gs_backend_unlock_only();
void gs_backend_present_and_unlock(int src_w, int src_h, uint32_t conv_us = 0, bool is_ct16 = false);

// Native PS2 Hardware GS Renderer API (direct-to-GS hardware rendering)
bool gs_hw_begin_frame(int& out_gs_w, int& out_gs_h);
void gs_hw_draw_solid(float x0, float y0, float x1, float y1,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool blend);
void gs_hw_draw_rect_outline(float x0, float y0, float x1, float y1, float thick,
                             uint8_t r, uint8_t g, uint8_t b, uint8_t a);
uint8_t* gs_hw_get_tex_scratch();
bool gs_hw_draw_t8_if_cached(uint32_t raw_addr, int w, int h, int pad_w, uint32_t tex_hash,
                             const uint32_t* clut_csm1_256, uint32_t clut_hash,
                             float dx0, float dy0, float dx1, float dy1,
                             float u0, float v0, float u1, float v1,
                             uint8_t mr, uint8_t mg, uint8_t mb, uint8_t ma,
                             bool filter, bool blend);
void gs_hw_draw_t8_scratch(uint32_t raw_addr, int w, int h, int pad_w, uint32_t tex_hash,
                           const uint32_t* clut_csm1_256, uint32_t clut_hash,
                           float dx0, float dy0, float dx1, float dy1,
                           float u0, float v0, float u1, float v1,
                           uint8_t mr, uint8_t mg, uint8_t mb, uint8_t ma,
                           bool filter, bool blend);
void gs_hw_draw_ct16_scratch(int w, int h, int pad_w,
                             float dx0, float dy0, float dx1, float dy1,
                             float u0, float v0, float u1, float v1,
                             uint8_t mr, uint8_t mg, uint8_t mb, uint8_t ma,
                             bool filter, bool blend);
const uint32_t* gs_hw_i8_clut(bool soft_smooth = false);
void gs_hw_end_frame(uint32_t prep_us);

} // namespace sc64::ps2
