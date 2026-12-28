// Native PlayStation 2 Emotion Engine hot-function accelerations for StarCraft 64.
// Linked via -Wl,--wrap=<sym> so generated/game/funcs_*.c stays 100% unmodified.
// Every function preserves exact N64 bit-for-bit semantics and register conventions.
#include <cstdint>
#include <cstring>

extern "C" {
#include "recomp.h"
}

namespace {

// Fast word-aligned memset on N64 word-swapped RDRAM (32-bit words are contiguous!).
static inline void rdram_memset(uint8_t* rdram, uint32_t addr, uint8_t val, uint32_t len) {
    uint32_t off = addr & 0x7FFFFFu;
    while (len > 0 && (off & 3u) != 0) {
        rdram[off ^ 3u] = val;
        ++off;
        --len;
    }
    const uint32_t bulk = len & ~3u;
    if (bulk > 0) {
        std::memset(rdram + off, val, bulk);
        off += bulk;
        len -= bulk;
    }
    while (len > 0) {
        rdram[off ^ 3u] = val;
        ++off;
        --len;
    }
}

// Fast word-aligned memcpy/memmove on N64 word-swapped RDRAM.
static inline void rdram_memmove(uint8_t* rdram, uint32_t dst_addr, uint32_t src_addr, uint32_t len) {
    if (len == 0 || dst_addr == src_addr) return;
    uint32_t dst = dst_addr & 0x7FFFFFu;
    uint32_t src = src_addr & 0x7FFFFFu;
    if (((dst ^ src) & 3u) == 0 && len >= 16u) {
        if (dst < src) {
            while ((dst & 3u) != 0) {
                rdram[dst ^ 3u] = rdram[src ^ 3u];
                ++dst; ++src; --len;
            }
            const uint32_t bulk = len & ~3u;
            std::memmove(rdram + dst, rdram + src, bulk);
            dst += bulk; src += bulk; len -= bulk;
            while (len > 0) {
                rdram[dst ^ 3u] = rdram[src ^ 3u];
                ++dst; ++src; --len;
            }
            return;
        } else {
            uint32_t d_end = dst + len;
            uint32_t s_end = src + len;
            while (len > 0 && (d_end & 3u) != 0) {
                --d_end; --s_end; --len;
                rdram[d_end ^ 3u] = rdram[s_end ^ 3u];
            }
            const uint32_t bulk = len & ~3u;
            if (bulk > 0) {
                d_end -= bulk; s_end -= bulk; len -= bulk;
                std::memmove(rdram + d_end, rdram + s_end, bulk);
            }
            while (len > 0) {
                --d_end; --s_end; --len;
                rdram[d_end ^ 3u] = rdram[s_end ^ 3u];
            }
            return;
        }
    }
    // Unaligned or small copy
    if (dst < src) {
        for (uint32_t i = 0; i < len; ++i) {
            rdram[(dst + i) ^ 3u] = rdram[(src + i) ^ 3u];
        }
    } else {
        for (uint32_t i = len; i > 0; --i) {
            rdram[(dst + i - 1u) ^ 3u] = rdram[(src + i - 1u) ^ 3u];
        }
    }
}

struct EdgeEntry {
    uint32_t unit_idx;
    int32_t coord;
};

static inline uint32_t bsearch_edges_fast(const EdgeEntry* edges, uint32_t count, int32_t val, uint8_t flag) {
    if (count == 0) return 0;
    const int32_t target = (val << 1) + (flag ? -1 : 1);
    uint32_t lo = 0;
    uint32_t hi = count;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) >> 1;
        const int32_t c2 = edges[mid].coord << 1;
        if (target < c2) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return hi;
}

static uint8_t s_finder_flags[2048]{};

} // namespace

