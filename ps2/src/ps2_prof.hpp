#pragma once
#include <cstdint>

namespace sc64::gfx {
struct GfxFrameStats;
}

namespace sc64::ps2::prof {

#ifdef SC64_PROFILE

struct AudioSnap {
    uint32_t sample_rate;
    uint32_t buffered_samples;
    uint32_t underruns;
    uint32_t overruns;
    uint64_t total_stereo_frames;
};

void init();
void on_vi_tick(uint64_t vi_field, uint32_t frontend_state, uint16_t guest_mode = 0);
void add_rom_read_us(uint32_t us, uint32_t misses);
void add_present_metrics(uint32_t conv_us, uint32_t dma_us, uint32_t vsync_us, uint32_t flip_us);
void on_dl_complete(uint32_t gbi_us, uint32_t rsi_us, uint32_t rect_w, uint32_t rect_h,
                    uint32_t img_hash, uint32_t frontend_state, const AudioSnap& audio,
                    uint16_t guest_mode = 0, const sc64::gfx::GfxFrameStats* gfx = nullptr);
void maybe_dump_if_finished(uint32_t frontend_state, uint16_t guest_mode = 0);
void on_input_poll();
void on_guest_input_read(uint16_t n64_buttons);
void add_cpu_wait_us(int kind, uint32_t us); // 0=idle, 1=guest_poll, 2=ai, 3=line, 4=wait_ext
uint64_t now_us();

#ifdef SC64_BENCH_GAMEPLAY
// Returns true if virtual bench input overrides physical DS2 port 0 raw buttons & stick.
bool bench_get_virtual_pad(uint16_t& raw_ps2_buttons, int8_t& stick_x, int8_t& stick_y);
#endif

#else

struct AudioSnap {
    uint32_t sample_rate;
    uint32_t buffered_samples;
    uint32_t underruns;
    uint32_t overruns;
    uint64_t total_stereo_frames;
};

inline void init() {}
inline void on_vi_tick(uint64_t, uint32_t, uint16_t = 0) {}
inline void add_rom_read_us(uint32_t, uint32_t) {}
inline void add_present_metrics(uint32_t, uint32_t, uint32_t, uint32_t) {}
inline void on_dl_complete(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const AudioSnap&,
                           uint16_t = 0, const sc64::gfx::GfxFrameStats* = nullptr) {}
inline void maybe_dump_if_finished(uint32_t, uint16_t = 0) {}
inline void on_input_poll() {}
inline void on_guest_input_read(uint16_t) {}
inline void add_cpu_wait_us(int, uint32_t) {}
inline uint64_t now_us() { return 0; }

#endif

} // namespace sc64::ps2::prof
