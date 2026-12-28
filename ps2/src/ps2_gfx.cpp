#include "ps2_gfx.hpp"
#include "ps2_config.hpp"
#include "ps2_gs_backend.hpp"
#include "ps2_menu.hpp"
#include "ps2_audio.hpp"
#include "ps2_prof.hpp"
#include "gfx_core_ps2/gfx.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <malloc.h>

static uint32_t g_rgb5551_to_rgba32[65536];
static uint32_t g_rgb5551_to_clut32[65536];
static uint16_t g_rgb5551_to_abgr1555[65536];
static bool g_lut_ready = false;
static std::atomic<bool> g_last_dl_used_hw_gs{false};

extern "C" bool ps2_hw_gs_did_present(void) {
    return g_last_dl_used_hw_gs.exchange(false, std::memory_order_relaxed);
}

static void init_rgb5551_lut() {
    if (g_lut_ready) return;
    for (uint32_t p = 0; p < 65536u; ++p) {
        const uint32_t r5 = (p >> 11) & 31u;
        const uint32_t g5 = (p >> 6)  & 31u;
        const uint32_t b5 = (p >> 1)  & 31u;
        const uint32_t r8 = (r5 << 3) | (r5 >> 2);
        const uint32_t g8 = (g5 << 3) | (g5 >> 2);
        const uint32_t b8 = (b5 << 3) | (b5 >> 2);
        const uint32_t a8 = (p & 1u) ? 0x80u : 0x00u;
        g_rgb5551_to_rgba32[p] = 0x80000000u | (b5 << 19) | (g5 << 11) | (r5 << 3);
        g_rgb5551_to_clut32[p] = (a8 << 24) | (b8 << 16) | (g8 << 8) | r8;
        g_rgb5551_to_abgr1555[p] = static_cast<uint16_t>(((p & 1u) ? 0x8000u : 0x0000u) | (b5 << 10) | (g5 << 5) | r5);
    }
    g_lut_ready = true;
}

