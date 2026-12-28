#pragma once
#include <cstdint>
#include <string>

namespace sc64::ps2 {

struct FlashStatus {
    char device[16];      // "mc0:", "mc1:", "mass:", "host:", "NONE"
    char dir_path[64];    // e.g. "mc0:/STARCRAFT64"
    int mc_port;          // 0, 1, or -1 if non-MC
    int free_kb;
    uint32_t save_count;
    uint32_t last_crc32;
    bool loaded_existing;
    bool last_write_ok;
    char status_msg[64];
};

// Initializes 128 KiB Macronix FlashRAM save storage on mc0:/STARCRAFT64 (with mc1:/mass: fallback),
// writes PS2 Browser icon.sys + 3D sc64.icn, and loads existing save (with sc64.bak CRC recovery).
bool flash_init(bool mc_available, std::string& out_path);

// Periodic non-blocking flush for debounced FlashRAM writes (call from main on_update loop).
void flash_tick();

// Forces immediate flush of any pending dirty FlashRAM pages.
bool flash_flush_now();

// Returns active save directory (e.g. "mc0:/STARCRAFT64") for persisting settings/net configs.
std::string flash_save_dir();

FlashStatus flash_get_status();

} // namespace sc64::ps2
