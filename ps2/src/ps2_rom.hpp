#pragma once
#include <cstdint>
#include <string>

namespace sc64::ps2 {

// Opens StarCraft 64 ROM from cdrom0:, mass:, host:, or mc0: and initializes the 8 MiB LRU streaming cache.
bool rom_open_auto(std::string& out_path, std::string& out_error);
void rom_close();

struct RomCacheStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t bytes_read = 0;
};
RomCacheStats rom_cache_stats();

} // namespace sc64::ps2

extern "C" {
bool ps2_rom_is_loaded(void);
void ps2_rom_dma_read(uint8_t* rdram, uint32_t ram_addr, uint32_t rom_offset, uint32_t num_bytes);
uint32_t ps2_rom_pio_read(uint32_t rom_offset);
}