namespace sc64::ps2 {

namespace {

inline bool hw_combine_uses_tex(uint64_t combine) {
    const unsigned hi = unsigned(combine >> 32), lo = unsigned(combine);
    const unsigned a = (hi >> 5) & 15, b = (lo >> 24) & 15, c = hi & 31, d = (lo >> 6) & 7;
    const unsigned aa = (lo >> 21) & 7, ab = (lo >> 3) & 7, ac = (lo >> 18) & 7, ad = lo & 7;
    auto rt = [](unsigned x) { return x == 1 || x == 2; };
    auto rct = [](unsigned x) { return x == 1 || x == 2 || x == 8 || x == 9; };
    return rt(a) || rt(b) || rct(c) || rt(d) || rt(aa) || rt(ab) || rt(ac) || rt(ad);
}

bool can_render_hw_gs(const sc64::gfx::DrawList& list) {
    if (list.rectangles.empty() || !config_get().hw_renderer || !gs_hw_get_tex_scratch()) return false;
    for (const auto& r : list.rectangles) {
        const unsigned cyc = (r.state.other_hi >> 20) & 3;
        if (cyc == 1) return false;
        if (cyc == 3) continue; // FILL
        if (cyc == 0 && !hw_combine_uses_tex(r.state.combine)) continue; // Untextured solid/fade
        if (r.flip || r.texture >= list.textures.size()) return false;
        const auto& tx = list.textures[r.texture];
        if (tx.raw_only && tx.tile.format == 2 && tx.tile.size == 1 && tx.tlut_mode == 2 &&
            tx.width <= 640 && tx.height <= 512) {
            continue; // CI8 + RGBA16 TLUT background (FMV, Menus, Map, HUD!)
        }
        if (tx.raw_only && tx.tile.format == 0 && tx.tile.size == 2 &&
            tx.width <= 640 && tx.height <= 512) {
            continue; // RGBA16 background
        }
        if (!tx.background && tx.tile.format == 4 && tx.tile.size == 1) {
            continue; // I8 TMEM (Fog of War!)
        }
        return false;
    }
    return true;
}

void render_hw_gs(const sc64::gfx::DrawList& list, const uint8_t* rdram) {
    int gs_w = 640, gs_h = 448;
    if (!gs_hw_begin_frame(gs_w, gs_h)) return;
#ifdef SC64_PROFILE
    const uint64_t tp0 = prof::now_us();
#endif

    // Determine N64 logical framebuffer dimensions from first rectangle's target
    const auto& cfg = config_get();
    const int n64_w = int(list.rectangles[0].target.width);
    const int n64_h = (n64_w >= 480) ? 480 : 240;

    // Viewport transform honoring Aspect Ratio (4:3 vs 16:9 Safe Aspect-Preserved) & Overscan
    const float ov = static_cast<float>(cfg.overscan_pct) / 100.0f;
    float vw = static_cast<float>(gs_w) * ov;
    float vh = static_cast<float>(gs_h) * ov;
    if (cfg.aspect_mode == AspectMode::Widescreen16x9Safe) {
        // Exact 4:3 active area inside 16:9 frame (no stretching of units or fonts!)
        vw *= 0.75f;
    }
    const float vx0 = (static_cast<float>(gs_w) - vw) * 0.5f;
    const float vy0 = (static_cast<float>(gs_h) - vh) * 0.5f;
    const float sx = vw / static_cast<float>(n64_w);
    const float sy = vh / static_cast<float>(n64_h);
    const uint32_t br_scale = static_cast<uint32_t>(cfg.brightness_pct); // 80..120%
    auto apply_br = [br_scale](uint8_t c) -> uint8_t {
        const uint32_t v = (uint32_t(c) * br_scale + 50u) / 100u;
        return static_cast<uint8_t>(v > 0xFFu ? 0xFFu : v);
    };

    uint32_t clut_csm1[256];

    for (const auto& r : list.rectangles) {
        const auto b = sc64::gfx::raster_bounds(r);
        if (b.empty()) continue;
        const float dx0 = vx0 + static_cast<float>(b.x0) * sx;
        const float dy0 = vy0 + static_cast<float>(b.y0) * sy;
        const float dx1 = vx0 + static_cast<float>(b.x1) * sx;
        const float dy1 = vy0 + static_cast<float>(b.y1) * sy;

        const unsigned cyc = (r.state.other_hi >> 20) & 3;
        if (cyc == 3) {
            const uint16_t raw = static_cast<uint16_t>(r.state.fill >> 16);
            const uint8_t cr = static_cast<uint8_t>(((raw >> 11) & 31u) << 3);
            const uint8_t cg = static_cast<uint8_t>(((raw >> 6)  & 31u) << 3);
            const uint8_t cb = static_cast<uint8_t>(((raw >> 1)  & 31u) << 3);
            gs_hw_draw_solid(dx0, dy0, dx1, dy1, cr, cg, cb, 255, false);
            continue;
        }

        const bool do_blend = (cyc == 0) && ((r.state.other_lo & (1u << 14)) != 0);
        if (cyc == 0 && !hw_combine_uses_tex(r.state.combine)) {
            const auto& p = r.state.primitive;
            if (do_blend && p.a == 0) continue;
            gs_hw_draw_solid(dx0, dy0, dx1, dy1,
                             uint8_t(p.r), uint8_t(p.g), uint8_t(p.b),
                             do_blend ? uint8_t(p.a) : uint8_t(255), do_blend);
            continue;
        }

        const auto& tx = list.textures[r.texture];
        const bool is_fog = (!tx.background && tx.tile.format == 4 && tx.tile.size == 1);
        const bool n64_wants_filter = (cyc == 0) && ((r.state.other_hi & (1u << 13)) != 0) &&
                                      (r.dsdx != 1024 || r.dtdy != 1024 || (r.s & 31) != 0 || (r.t & 31) != 0);
        bool filter = n64_wants_filter;
        if (is_fog) {
            filter = (cfg.fog_filter != FogFilterMode::Nearest);
        } else {
            switch (cfg.filter_mode) {
                case FilterMode::Nearest:          filter = false; break;
                case FilterMode::Bilinear:         filter = true; break;
                case FilterMode::Adaptive:         filter = n64_wants_filter || (b.x1 - b.x0 >= 280); break;
                case FilterMode::EnhancedPixelArt: filter = false; break;
            }
        }
        const bool mod_prim = (cyc == 0) && (r.state.combine == 0xFC119623FF2FFFFFULL);
        const bool i8_prim  = (cyc == 0) && (r.state.combine == 0xFCFFFFFFFFFDF2F9ULL);

        uint8_t mr = apply_br(0x80), mg = apply_br(0x80), mb = apply_br(0x80), ma = 0x80;
        if (mod_prim) {
            if (r.state.primitive.a == 0) continue; // Invisible layer (e.g. menu hidden buttons)
            mr = apply_br(static_cast<uint8_t>((r.state.primitive.r * 128 + 127) / 255));
            mg = apply_br(static_cast<uint8_t>((r.state.primitive.g * 128 + 127) / 255));
            mb = apply_br(static_cast<uint8_t>((r.state.primitive.b * 128 + 127) / 255));
            ma = static_cast<uint8_t>((r.state.primitive.a * 128 + 127) / 255);
        } else if (i8_prim) {
            mr = static_cast<uint8_t>((r.state.primitive.r * 128 + 127) / 255);
            mg = static_cast<uint8_t>((r.state.primitive.g * 128 + 127) / 255);
            mb = static_cast<uint8_t>((r.state.primitive.b * 128 + 127) / 255);
            ma = 0x80;
        }

        const float u0 = (static_cast<float>(r.s) + static_cast<float>(b.x0 - r.x0 / 4) * (static_cast<float>(r.dsdx) / 32.0f)) / 32.0f;
        const float v0 = (static_cast<float>(r.t) + static_cast<float>(b.y0 - r.y0 / 4) * (static_cast<float>(r.dtdy) / 32.0f)) / 32.0f;
        const float u1 = u0 + static_cast<float>(b.x1 - b.x0) * (static_cast<float>(r.dsdx) / 1024.0f);
        const float v1 = v0 + static_cast<float>(b.y1 - b.y0) * (static_cast<float>(r.dtdy) / 1024.0f);

        if (tx.raw_only && tx.tile.format == 2 && tx.tile.size == 1) {
            // CI8 + RGBA16 TLUT: build CSM1-swizzled 256-entry CLUT + fast CLUT hash
            const bool opaque_copy = (cyc == 2) && !(r.state.other_lo & 1u);
            uint32_t clut_h = 2166136261u ^ (opaque_copy ? 1u : 0u);
            for (uint32_t i = 0; i < 256u; ++i) {
                const uint32_t csm1 = (i & 0xE7u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
                const uint16_t raw = tx.get_palette(i);
                const uint32_t c32 = opaque_copy ? (g_rgb5551_to_clut32[raw] | 0x80000000u) : g_rgb5551_to_clut32[raw];
                clut_csm1[csm1] = c32;
                clut_h ^= c32;
                clut_h *= 16777619u;
            }
            const int w = int(tx.width);
            const int h = int(tx.height);
            const int pad_w = (w + 127) & ~127;
            const uint32_t base = tx.raw_addr;
            const uint32_t total_bytes = uint32_t(w) * uint32_t(h);
            const bool use_blend = (cyc == 0) && (do_blend || ((r.state.other_lo & (1u << 12)) != 0) || ((r.state.other_lo & 1u) != 0));
            if (base + total_bytes <= 0x800000u) {
                // Fast 32-sample content hash across texture bytes (detects dynamic updates in <0.5 us!)
                uint32_t tex_h = 2166136261u ^ total_bytes;
                const uint32_t words_tot = total_bytes >> 2;
                if (words_tot >= 32u && ((base & 3u) == 0)) {
                    const uint32_t* s32 = reinterpret_cast<const uint32_t*>(rdram + base);
                    const uint32_t step = words_tot >> 5;
                    for (uint32_t k = 0; k < 32u; ++k) {
                        tex_h ^= s32[k * step];
                        tex_h *= 16777619u;
                    }
                    tex_h ^= s32[words_tot - 1];
                } else {
                    const uint32_t step = std::max<uint32_t>(1u, total_bytes >> 5);
                    for (uint32_t k = 0; k < total_bytes; k += step) {
                        tex_h ^= rdram[(base + k) ^ 3u];
                        tex_h *= 16777619u;
                    }
                }
                if (gs_hw_draw_t8_if_cached(base, w, h, pad_w, tex_h, clut_csm1, clut_h,
                                            dx0, dy0, dx1, dy1, u0, v0, u1, v1,
                                            mr, mg, mb, ma, filter, use_blend)) {
                    continue;
                }
                uint8_t* scratch = gs_hw_get_tex_scratch();
                if (scratch) {
                    if (pad_w == w && ((base & 3u) == 0) && ((w & 3) == 0)) {
                        const uint32_t* s32 = reinterpret_cast<const uint32_t*>(rdram + base);
                        uint32_t* d32 = reinterpret_cast<uint32_t*>(scratch);
                        const int words = (w * h) >> 2;
                        for (int i = 0; i < words; ++i) {
                            const uint32_t v = s32[i];
                            d32[i] = (v >> 24) | ((v >> 8) & 0x0000FF00u) | ((v << 8) & 0x00FF0000u) | (v << 24);
                        }
                    } else if (((base & 3u) == 0) && ((w & 3) == 0)) {
                        const int row_words = w >> 2;
                        for (int y = 0; y < h; ++y) {
                            const uint32_t* s32 = reinterpret_cast<const uint32_t*>(rdram + base + uint32_t(y) * uint32_t(w));
                            uint8_t* drow = scratch + y * pad_w;
                            uint32_t* d32 = reinterpret_cast<uint32_t*>(drow);
                            for (int x = 0; x < row_words; ++x) {
                                const uint32_t v = s32[x];
                                d32[x] = (v >> 24) | ((v >> 8) & 0x0000FF00u) | ((v << 8) & 0x00FF0000u) | (v << 24);
                            }
                            if (w < pad_w) drow[w] = drow[w - 1];
                        }
                    } else {
                        for (int y = 0; y < h; ++y) {
                            uint8_t* drow = scratch + y * pad_w;
                            const uint32_t rbase = base + uint32_t(y) * uint32_t(w);
                            for (int x = 0; x < w; ++x) drow[x] = rdram[(rbase + uint32_t(x)) ^ 3u];
                            if (w < pad_w) drow[w] = drow[w - 1];
                        }
                    }
                    gs_hw_draw_t8_scratch(base, w, h, pad_w, tex_h, clut_csm1, clut_h,
                                          dx0, dy0, dx1, dy1, u0, v0, u1, v1,
                                          mr, mg, mb, ma, filter, use_blend);
                }
            }
        } else if (tx.raw_only && tx.tile.format == 0 && tx.tile.size == 2) {
            // RGBA16 background -> ABGR1555 CT16 directly into GS DMA scratch buffer
            const int w = int(tx.width);
            const int h = int(tx.height);
            const int pad_w = (w + 63) & ~63;
            const uint32_t base = tx.raw_addr;
            uint8_t* scratch = gs_hw_get_tex_scratch();
            if (scratch && base + uint32_t(w) * uint32_t(h) * 2u <= 0x800000u) {
                auto* dst16 = reinterpret_cast<uint16_t*>(scratch);
                for (int y = 0; y < h; ++y) {
                    uint16_t* drow = dst16 + y * pad_w;
                    const uint32_t rbase = base + uint32_t(y) * uint32_t(w) * 2u;
                    if (((rbase & 3u) == 0) && ((w & 1) == 0)) {
                        const auto* s32 = reinterpret_cast<const uint32_t*>(rdram + rbase);
                        auto* d32 = reinterpret_cast<uint32_t*>(drow);
                        const int words = w >> 1;
                        for (int x = 0; x < words; ++x) {
                            const uint32_t v = s32[x];
                            d32[x] = uint32_t(g_rgb5551_to_abgr1555[v >> 16]) |
                                     (uint32_t(g_rgb5551_to_abgr1555[v & 0xFFFFu]) << 16);
                        }
                    } else {
                        for (int x = 0; x < w; ++x) {
                            const uint32_t a = rbase + uint32_t(x) * 2u;
                            const uint16_t p = (uint16_t(rdram[a ^ 3u]) << 8) | rdram[(a + 1u) ^ 3u];
                            drow[x] = g_rgb5551_to_abgr1555[p];
                        }
                    }
                    if (w < pad_w) drow[w] = drow[w - 1];
                }
                const bool use_blend = (cyc == 0) && do_blend;
                gs_hw_draw_ct16_scratch(w, h, pad_w, dx0, dy0, dx1, dy1, u0, v0, u1, v1,
                                        mr, mg, mb, ma, filter, use_blend);
            }
        } else if (!tx.background && tx.memory && tx.tile.format == 4 && tx.tile.size == 1) {
            // I8 TMEM tile (Fog of War!) -> extract directly into GS DMA scratch buffer
            const int tw = std::max(1, ((tx.tile.sh - tx.tile.sl) >> 2) + 1);
            const int th = std::max(1, ((tx.tile.th - tx.tile.tl) >> 2) + 1);
            const int pad_w = (tw + 127) & ~127;
            uint8_t* scratch = gs_hw_get_tex_scratch();
            if (scratch && tw <= 640 && th <= 512) {
                for (int y = 0; y < th; ++y) {
                    const unsigned row_base = (tx.tile.tmem + tx.tile.line * (unsigned(y) & 255u)) * 8u;
                    const unsigned swap = (y & 1) ? 4u : 0u;
                    uint8_t* dst_row = scratch + y * pad_w;
                    for (int x = 0; x < tw; ++x) {
                        dst_row[x] = tx.memory->bytes[((row_base + unsigned(x)) ^ swap) & 4095u];
                    }
                    if (tw < pad_w) dst_row[tw] = dst_row[tw - 1];
                }
                const float tu0 = u0 - static_cast<float>(tx.tile.sl) / 4.0f;
                const float tv0 = v0 - static_cast<float>(tx.tile.tl) / 4.0f;
                const float tu1 = u1 - static_cast<float>(tx.tile.sl) / 4.0f;
                const float tv1 = v1 - static_cast<float>(tx.tile.tl) / 4.0f;
                const bool soft_fog = (cfg.fog_filter == FogFilterMode::SoftSmooth);
                gs_hw_draw_t8_scratch(0xFFFFFFFFu, tw, th, pad_w, 0u,
                                      gs_hw_i8_clut(soft_fog), soft_fog ? 0x4938534Du : 0x4938434Cu,
                                      dx0, dy0, dx1, dy1, tu0, tv0, tu1, tv1,
                                      mr, mg, mb, ma, filter, true);
            }
        }
    }

#ifdef SC64_PROFILE
    const uint32_t prep_us = static_cast<uint32_t>(prof::now_us() - tp0);
#else
    const uint32_t prep_us = 0;
#endif
    gs_hw_end_frame(prep_us);
}

class Ps2RendererContext final : public ultramodern::renderer::RendererContext {
public:
    explicit Ps2RendererContext(uint8_t* rdram) : rdram_(rdram) {
        setup_result = ultramodern::renderer::SetupResult::Success;
        chosen_api = ultramodern::renderer::GraphicsApi::Auto;
    }

    bool valid() override { return gs_backend_valid(); }
    bool update_config(const ultramodern::renderer::GraphicsConfig&,
                       const ultramodern::renderer::GraphicsConfig&) override { return true; }
    void enable_instant_present() override {}
    void send_dummy_workload(uint32_t) override {}
    void shutdown() override {}
    uint32_t get_display_framerate() const override { return 60; }
    float get_resolution_scale() const override { return 1.0f; }

    void send_dl(const OSTask* task) override {
        if (!task || task->t.type != M_GFXTASK || !rdram_) return;
        const uint32_t dl_addr = static_cast<uint32_t>(task->t.data_ptr) & 0x007FFFFFu;
#ifdef SC64_PROFILE
        const uint64_t t0 = prof::now_us();
        uint64_t t1 = t0, t2 = t0;
        uint32_t rw = 0, rh = 0, img_hash = 0;
        sc64::gfx::reset_gfx_stats();
#endif
        try {
            const std::span<uint8_t> ram_span(rdram_, 0x800000);
            auto list = sc64::gfx::interpret_gbi(ram_span, dl_addr);
#ifdef SC64_PROFILE
            t1 = prof::now_us();
            if (!list.rectangles.empty()) {
                const auto& r = list.rectangles[0];
                rw = static_cast<uint32_t>((r.x1 - r.x0) / 4);
                rh = static_cast<uint32_t>((r.y1 - r.y0) / 4);
            }
#ifdef SC64_BENCH_GAMEPLAY
            {
                const uint32_t fe_s = *reinterpret_cast<const uint32_t*>(rdram_ + 0x000D1170u);
                const uint16_t gm_s = *reinterpret_cast<const uint16_t*>(rdram_ + 0x000A5AB6u);
                static bool dumped_menu = false, dumped_game = false;
                bool do_dump = false;
                const char* tag = nullptr;
                if (!dumped_menu && gm_s == 4 && fe_s == 0 && list.rectangles.size() >= 5) {
                    dumped_menu = true; do_dump = true; tag = "MENU";
                } else if (!dumped_game && gm_s == 3 && list.rectangles.size() >= 5) {
                    dumped_game = true; do_dump = true; tag = "WASTELAND";
                }
                if (do_dump) {
                    std::printf("[RECTDUMP:%s] rects=%u tex=%u\n", tag,
                                unsigned(list.rectangles.size()), unsigned(list.textures.size()));
                    for (size_t i = 0; i < list.rectangles.size() && i < 32; ++i) {
                        const auto& r = list.rectangles[i];
                        const auto b = sc64::gfx::raster_bounds(r);
                        const unsigned cyc = (r.state.other_hi >> 20) & 3;
                        const unsigned filt = (r.state.other_hi >> 13) & 1;
                        const unsigned bld = (r.state.other_lo >> 14) & 1;
                        const unsigned acvg = (r.state.other_lo >> 12) & 1;
                        const unsigned acmp = r.state.other_lo & 1;
                        if (cyc != 3 && r.texture < list.textures.size()) {
                            const auto& tx = list.textures[r.texture];
                            std::printf("  #%u cyc=%u bg=%d raw=%d fmt=%u sz=%u tlut=%u %ux%u dst=%dx%d@(%d,%d) tw=%u s=%d t=%d ds=%d dt=%d fl=%d filt=%u bld=%u acvg=%u acmp=%u comb=%016llX olo=%08X prim=(%d,%d,%d,%d) env=(%d,%d,%d,%d)\n",
                                        unsigned(i), cyc, int(tx.background), int(tx.raw_only),
                                        tx.tile.format, tx.tile.size, tx.tlut_mode,
                                        tx.width, tx.height, b.x1 - b.x0, b.y1 - b.y0, b.x0, b.y0, r.target.width,
                                        r.s, r.t, r.dsdx, r.dtdy, int(r.flip), filt, bld, acvg, acmp,
                                        static_cast<unsigned long long>(r.state.combine), r.state.other_lo,
                                        r.state.primitive.r, r.state.primitive.g, r.state.primitive.b, r.state.primitive.a,
                                        r.state.environment.r, r.state.environment.g, r.state.environment.b, r.state.environment.a);
                        } else {
                            std::printf("  #%u cyc=%u FILL dst=%dx%d@(%d,%d) tw=%u fill=%08X\n",
                                        unsigned(i), cyc, b.x1 - b.x0, b.y1 - b.y0, b.x0, b.y0, r.target.width, r.state.fill);
                        }
                    }
                    std::fflush(stdout);
                }
            }
#endif
#endif
            if (can_render_hw_gs(list)) {
                render_hw_gs(list, rdram_);
                g_last_dl_used_hw_gs.store(true, std::memory_order_relaxed);
#ifdef SC64_PROFILE
                t2 = prof::now_us();
                {
                    // Full-scene strided hash across ALL visible layers (geometry, alpha, palette,
                    // full-height texture samples, and TMEM tiles) so animated UI/units/cursor/FMV
                    // are accurately detected as unique frames (<15 us, SC64_PROFILE only).
                    uint32_t h = 2166136261u ^ uint32_t(list.rectangles.size());
                    auto mix = [&](uint32_t v) { h ^= v; h *= 16777619u; };
                    for (const auto& r : list.rectangles) {
                        const auto b = sc64::gfx::raster_bounds(r);
                        if (b.empty()) continue;
                        mix(uint32_t((b.x0 << 16) ^ b.y0));
                        mix(uint32_t((b.x1 << 16) ^ b.y1));
                        mix(uint32_t((r.state.primitive.a << 24) ^ (r.s << 12) ^ r.t));
                        if (((r.state.other_hi >> 20) & 3u) != 3u && r.texture < list.textures.size()) {
                            const auto& tx = list.textures[r.texture];
                            if (tx.raw_only) {
                                const uint32_t bpp = (tx.tile.format == 0 && tx.tile.size == 2) ? 2u : 1u;
                                const uint32_t total = tx.width * tx.height * bpp;
                                const uint32_t src_addr = tx.raw_addr & 0x007FFFFFu;
                                if (total >= 64u && src_addr + total <= 0x800000u && ((src_addr & 3u) == 0)) {
                                    const auto* wptr = reinterpret_cast<const uint32_t*>(rdram_ + src_addr);
                                    const uint32_t words = total >> 2;
                                    const uint32_t step = (words > 64u) ? (words >> 6) : 1u;
                                    for (uint32_t i = 0; i < words; i += step) mix(wptr[i]);
                                }
                                if (tx.tile.format == 2) {
                                    for (uint32_t i = 0; i < 256u; i += 16u) mix(tx.get_palette(i));
                                }
                            } else if (!tx.background && tx.memory) {
                                for (uint32_t i = 0; i < 4096u; i += 128u) mix(tx.memory->bytes[i]);
                            }
                        }
                    }
                    img_hash = h;
                }
#endif
            } else {
                sc64::gfx::render_software_inplace(list, ram_span);
                g_last_dl_used_hw_gs.store(false, std::memory_order_relaxed);
#ifdef SC64_PROFILE
                t2 = prof::now_us();
                if (!list.rectangles.empty()) {
                    const uint32_t tgt = list.rectangles[0].target.address & 0x007FFFFFu;
                    if (tgt + 120000u <= 0x800000u) {
                        const auto* wptr = reinterpret_cast<const uint32_t*>(rdram_ + tgt + 44800u);
                        uint32_t h = 2166136261u;
                        for (uint32_t i = 0; i < 4096u; i += 17u) {
                            h ^= wptr[i];
                            h *= 16777619u;
                        }
                        img_hash = h;
                    }
                }
#endif
            }
        } catch (const std::exception& e) {
            static int err_count = 0;
            if (err_count++ < 8) {
                std::printf("[GFX] S2DEX2 warning: %s\n", e.what());
            }
        } catch (...) {
            std::printf("[GFX] S2DEX2 unknown exception!\n");
        }
#ifdef SC64_PROFILE
        const uint32_t fe_state = *reinterpret_cast<const uint32_t*>(rdram_ + 0x000D1170u);
        const uint16_t g_mode = *reinterpret_cast<const uint16_t*>(rdram_ + 0x000A5AB6u);
        prof::on_dl_complete(static_cast<uint32_t>(t1 - t0),
                             static_cast<uint32_t>(t2 - t1),
                             rw, rh, img_hash, fe_state, audio_prof_snap(),
                             g_mode, &sc64::gfx::last_gfx_stats());
#endif
    }

    void update_screen() override {
        if (!rdram_ || !gs_backend_valid()) return;
        const auto* vi = ultramodern::renderer::get_vi_regs();
        if (!vi) return;

        int tex_w = 0, tex_h = 0;
        uint32_t* fb = gs_backend_lock_fb(tex_w, tex_h);
        if (!fb) {
            gs_backend_present_and_unlock(tex_w, tex_h);
            return;
        }

        const uint32_t status = vi->VI_STATUS_REG;
        const uint32_t origin = vi->VI_ORIGIN_REG & 0x007FFFFFu;
        const uint32_t width  = vi->VI_WIDTH_REG;
        const uint32_t hstart = vi->VI_H_START_REG;
        const uint32_t vstart = vi->VI_V_START_REG;
        const uint32_t bpp_mode = status & 3u;

        static uint32_t upd_count = 0;
        ++upd_count;

        const bool blank = (bpp_mode < 2u) || (width == 0) || (width > 640) ||
                           (origin == 0) || ((hstart >> 16) >= (hstart & 0xFFFFu)) ||
                           ((vstart >> 16) >= (vstart & 0xFFFFu));
        if (blank) {
            // Avoid hogging the single-core EE CPU with 60 Hz GS VSync waits during boot decompression!
            if ((upd_count % 15u) != 1u && !menu_is_open()) {
                gs_backend_unlock_only();
                return;
            }
            std::memset(fb, 0, size_t(tex_w) * tex_h * sizeof(uint32_t));
            char msg[64];
            std::snprintf(msg, sizeof(msg), "STARCRAFT 64 PS2 - LOADING (%u)", upd_count);
            menu_draw_text(fb, tex_w, tex_h, 24, 112, msg, 0x8000E0FFu);
            gs_backend_present_and_unlock(tex_w, tex_h);
            return;
        }

        // Present live frames promptly (main thread sleeps 4ms between polls)
#ifdef SC64_PROFILE
        const uint64_t tc0 = prof::now_us();
#endif

        const int src_w = static_cast<int>(width);
        const int src_h = (src_w >= 480) ? 480 : 240;

        // De-jitter N64 interlaced 640x480 fields: odd field shifts VI_ORIGIN_REG by +1 row (src_w*2).
        uint32_t aligned_origin = origin;
        if (src_h == 480 && bpp_mode == 2u) {
            const uint32_t vstart_top = vstart >> 16;
            if (vstart_top > 0x23u && aligned_origin >= uint32_t(src_w) * 2u) {
                aligned_origin -= uint32_t(src_w) * 2u;
            }
        }

        // Fast fixed-point step (avoids 37-cycle R5900 integer division inside 76,800-pixel inner loop!)
        const uint32_t x_step_fp = (uint32_t(src_w) << 16) / uint32_t(tex_w);
        const uint32_t y_step_fp = (uint32_t(src_h) << 16) / uint32_t(tex_h);
        const bool use_ct16 = (bpp_mode == 2u) && !menu_is_open();

        if (use_ct16 && src_w == 320 && tex_w == 320 && src_h == 240 && tex_h == 240 && ((aligned_origin & 3u) == 0)) {
            // Ultra-fast lossless 16-bit CT16 path (153 KiB total, 2 pixels per 32-bit load + 32-bit store!)
            const auto* src32 = reinterpret_cast<const uint32_t*>(rdram_ + aligned_origin);
            auto* dst32 = fb; // 320*240*2 bytes = 38,400 uint32_t words
            if (aligned_origin + 320u * 240u * 2u <= 0x800000u) {
                for (uint32_t i = 0; i < 38400u; i += 4u) {
                    const uint32_t w0 = src32[i + 0];
                    const uint32_t w1 = src32[i + 1];
                    const uint32_t w2 = src32[i + 2];
                    const uint32_t w3 = src32[i + 3];
                    if (((w0 | w1 | w2 | w3) & 0xFFFEFFFEu) == 0u) {
                        dst32[i + 0] = 0x80008000u;
                        dst32[i + 1] = 0x80008000u;
                        dst32[i + 2] = 0x80008000u;
                        dst32[i + 3] = 0x80008000u;
                    } else {
                        dst32[i + 0] = uint32_t(g_rgb5551_to_abgr1555[w0 >> 16]) | (uint32_t(g_rgb5551_to_abgr1555[w0 & 0xFFFFu]) << 16);
                        dst32[i + 1] = uint32_t(g_rgb5551_to_abgr1555[w1 >> 16]) | (uint32_t(g_rgb5551_to_abgr1555[w1 & 0xFFFFu]) << 16);
                        dst32[i + 2] = uint32_t(g_rgb5551_to_abgr1555[w2 >> 16]) | (uint32_t(g_rgb5551_to_abgr1555[w2 & 0xFFFFu]) << 16);
                        dst32[i + 3] = uint32_t(g_rgb5551_to_abgr1555[w3 >> 16]) | (uint32_t(g_rgb5551_to_abgr1555[w3 & 0xFFFFu]) << 16);
                    }
                }
            } else {
                std::memset(dst32, 0, 38400u * sizeof(uint32_t));
            }
#ifdef SC64_PROFILE
            const uint32_t conv_us = static_cast<uint32_t>(prof::now_us() - tc0);
            gs_backend_present_and_unlock(tex_w, tex_h, conv_us, true);
#else
            gs_backend_present_and_unlock(tex_w, tex_h, 0, true);
#endif
            return;
        }

        for (int y = 0; y < tex_h; ++y) {
            const uint32_t sy = (uint32_t(y) * y_step_fp) >> 16;
            uint32_t* dst_row = fb + y * tex_w;

            if (bpp_mode == 2u) { // 16-bit RGBA5551
                const uint32_t row_base = aligned_origin + sy * uint32_t(src_w) * 2u;
                if (row_base + uint32_t(src_w) * 2u <= 0x800000u) {
                    if (src_w == 640 && tex_w == 320 && ((row_base & 3u) == 0)) {
                        const auto* row16 = reinterpret_cast<const uint16_t*>(rdram_ + row_base);
                        for (int x = 0; x < 320; ++x) {
                            dst_row[x] = g_rgb5551_to_rgba32[row16[(x << 1) | 1]];
                        }
                    } else if (src_w == 320 && tex_w == 320 && ((row_base & 3u) == 0)) {
                        // Fast LUT 320px path: 2 pixels per 32-bit word, zero shift/mask math!
                        const auto* row32 = reinterpret_cast<const uint32_t*>(rdram_ + row_base);
                        for (int x = 0; x < 320; x += 2) {
                            const uint32_t w = row32[x >> 1];
                            dst_row[x]     = g_rgb5551_to_rgba32[w >> 16];
                            dst_row[x + 1] = g_rgb5551_to_rgba32[w & 0xFFFFu];
                        }
                    } else {
                        uint32_t sx_fp = 0;
                        for (int x = 0; x < tex_w; ++x, sx_fp += x_step_fp) {
                            const uint32_t a = row_base + ((sx_fp >> 16) << 1);
                            const uint16_t p = (uint16_t(rdram_[a ^ 3u]) << 8) | rdram_[(a + 1u) ^ 3u];
                            dst_row[x] = g_rgb5551_to_rgba32[p];
                        }
                    }
                } else {
                    std::memset(dst_row, 0, size_t(tex_w) * sizeof(uint32_t));
                }
            } else { // 32-bit RGBA8888
                const uint32_t row_base = aligned_origin + sy * uint32_t(src_w) * 4u;
                uint32_t sx_fp = 0;
                for (int x = 0; x < tex_w; ++x, sx_fp += x_step_fp) {
                    const uint32_t a = row_base + ((sx_fp >> 16) << 2);
                    if (a + 4u <= 0x800000u) {
                        const uint32_t r = rdram_[a ^ 3u];
                        const uint32_t g = rdram_[(a + 1u) ^ 3u];
                        const uint32_t b = rdram_[(a + 2u) ^ 3u];
                        dst_row[x] = 0x80000000u | (b << 16) | (g << 8) | r;
                    } else {
                        dst_row[x] = 0x80000000u;
                    }
                }
            }
        }

#ifdef SC64_PROFILE
        const uint32_t conv_us = static_cast<uint32_t>(prof::now_us() - tc0);
        gs_backend_present_and_unlock(tex_w, tex_h, conv_us);
#else
        gs_backend_present_and_unlock(tex_w, tex_h, 0);
#endif
    }

private:
    uint8_t* rdram_ = nullptr;
};

} // namespace

bool gfx_init() { init_rgb5551_lut(); return gs_backend_init(); }
void gfx_shutdown() { gs_backend_shutdown(); }

void gfx_show_status_screen(const char* title, const char* line1, const char* line2, const char* line3) {
    if (!gs_backend_valid()) return;
    int tex_w = 0, tex_h = 0;
    uint32_t* fb = gs_backend_lock_fb(tex_w, tex_h);
    if (fb) {
        std::memset(fb, 0, size_t(tex_w) * tex_h * sizeof(uint32_t));
        for (int y = 0; y < 28; ++y) {
            for (int x = 0; x < tex_w; ++x) fb[y * tex_w + x] = 0x80402008u;
        }
        if (title) menu_draw_text(fb, tex_w, tex_h, 12, 10, title, 0x8000E0FFu);
        if (line1) menu_draw_text(fb, tex_w, tex_h, 12, 48, line1, 0x80FFFFFFu);
        if (line2) menu_draw_text(fb, tex_w, tex_h, 12, 64, line2, 0x80CCCCCCu);
        if (line3) menu_draw_text(fb, tex_w, tex_h, 12, 80, line3, 0x80CCCCCCu);
    }
    std::printf("[STATUS] %s | %s | %s | %s\n",
                title ? title : "", line1 ? line1 : "",
                line2 ? line2 : "", line3 ? line3 : "");
    gs_backend_present_and_unlock(tex_w, tex_h);
}

std::unique_ptr<ultramodern::renderer::RendererContext> create_ps2_renderer(
    uint8_t* rdram, ultramodern::renderer::WindowHandle, bool) {
    return std::make_unique<Ps2RendererContext>(rdram);
}

} // namespace sc64::ps2
