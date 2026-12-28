#include "ps2_audio.hpp"
#include "ps2_config.hpp"
#include "ps2_iop.hpp"
#include "ps2_prof.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <audsrv.h>

extern "C" int GetThreadId(void);
extern "C" int ChangeThreadPriority(int thread_id, int priority);

namespace sc64::ps2 {

namespace {

constexpr size_t RING_SAMPLES = 32768; // 64 KiB stereo 16-bit PCM ring buffer (~1.48s @ 11025 Hz)
constexpr size_t RING_MASK = RING_SAMPLES - 1;
constexpr uint32_t AUDSRV_OUT_RATE = 22050;
using Clock = std::chrono::steady_clock;

std::mutex g_audio_mutex;
int16_t g_ring[RING_SAMPLES]{};
size_t g_read_pos = 0;
size_t g_write_pos = 0;
size_t g_buffered = 0;
uint32_t g_sample_rate = 11025;
std::deque<Clock::time_point> g_dma_ends;
Clock::time_point g_dma_cursor{};
bool g_dma_cursor_valid = false;
std::atomic<bool> g_audio_ready{false};
std::atomic<bool> g_audio_stop{false};
std::atomic<bool> g_need_prebuffer{true};
std::thread g_audio_thread;
uint32_t g_underruns = 0;
uint32_t g_overruns = 0;
uint64_t g_total_stereo_frames = 0;
bool g_ever_queued = false;

void retire_dma_locked() {
    const auto now = Clock::now();
    while (!g_dma_ends.empty() && g_dma_ends.front() <= now) {
        g_dma_ends.pop_front();
    }
}

void audio_pump_loop() {
    // Dedicated EE priority 44 (above gfx 46, main 64, guest 68) so SPU2 audsrv is never starved.
    // All audsrv RPC calls happen strictly on this single thread (never concurrently from guest!).
    ChangeThreadPriority(GetThreadId(), 44);

    struct audsrv_fmt_t fmt{};
    fmt.bits = 16;
    fmt.freq = static_cast<int>(AUDSRV_OUT_RATE);
    fmt.channels = 2;
    audsrv_set_format(&fmt);
    audsrv_set_volume(MAX_VOLUME);

    int16_t in_chunk[512];   // 256 stereo frames input
    int16_t out_chunk[1040]; // Up to 520 stereo frames output (with gentle PLL rate match)
    int16_t prev_l = 0, prev_r = 0;
    bool prebuffer_ready = false;
    uint8_t last_vol = 255;

    while (!g_audio_stop.load()) {
        const auto& cfg = config_get();
        if (cfg.master_volume != last_vol) {
            last_vol = cfg.master_volume;
            audsrv_set_volume((int(last_vol) * MAX_VOLUME) / 100);
        }
        const bool mono = (cfg.audio_mono != 0);
        size_t got = 0;
        size_t rem_buf = 0;
        uint32_t in_rate = 11025;
        {
            std::lock_guard<std::mutex> lock(g_audio_mutex);
            in_rate = g_sample_rate;
            if (g_need_prebuffer.load(std::memory_order_relaxed)) {
                prebuffer_ready = false;
            }
            if (!prebuffer_ready) {
                // Accumulate ~180 ms @ 11025 Hz (FMV) or ~250 ms @ 22050 Hz (absorbs 200ms cold DVD spikes!)
                const size_t target_samples = (in_rate <= 13000) ? 3968u : 11024u;
                if (g_buffered >= target_samples) {
                    prebuffer_ready = true;
                    g_need_prebuffer.store(false, std::memory_order_relaxed);
                }
            }
            if (prebuffer_ready) {
                got = (g_buffered < 512 ? g_buffered : 512) & ~size_t(1);
                for (size_t i = 0; i < got; ++i) {
                    in_chunk[i] = g_ring[g_read_pos];
                    g_read_pos = (g_read_pos + 1) & RING_MASK;
                }
                g_buffered -= got;
                rem_buf = g_buffered;
            }
        }
        if (got > 0) {
            // Exact 16.16 fixed-point linear resampler from ANY N64 sample rate (11025/16000/22050/32000 Hz)
            // to native SPU2 audsrv 22050 Hz, with gentle PLL rate match to absorb crystal drift.
            const size_t in_frames = got >> 1;
            const size_t low_thresh = (size_t(in_rate) * 2u * 180u) / 1000u; // 180 ms in stereo samples
            uint32_t eff_out_rate = AUDSRV_OUT_RATE;
            if (rem_buf < low_thresh) {
                eff_out_rate = (rem_buf < (low_thresh >> 1)) ? (AUDSRV_OUT_RATE + 330u) : (AUDSRV_OUT_RATE + 172u);
            }
            const uint32_t step_fp = (uint32_t(in_rate) << 16) / eff_out_rate;
            size_t out_n = 0;
            uint32_t pos_fp = 0;
            const uint32_t limit_fp = uint32_t(in_frames) << 16;
            while (pos_fp < limit_fp && out_n + 2 <= 1040) {
                const uint32_t idx = pos_fp >> 16;
                const int32_t frac = int32_t((pos_fp >> 8) & 0xFFu);
                const int32_t l0 = (idx == 0) ? int32_t(prev_l) : int32_t(in_chunk[(idx - 1) * 2]);
                const int32_t r0 = (idx == 0) ? int32_t(prev_r) : int32_t(in_chunk[(idx - 1) * 2 + 1]);
                const int32_t l1 = int32_t(in_chunk[idx * 2]);
                const int32_t r1 = int32_t(in_chunk[idx * 2 + 1]);
                int16_t sl = static_cast<int16_t>(l0 + (((l1 - l0) * frac) >> 8));
                int16_t sr = static_cast<int16_t>(r0 + (((r1 - r0) * frac) >> 8));
                if (mono) {
                    const int16_t m = static_cast<int16_t>((int32_t(sl) + int32_t(sr)) >> 1);
                    sl = sr = m;
                }
                out_chunk[out_n++] = sl;
                out_chunk[out_n++] = sr;
                pos_fp += step_fp;
            }
            prev_l = in_chunk[got - 2];
            prev_r = in_chunk[got - 1];
            const int bytes = static_cast<int>(out_n * sizeof(int16_t));
            audsrv_wait_audio(bytes);
            audsrv_play_audio(reinterpret_cast<const char*>(out_chunk), bytes);
        } else {
            if (prebuffer_ready && audsrv_queued() == 0) {
                std::lock_guard<std::mutex> lock(g_audio_mutex);
                if (g_ever_queued) ++g_underruns;
                // Re-arm pre-roll after loading-screen silence so gameplay resumes with a full jitter buffer
                prebuffer_ready = false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    }
}

} // namespace

bool audio_init(bool audsrv_loaded) {
    if (!audsrv_loaded) {
        std::printf("[AUDIO] audsrv IRX not loaded; running silent\n");
        return false;
    }
    if (audsrv_init() != 0) {
        std::printf("[AUDIO] audsrv_init failed: %s\n", audsrv_get_error_string());
        return false;
    }
    g_audio_ready.store(true);
    g_audio_stop.store(false);
    g_audio_thread = std::thread(audio_pump_loop);
    std::printf("[AUDIO] SPU2 audsrv initialized (%u Hz stereo, 2x upsample for 11025 Hz)\n", AUDSRV_OUT_RATE);
    return true;
}

void audio_shutdown() {
    g_audio_stop.store(true);
    if (g_audio_thread.joinable()) g_audio_thread.join();
    if (g_audio_ready.exchange(false)) {
        audsrv_quit();
    }
}

void audio_set_frequency(uint32_t rate) {
    if (rate < 8000 || rate > 48000) return;
    std::lock_guard<std::mutex> lock(g_audio_mutex);
    if (rate != g_sample_rate) {
        g_sample_rate = rate;
        g_dma_ends.clear();
        g_dma_cursor_valid = false;
        g_need_prebuffer.store(true, std::memory_order_relaxed);
        std::printf("[AUDIO] Sample rate -> %u Hz\n", rate);
    }
}

void audio_queue_samples(int16_t* samples, size_t count) {
    if (!samples || count == 0) return;
    std::lock_guard<std::mutex> lock(g_audio_mutex);
    retire_dma_locked();
    const auto now = Clock::now();
    // Maintain a continuous hardware AI clock cursor so sub-millisecond poll latency
    // never accumulates into a -0.7% sample rate deficit (10944 Hz vs 11025 Hz)!
    if (!g_dma_cursor_valid || (now > g_dma_cursor && (now - g_dma_cursor) > std::chrono::milliseconds(60))) {
        g_dma_cursor = now;
        g_dma_cursor_valid = true;
    }
    const auto begin = g_dma_ends.empty() ? g_dma_cursor : g_dma_ends.back();
    const uint64_t ns = (uint64_t(count / 2) * 1'000'000'000ull) / (g_sample_rate ? g_sample_rate : 11025);
    const auto end_tp = begin + std::chrono::nanoseconds(ns);
    g_dma_cursor = end_tp;
    if (g_dma_ends.size() < 2) {
        g_dma_ends.push_back(end_tp);
    } else {
        g_dma_ends.back() = end_tp;
    }

    if (!g_audio_ready.load()) return;
    g_ever_queued = true;
    g_total_stereo_frames += (count / 2);
    for (size_t i = 0; i < count; ++i) {
        if (g_buffered >= RING_SAMPLES) {
            g_read_pos = (g_read_pos + 1) & RING_MASK;
            --g_buffered;
            ++g_overruns;
        }
        // N64ModernRuntime word-swapped halfwords: swap stereo pair index (i ^ 1)
        g_ring[g_write_pos] = samples[i ^ 1];
        g_write_pos = (g_write_pos + 1) & RING_MASK;
        ++g_buffered;
    }
}

size_t audio_samples_remaining() {
    std::lock_guard<std::mutex> lock(g_audio_mutex);
    retire_dma_locked();
    if (g_dma_ends.empty()) return 0;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(g_dma_ends.back() - Clock::now()).count();
    return ns > 0 ? static_cast<size_t>((uint64_t(ns) * g_sample_rate + 999'999'999ull) / 1'000'000'000ull) : 0;
}

uint32_t audio_ai_status() {
    std::lock_guard<std::mutex> lock(g_audio_mutex);
    retire_dma_locked();
    return (g_dma_ends.empty() ? 0u : 0x40000000u) | (g_dma_ends.size() >= 2 ? 0x80000000u : 0u);
}

prof::AudioSnap audio_prof_snap() {
    std::lock_guard<std::mutex> lock(g_audio_mutex);
    return {g_sample_rate, static_cast<uint32_t>(g_buffered), g_underruns, g_overruns, g_total_stereo_frames};
}

} // namespace sc64::ps2
