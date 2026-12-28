#include "ps2_rom.hpp"
#include "ps2_iop.hpp"
#include "ps2_prof.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <malloc.h>
#include <mutex>
#include <thread>
#include <unistd.h>

extern "C" int GetThreadId(void);
extern "C" int ChangeThreadPriority(int thread_id, int priority);

namespace sc64::ps2 {

namespace {

constexpr uint32_t ROM_SIZE = 32u * 1024u * 1024u; // 32 MiB StarCraft 64 (USA)
constexpr uint32_t BLOCK_SHIFT = 14;               // 16 KiB blocks (~4x lower CDVD lock latency)
constexpr uint32_t BLOCK_SIZE = 1u << BLOCK_SHIFT;
constexpr uint32_t BLOCK_MASK = BLOCK_SIZE - 1u;
constexpr uint32_t MAX_BLOCKS = ROM_SIZE >> BLOCK_SHIFT; // 2048 blocks
constexpr uint32_t TARGET_CACHE_SLOTS = 640;       // 640 * 16 KiB = 10.0 MiB LRU cache
constexpr uint32_t FALLBACK_CACHE_SLOTS = 384;     // 384 * 16 KiB = 6.0 MiB fallback
constexpr uint32_t PREWARM_BLOCKS = 256;           // First 4.0 MiB (0x000000..0x400000)

enum class RomFormat { Z64, V64, N64 };

struct CacheSlot {
    uint32_t block_id = 0xFFFFFFFFu;
    uint64_t last_used = 0;
    uint8_t* data = nullptr;
};

std::mutex g_rom_mutex;   // Protects g_slots, g_block_to_slot & g_stats (never held during read!)
std::mutex g_io_mutex;    // Serializes g_rom_fd lseek/read
int g_rom_fd = -1;
uint32_t g_cur_fd_pos = 0;
RomFormat g_rom_format = RomFormat::Z64;
uint8_t* g_cache_pool = nullptr;
uint8_t* g_stage_buf = nullptr; // 16 KiB staging buffer for async/sync I/O
uint32_t g_num_slots = 0;
CacheSlot g_slots[TARGET_CACHE_SLOTS];
int16_t g_block_to_slot[MAX_BLOCKS];
uint64_t g_lru_clock = 0;
RomCacheStats g_stats{};

// Background sequential read-ahead prefetch thread
std::mutex g_pf_mutex;
std::condition_variable g_pf_cv;
std::thread g_pf_thread;
std::atomic<bool> g_pf_stop{false};
uint32_t g_pf_hint = 0xFFFFFFFFu;

void normalize_block(uint8_t* buf, size_t n, RomFormat fmt) {
    if (fmt == RomFormat::V64) {
        for (size_t i = 0; i + 1 < n; i += 2) {
            uint8_t t = buf[i];
            buf[i] = buf[i + 1];
            buf[i + 1] = t;
        }
    } else if (fmt == RomFormat::N64) {
        for (size_t i = 0; i + 3 < n; i += 4) {
            uint8_t b0 = buf[i], b1 = buf[i + 1], b2 = buf[i + 2], b3 = buf[i + 3];
            buf[i] = b3; buf[i + 1] = b2; buf[i + 2] = b1; buf[i + 3] = b0;
        }
    }
}

size_t read_exact(int fd, uint8_t* dst, size_t want) {
    size_t total = 0;
    while (total < want) {
        ssize_t n = ::read(fd, dst + total, want - total);
        if (n <= 0) break;
        total += static_cast<size_t>(n);
    }
    return total;
}

bool is_block_cached_locked(uint32_t block_id) {
    return block_id < MAX_BLOCKS && g_block_to_slot[block_id] >= 0;
}

uint32_t insert_block_locked(uint32_t block_id, const uint8_t* src) {
    ++g_lru_clock;
    if (block_id < MAX_BLOCKS) {
        const int16_t existing = g_block_to_slot[block_id];
        if (existing >= 0) {
            g_slots[existing].last_used = g_lru_clock;
            return static_cast<uint32_t>(existing);
        }
    }
    uint32_t victim = 0;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < g_num_slots; ++i) {
        if (g_slots[i].last_used < oldest) {
            oldest = g_slots[i].last_used;
            victim = i;
        }
    }
    CacheSlot& slot = g_slots[victim];
    if (slot.block_id < MAX_BLOCKS) {
        g_block_to_slot[slot.block_id] = -1;
    }
    std::memcpy(slot.data, src, BLOCK_SIZE);
    slot.block_id = block_id;
    slot.last_used = g_lru_clock;
    if (block_id < MAX_BLOCKS) {
        g_block_to_slot[block_id] = static_cast<int16_t>(victim);
    }
    return victim;
}

void read_block_from_disk_to_stage(uint32_t block_id) {
    const uint32_t offset = block_id << BLOCK_SHIFT;
    std::memset(g_stage_buf, 0, BLOCK_SIZE);
    if (g_rom_fd >= 0 && offset < ROM_SIZE) {
        if (g_cur_fd_pos != offset) {
            const off_t pos = ::lseek(g_rom_fd, static_cast<off_t>(offset), SEEK_SET);
            if (pos < 0) return;
            g_cur_fd_pos = static_cast<uint32_t>(pos);
        }
        size_t to_read = BLOCK_SIZE;
        if (offset + to_read > ROM_SIZE) to_read = ROM_SIZE - offset;
        const size_t got = read_exact(g_rom_fd, g_stage_buf, to_read);
        g_cur_fd_pos += static_cast<uint32_t>(got);
        g_stats.bytes_read += got;
        normalize_block(g_stage_buf, got, g_rom_format);
    }
}

void prefetch_worker_loop() {
    // Priority 66: strictly above guest (68) to prevent priority inversion on g_io_mutex!
    // Sleeps with 0% EE CPU while IOP cdrom0: performs the 16 KiB DMA read.
    ChangeThreadPriority(GetThreadId(), 66);
    while (!g_pf_stop.load()) {
        uint32_t start_blk = 0xFFFFFFFFu;
        {
            std::unique_lock<std::mutex> lk(g_pf_mutex);
            g_pf_cv.wait(lk, [] { return g_pf_stop.load() || g_pf_hint != 0xFFFFFFFFu; });
            if (g_pf_stop.load()) break;
            start_blk = g_pf_hint;
            g_pf_hint = 0xFFFFFFFFu;
        }
        // Prefetch next 4 sequential blocks (64 KiB ahead) into the 10 MiB LRU cache
        for (uint32_t ahead = 0; ahead < 4u && !g_pf_stop.load(); ++ahead) {
            const uint32_t blk = start_blk + ahead;
            if (blk >= MAX_BLOCKS) break;
            {
                std::lock_guard<std::mutex> lk(g_rom_mutex);
                if (is_block_cached_locked(blk)) continue;
            }
            std::lock_guard<std::mutex> io_lk(g_io_mutex);
            // Re-check after acquiring IO lock in case foreground already loaded it
            {
                std::lock_guard<std::mutex> lk(g_rom_mutex);
                if (is_block_cached_locked(blk)) continue;
            }
            read_block_from_disk_to_stage(blk);
            {
                std::lock_guard<std::mutex> lk(g_rom_mutex);
                insert_block_locked(blk, g_stage_buf);
            }
        }
    }
}

void trigger_prefetch(uint32_t next_blk) {
    if (next_blk >= MAX_BLOCKS) return;
    {
        std::lock_guard<std::mutex> lk(g_pf_mutex);
        g_pf_hint = next_blk;
    }
    g_pf_cv.notify_one();
}

// Ensures block_id is in cache and invokes fn(const uint8_t* block_data) while holding g_rom_mutex
template <typename Fn>
void with_block(uint32_t block_id, Fn&& fn) {
    // Fast path: O(1) cache hit
    if (block_id < MAX_BLOCKS) {
        std::lock_guard<std::mutex> lk(g_rom_mutex);
        const int16_t slot_idx = g_block_to_slot[block_id];
        if (slot_idx >= 0) {
            g_slots[slot_idx].last_used = ++g_lru_clock;
            ++g_stats.hits;
            fn(g_slots[slot_idx].data);
            // Keep sequential read-ahead fed 4 blocks (64 KiB) ahead!
            for (uint32_t k = 1u; k <= 4u; ++k) {
                const uint32_t next_blk = block_id + k;
                if (next_blk >= MAX_BLOCKS) break;
                if (g_block_to_slot[next_blk] < 0) {
                    trigger_prefetch(next_blk);
                    break;
                }
            }
            return;
        }
    }

    // Slow path: foreground cache miss (do NOT hold g_rom_mutex during read!)
    {
#ifdef SC64_PROFILE
        const uint64_t t_wait0 = prof::now_us();
#endif
        std::lock_guard<std::mutex> io_lk(g_io_mutex);
#ifdef SC64_PROFILE
        const uint32_t wait_us = static_cast<uint32_t>(prof::now_us() - t_wait0);
#endif
        // Check again in case prefetch thread just loaded it while we waited for g_io_mutex!
        if (block_id < MAX_BLOCKS) {
            std::lock_guard<std::mutex> lk(g_rom_mutex);
            const int16_t slot_idx = g_block_to_slot[block_id];
            if (slot_idx >= 0) {
#ifdef SC64_PROFILE
                if (wait_us > 0u) prof::add_rom_read_us(wait_us, 0u);
#endif
                g_slots[slot_idx].last_used = ++g_lru_clock;
                ++g_stats.hits;
                fn(g_slots[slot_idx].data);
                for (uint32_t k = 1u; k <= 4u; ++k) {
                    const uint32_t next_blk = block_id + k;
                    if (next_blk >= MAX_BLOCKS) break;
                    if (g_block_to_slot[next_blk] < 0) {
                        trigger_prefetch(next_blk);
                        break;
                    }
                }
                return;
            }
        }
#ifdef SC64_PROFILE
        const uint64_t t0 = prof::now_us();
#endif
        read_block_from_disk_to_stage(block_id);
#ifdef SC64_PROFILE
        prof::add_rom_read_us(wait_us + static_cast<uint32_t>(prof::now_us() - t0), 1u);
#endif
        std::lock_guard<std::mutex> lk(g_rom_mutex);
        ++g_stats.misses;
        const uint32_t idx = insert_block_locked(block_id, g_stage_buf);
        fn(g_slots[idx].data);
    }
    trigger_prefetch(block_id + 1u);
}

} // namespace