extern "C" {

// Native EE memset (sc64_resident_80091400): 75,550 calls / 20s in 100-unit battle!
void __wrap_sc64_resident_80091400(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t dst = uint32_t(ctx->r4);
    const uint8_t val = uint8_t(ctx->r5 & 0xFFu);
    const uint32_t len = uint32_t(ctx->r6);
    rdram_memset(rdram, dst, val, len);
    ctx->r2 = ctx->r4;
}

// Native EE memcpy (sc64_resident_80091300)
void __wrap_sc64_resident_80091300(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t dst = uint32_t(ctx->r4);
    const uint32_t src = uint32_t(ctx->r5);
    const uint32_t len = uint32_t(ctx->r6);
    rdram_memmove(rdram, dst, src, len);
    ctx->r2 = ctx->r4;
}

// Native EE memmove (sc64_resident_80095970): 10,755 calls / 20s in 100-unit battle!
void __wrap_sc64_resident_80095970(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t dst = uint32_t(ctx->r4);
    const uint32_t src = uint32_t(ctx->r5);
    const uint32_t len = uint32_t(ctx->r6);
    rdram_memmove(rdram, dst, src, len);
    ctx->r2 = ctx->r4;
}

// Native EE binarySearchEdges (sc64_game_80124C48): 61,123 calls / 20s in 100-unit battle!
void __wrap_sc64_game_80124C48(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t count = *reinterpret_cast<const uint32_t*>(rdram + 0x000D39C8u);
    if (count == 0) {
        ctx->r2 = 0;
        return;
    }
    const EdgeEntry* edges = reinterpret_cast<const EdgeEntry*>(rdram + (uint32_t(ctx->r4) & 0x7FFFFFu));
    const int32_t val = int32_t(ctx->r5);
    const uint8_t flag = uint8_t(ctx->r6 & 0xFFu);
    ctx->r2 = int64_t(int32_t(bsearch_edges_fast(edges, count, val, flag)));
}

// Native EE findUnitsInBox (sc64_game_8012F94C): #1 HOTTEST FUNCTION (12.31% of all battle CPU)!
void __wrap_sc64_game_8012F94C(uint8_t* rdram, recomp_context* ctx) {
    const uint32_t box_addr = uint32_t(ctx->r4);
    const int16_t left   = int16_t(MEM_H(0, int32_t(box_addr)));
    const int16_t top    = int16_t(MEM_H(2, int32_t(box_addr)));
    const int16_t right  = int16_t(MEM_H(4, int32_t(box_addr)));
    const int16_t bottom = int16_t(MEM_H(6, int32_t(box_addr)));

    uint32_t* const out_idx_ptr = reinterpret_cast<uint32_t*>(rdram + 0x00114624u);
    uint32_t* const depth_ptr   = reinterpret_cast<uint32_t*>(rdram + 0x001130E4u);
    uint32_t* const depth_stack = reinterpret_cast<uint32_t*>(rdram + 0x001130F0u);
    uint32_t* const out_arr     = reinterpret_cast<uint32_t*>(rdram + 0x00113810u);

    const uint32_t start_idx = *out_idx_ptr;
    const uint32_t depth = *depth_ptr;
    depth_stack[depth] = start_idx;
    *depth_ptr = depth + 1u;

    uint32_t out_idx = start_idx;
    const uint32_t ret_vaddr = 0x80113810u + (start_idx << 2);

    uint16_t q_right = uint16_t(right);
    uint16_t q_bottom = uint16_t(bottom);
    bool check_x = false;
    bool check_y = false;

    const uint16_t max_w = uint16_t(MEM_HU(0x30E0, int32_t(0x80110000)));
    if (int32_t(right) - int32_t(left) + 1 < int32_t(max_w)) {
        q_right = uint16_t(uint16_t(left) + max_w - 1u);
        check_x = true;
    }
    const uint16_t max_h = uint16_t(MEM_HU(0x30E2, int32_t(0x80110000)));
    if (int32_t(bottom) - int32_t(top) + 1 < int32_t(max_h)) {
        q_bottom = uint16_t(uint16_t(top) + max_h - 1u);
        check_y = true;
    }

    const uint32_t edge_cnt = *reinterpret_cast<const uint32_t*>(rdram + 0x000D39C8u);
    const uint32_t x_edges_va = *reinterpret_cast<const uint32_t*>(rdram + 0x000D39C4u);
    const uint32_t y_edges_va = *reinterpret_cast<const uint32_t*>(rdram + 0x000D39C0u);
    const EdgeEntry* x_edges = reinterpret_cast<const EdgeEntry*>(rdram + (x_edges_va & 0x7FFFFFu));
    const EdgeEntry* y_edges = reinterpret_cast<const EdgeEntry*>(rdram + (y_edges_va & 0x7FFFFFu));

    const uint32_t x_lo = bsearch_edges_fast(x_edges, edge_cnt, int32_t(left), 1);
    const uint32_t x_hi = bsearch_edges_fast(x_edges, edge_cnt, int32_t(q_right), 1);
    const uint32_t y_lo = bsearch_edges_fast(y_edges, edge_cnt, int32_t(top), 1);
    const uint32_t y_hi = bsearch_edges_fast(y_edges, edge_cnt, int32_t(q_bottom), 1);

    if (int32_t(x_hi - x_lo) > 0 && int32_t(y_hi - y_lo) > 0) {
        const uint32_t unit_table = *reinterpret_cast<const uint32_t*>(rdram + 0x000D3A10u);
        constexpr uint32_t BOUNDS_BASE = 0x800CAF88u; // 0x800D0000 - 0x5078

        // Pass 1: X interval
        if (!check_x) {
            for (uint32_t i = x_lo; i < x_hi; ++i) {
                const uint32_t uidx = x_edges[i].unit_idx;
                if (uidx < 2048u) s_finder_flags[uidx] = 1u;
            }
        } else {
            for (uint32_t i = x_lo; i < x_hi; ++i) {
                const uint32_t uidx = x_edges[i].unit_idx;
                if (uidx >= 2048u) continue;
                const uint32_t uptr = uidx ? (unit_table + uidx * 0x138u - 0x138u) : 0u;
                const uint16_t utype = uint16_t(MEM_HU(0x64, int32_t(uptr)));
                const uint32_t spr = uint32_t(MEM_W(0xC, int32_t(uptr)));
                const int16_t ux = int16_t(MEM_H(0x14, int32_t(spr)));
                const int16_t bx = int16_t(MEM_H(0, int32_t(BOUNDS_BASE + (uint32_t(utype) << 3))));
                s_finder_flags[uidx] = (int32_t(right) < int32_t(ux) - int32_t(bx)) ? 0u : 1u;
            }
        }

        // Pass 2: Y interval
        if (!check_y) {
            for (uint32_t i = y_lo; i < y_hi; ++i) {
                const uint32_t uidx = y_edges[i].unit_idx;
                if (uidx < 2048u && s_finder_flags[uidx] == 1u) s_finder_flags[uidx] = 3u;
            }
        } else {
            for (uint32_t i = y_lo; i < y_hi; ++i) {
                const uint32_t uidx = y_edges[i].unit_idx;
                if (uidx >= 2048u) continue;
                const uint32_t uptr = uidx ? (unit_table + uidx * 0x138u - 0x138u) : 0u;
                const uint16_t utype = uint16_t(MEM_HU(0x64, int32_t(uptr)));
                const uint32_t spr = uint32_t(MEM_W(0xC, int32_t(uptr)));
                const int16_t uy = int16_t(MEM_H(0x16, int32_t(spr)));
                const int16_t by = int16_t(MEM_H(2, int32_t(BOUNDS_BASE + (uint32_t(utype) << 3))));
                if (int32_t(bottom) < int32_t(uy) - int32_t(by)) continue;
                if (s_finder_flags[uidx] == 1u) s_finder_flags[uidx] = 3u;
            }
        }

        // Pass 3: Emit matches & clear flags
        for (uint32_t i = x_lo; i < x_hi; ++i) {
            const uint32_t uidx = x_edges[i].unit_idx;
            if (uidx >= 2048u) continue;
            if (s_finder_flags[uidx] == 3u) {
                const uint32_t uptr = uidx ? (unit_table + uidx * 0x138u - 0x138u) : 0u;
                out_arr[out_idx++] = uptr;
            }
            s_finder_flags[uidx] = 0u;
        }
    }

    out_arr[out_idx++] = 0u;
    *out_idx_ptr = out_idx;
    ctx->r2 = int64_t(int32_t(ret_vaddr));
}

} // extern "C"