bool rom_open_auto(std::string& out_path, std::string& out_error) {
    std::lock_guard<std::mutex> lock(g_rom_mutex);
    if (g_rom_fd >= 0) return true;

    static const char* const candidates[] = {
        "cdrom0:\\SC64.Z64;1",
        "cdrom0:\\STARCRAFT64.Z64;1",
        "mass:SC64.Z64",
        "mass:starcraft64.z64",
        "mass:StarCraft 64 (USA).z64",
        "mass:StarCraft 64 (USA).n64",
        "host:SC64.Z64",
        "host:starcraft64.z64",
        "host:StarCraft 64 (USA).z64",
        "host:StarCraft 64 (USA).n64",
        "mc0:/STARCRAFT64/sc64.z64",
    };

    for (const char* path : candidates) {
        int fd = ::open(path, O_RDONLY);
        if (fd < 0) continue;
        uint8_t hdr[4]{};
        if (read_exact(fd, hdr, 4) != 4) {
            ::close(fd);
            continue;
        }
        RomFormat fmt = RomFormat::Z64;
        if (hdr[0] == 0x80 && hdr[1] == 0x37 && hdr[2] == 0x12 && hdr[3] == 0x40) {
            fmt = RomFormat::Z64;
        } else if (hdr[0] == 0x37 && hdr[1] == 0x80 && hdr[2] == 0x40 && hdr[3] == 0x12) {
            fmt = RomFormat::V64;
        } else if (hdr[0] == 0x40 && hdr[1] == 0x12 && hdr[2] == 0x37 && hdr[3] == 0x80) {
            fmt = RomFormat::N64;
        } else {
            ::close(fd);
            continue;
        }

        if (!g_cache_pool) {
            g_num_slots = TARGET_CACHE_SLOTS;
            g_cache_pool = reinterpret_cast<uint8_t*>(memalign(64, size_t(g_num_slots) * BLOCK_SIZE));
            if (!g_cache_pool) {
                g_num_slots = FALLBACK_CACHE_SLOTS;
                g_cache_pool = reinterpret_cast<uint8_t*>(memalign(64, size_t(g_num_slots) * BLOCK_SIZE));
            }
            g_stage_buf = reinterpret_cast<uint8_t*>(memalign(64, BLOCK_SIZE));
            if (!g_cache_pool || !g_stage_buf) {
                if (g_cache_pool) { free(g_cache_pool); g_cache_pool = nullptr; }
                if (g_stage_buf)  { free(g_stage_buf);  g_stage_buf = nullptr; }
                ::close(fd);
                out_error = "Out of EE RAM allocating ROM cache";
                return false;
            }
            for (uint32_t i = 0; i < g_num_slots; ++i) {
                g_slots[i].block_id = 0xFFFFFFFFu;
                g_slots[i].last_used = 0;
                g_slots[i].data = g_cache_pool + size_t(i) * BLOCK_SIZE;
            }
            for (uint32_t i = 0; i < MAX_BLOCKS; ++i) {
                g_block_to_slot[i] = -1;
            }
        }

        g_rom_fd = fd;
        g_rom_format = fmt;
        g_cur_fd_pos = 4;

        // Sequentially pre-warm the first 4.0 MiB (0x000000..0x400000) to eliminate
        // cross-stream CDVD seek thrashing between video (0x1B2K) and audio (0x15D9K).
        const uint32_t prewarm_count = (PREWARM_BLOCKS < g_num_slots) ? PREWARM_BLOCKS : g_num_slots;
        if (::lseek(g_rom_fd, 0, SEEK_SET) == 0) {
            g_cur_fd_pos = 0;
            for (uint32_t blk = 0; blk < prewarm_count; ++blk) {
                const size_t got = read_exact(g_rom_fd, g_stage_buf, BLOCK_SIZE);
                if (got == 0) break;
                g_cur_fd_pos += static_cast<uint32_t>(got);
                g_stats.bytes_read += got;
                if (got < BLOCK_SIZE) std::memset(g_stage_buf + got, 0, BLOCK_SIZE - got);
                normalize_block(g_stage_buf, got, g_rom_format);
                insert_block_locked(blk, g_stage_buf);
            }
        }

        out_path = path;
        g_pf_stop.store(false);
        g_pf_thread = std::thread(prefetch_worker_loop);
        std::printf("[ROM] Opened %s (fmt=%d, %u MiB POSIX O(1) 16 KiB LRU, pre-warmed %u KiB)\n",
                    path, int(fmt), (g_num_slots * BLOCK_SIZE) / (1024u * 1024u),
                    (prewarm_count * BLOCK_SIZE) / 1024u);
        return true;
    }

    out_error = "ROM not found (checked cdrom0:\\SC64.Z64;1, mass:, host:)";
    return false;
}

void rom_close() {
    g_pf_stop.store(true);
    g_pf_cv.notify_all();
    if (g_pf_thread.joinable()) g_pf_thread.join();

    std::lock_guard<std::mutex> io_lk(g_io_mutex);
    std::lock_guard<std::mutex> lock(g_rom_mutex);
    if (g_rom_fd >= 0) {
        ::close(g_rom_fd);
        g_rom_fd = -1;
        g_cur_fd_pos = 0;
    }
    if (g_cache_pool) {
        free(g_cache_pool);
        g_cache_pool = nullptr;
    }
    if (g_stage_buf) {
        free(g_stage_buf);
        g_stage_buf = nullptr;
    }
    g_num_slots = 0;
    for (uint32_t i = 0; i < MAX_BLOCKS; ++i) {
        g_block_to_slot[i] = -1;
    }
}

RomCacheStats rom_cache_stats() {
    std::lock_guard<std::mutex> lock(g_rom_mutex);
    return g_stats;
}

} // namespace sc64::ps2

extern "C" bool ps2_rom_is_loaded(void) {
    return sc64::ps2::g_rom_fd >= 0;
}

extern "C" void ps2_rom_dma_read(uint8_t* rdram, uint32_t ram_addr, uint32_t rom_offset, uint32_t num_bytes) {
    uint32_t dst_off = ram_addr - 0x80000000u;
    uint32_t rem = num_bytes;
    uint32_t cur_rom = rom_offset;

    while (rem > 0) {
        const uint32_t blk = cur_rom >> sc64::ps2::BLOCK_SHIFT;
        const uint32_t in_blk = cur_rom & sc64::ps2::BLOCK_MASK;
        uint32_t chunk = sc64::ps2::BLOCK_SIZE - in_blk;
        if (chunk > rem) chunk = rem;

        sc64::ps2::with_block(blk, [&](const uint8_t* blk_data) {
            const uint8_t* src = blk_data + in_blk;
            uint32_t i = 0;
            if ((dst_off & 3u) == 0u) {
                uint32_t words = chunk >> 2;
                uint32_t* dst32 = reinterpret_cast<uint32_t*>(rdram + dst_off);
                for (uint32_t w = 0; w < words; ++w) {
                    const uint8_t* p = src + (w << 2);
                    dst32[w] = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
                               (uint32_t(p[2]) << 8)  |  uint32_t(p[3]);
                }
                i = words << 2;
            }
            for (; i < chunk; ++i) {
                rdram[(dst_off + i) ^ 3u] = src[i];
            }
        });

        dst_off += chunk;
        cur_rom += chunk;
        rem -= chunk;
    }
}

extern "C" uint32_t ps2_rom_pio_read(uint32_t rom_offset) {
    const uint32_t blk = rom_offset >> sc64::ps2::BLOCK_SHIFT;
    const uint32_t in_blk = rom_offset & sc64::ps2::BLOCK_MASK;
    uint32_t val = 0;
    if (in_blk + 4u <= sc64::ps2::BLOCK_SIZE) {
        sc64::ps2::with_block(blk, [&](const uint8_t* blk_data) {
            const uint8_t* src = blk_data + in_blk;
            val = (uint32_t(src[0]) << 24) | (uint32_t(src[1]) << 16) |
                  (uint32_t(src[2]) << 8)  |  uint32_t(src[3]);
        });
        return val;
    }
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t off = rom_offset + i;
        sc64::ps2::with_block(off >> sc64::ps2::BLOCK_SHIFT, [&](const uint8_t* blk_data) {
            val = (val << 8) | blk_data[off & sc64::ps2::BLOCK_MASK];
        });
    }
    return val;
}
