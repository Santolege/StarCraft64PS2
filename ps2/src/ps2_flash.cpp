#include "ps2_flash.hpp"
#include "flash_device.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <libmc.h>

namespace sc64::ps2 {

namespace {

constexpr size_t FLASH_CAPACITY = 128 * 1024;
constexpr size_t FLASH_PAGE_SIZE = 128;
constexpr size_t FLASH_SECTOR_SIZE = 16 * 1024;
constexpr uint8_t READY_STATUS = 0x8C;
constexpr int MIN_FREE_KB_NEW = 160; // 128 KiB save + icon.sys + sc64.icn + metadata
constexpr std::array<uint8_t, 8> SILICON_ID = {
    0x11, 0x11, 0x80, 0x01, 0x00, 0xC2, 0x00, 0x1D
};

enum class FlashMode { Array, Status, Silicon, Page };
enum class FlashErase { None, Sector, Chip };

struct FlashMeta {
    uint32_t magic;    // 0x34364353 ("SC64")
    uint32_t version;  // 1
    uint32_t rev;
    uint32_t crc32;
};

using Clock = std::chrono::steady_clock;

std::mutex g_flash_mutex;
std::array<uint8_t, FLASH_CAPACITY> g_data{};
std::array<uint8_t, FLASH_PAGE_SIZE> g_page{};
std::string g_save_dir;
std::string g_save_path;
std::string g_bak_path;
std::string g_meta_path;
int g_mc_port = -1;
bool g_mc_available = false;
FlashMode g_mode = FlashMode::Array;
FlashErase g_erase = FlashErase::None;
uint32_t g_sector = 0;
bool g_pending_status = false;
bool g_initialized = false;
bool g_dirty = false;
Clock::time_point g_last_dirty_tp{};
FlashStatus g_status{};

uint32_t calc_crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

bool check_mc_slot(int port, int& out_free_kb) {
    int type = 0, free_kb = 0, formatted = 0, ret = 0;
    mcGetInfo(port, 0, &type, &free_kb, &formatted);
    mcSync(0, nullptr, &ret);
    if (ret >= -2 && type == 2 && formatted != 0) {
        out_free_kb = free_kb;
        return true;
    }
    out_free_kb = 0;
    return false;
}

// Writes a valid 3D PS2 Browser icon (sc64.icn: glowing cyan Protoss/Terran crystal octahedron)
// and standard 964-byte icon.sys so PS2 Browser displays "StarCraft 64" cleanly!
void ensure_ps2_browser_icon(const std::string& dir) {
    const std::string sys_path = dir + "/icon.sys";
    const std::string icn_path = dir + "/sc64.icn";

    // Write sc64.icn if missing
    if (FILE* chk = std::fopen(icn_path.c_str(), "rb")) {
        std::fclose(chk);
    } else {
        // Minimal valid PS2 3D Icon format (version 0x00010000, 1 shape, untextured Gouraud, 8 tris = 24 verts)
        struct IcnHeader {
            uint32_t magic;        // 0x00010000
            uint32_t anim_shapes;  // 1
            uint32_t tex_type;     // 0x07 (uncompressed/untextured Gouraud)
            uint32_t reserved;     // 0
            uint32_t n_verts;      // 24 (8 triangles)
        } hdr{0x00010000u, 1u, 0x06u, 0u, 24u};

        struct IcnVert {
            int16_t x, y, z, w;
            int16_t nx, ny, nz, nw;
            int16_t u, v;
            uint8_t r, g, b, a;
        };
        // Octahedron points (4.12 fixed-point, scale ~1.8)
        constexpr int16_t S = 7000;
        const int16_t P[6][3] = {
            { 0,  S,  0}, // 0 top
            { 0, -S,  0}, // 1 bottom
            { S,  0,  0}, // 2 +X
            { 0,  0,  S}, // 3 +Z
            {-S,  0,  0}, // 4 -X
            { 0,  0, -S}, // 5 -Z
        };
        const int F[8][3] = {
            {0,2,3}, {0,3,4}, {0,4,5}, {0,5,2},
            {1,3,2}, {1,4,3}, {1,5,4}, {1,2,5},
        };
        const uint8_t C[8][3] = {
            {40,220,255}, {20,180,255}, {60,140,255}, {30,200,240},
            {15,120,200}, {10,90,180},  {25,100,190}, {20,140,220},
        };
        IcnVert verts[24]{};
        for (int f = 0; f < 8; ++f) {
            for (int k = 0; k < 3; ++k) {
                auto& v = verts[f * 3 + k];
                const int pi = F[f][k];
                v.x = P[pi][0]; v.y = P[pi][1]; v.z = P[pi][2]; v.w = 4096;
                v.nx = P[pi][0] / 2; v.ny = P[pi][1] / 2; v.nz = P[pi][2] / 2; v.nw = 4096;
                v.u = 0; v.v = 0;
                v.r = C[f][0]; v.g = C[f][1]; v.b = C[f][2]; v.a = 0x80;
            }
        }
        // Minimal 1-frame animation header + 1 frame key
        struct AnimHeader {
            uint32_t id_tag;     // 0x01
            uint32_t frame_len;  // 1
            float anim_speed;    // 1.0f
            uint32_t play_off;   // 0
            uint32_t n_frames;   // 1
            uint32_t shape_id;   // 0
            uint32_t n_keys;     // 1
            float key_time;      // 0.0f
            float key_val;       // 1.0f
        } anim{1u, 1u, 1.0f, 0u, 1u, 0u, 1u, 0.0f, 1.0f};

        if (FILE* fp = std::fopen(icn_path.c_str(), "wb")) {
            std::fwrite(&hdr, sizeof(hdr), 1, fp);
            std::fwrite(verts, sizeof(verts), 1, fp);
            std::fwrite(&anim, sizeof(anim), 1, fp);
            std::fclose(fp);
        }
    }

    // Write icon.sys if missing
    if (FILE* chk = std::fopen(sys_path.c_str(), "rb")) {
        std::fclose(chk);
    } else {
        mcIcon icon{};
        std::memcpy(icon.head, "PS2D", 4);
        icon.nlOffset = 24; // Line break after "StarCraft 64" (12 full-width Shift-JIS chars = 24 bytes)
        icon.trans = 0x60;
        // Deep Terran/Protoss space blue gradient background
        icon.bgCol[0][0] = 8;  icon.bgCol[0][1] = 20; icon.bgCol[0][2] = 64;  icon.bgCol[0][3] = 0;
        icon.bgCol[1][0] = 8;  icon.bgCol[1][1] = 20; icon.bgCol[1][2] = 64;  icon.bgCol[1][3] = 0;
        icon.bgCol[2][0] = 2;  icon.bgCol[2][1] = 6;  icon.bgCol[2][2] = 24;  icon.bgCol[2][3] = 0;
        icon.bgCol[3][0] = 2;  icon.bgCol[3][1] = 6;  icon.bgCol[3][2] = 24;  icon.bgCol[3][3] = 0;
        icon.lightDir[0][0] = 0.5f;  icon.lightDir[0][1] = 0.5f;  icon.lightDir[0][2] = 0.5f;
        icon.lightDir[1][0] = -0.5f; icon.lightDir[1][1] = 0.5f;  icon.lightDir[1][2] = -0.5f;
        icon.lightDir[2][0] = 0.0f;  icon.lightDir[2][1] = -1.0f; icon.lightDir[2][2] = 0.0f;
        icon.lightCol[0][0] = 0.6f; icon.lightCol[0][1] = 0.9f; icon.lightCol[0][2] = 1.0f;
        icon.lightCol[1][0] = 0.3f; icon.lightCol[1][1] = 0.4f; icon.lightCol[1][2] = 0.8f;
        icon.lightCol[2][0] = 0.2f; icon.lightCol[2][1] = 0.2f; icon.lightCol[2][2] = 0.4f;
        icon.lightAmbient[0] = 0.35f; icon.lightAmbient[1] = 0.4f; icon.lightAmbient[2] = 0.5f;
        // Shift-JIS title: "ＳｔａｒＣｒａｆｔ　６４" + "Ｓａｖｅ　Ｄａｔａ"
        static const uint8_t sjis_title[] = {
            0x82,0x72, 0x82,0x94, 0x82,0x81, 0x82,0x92, // Star
            0x82,0x62, 0x82,0x92, 0x82,0x81, 0x82,0x86, 0x82,0x94, // Craft
            0x81,0x40, 0x82,0x55, 0x82,0x53, // " 64" (24 bytes)
            0x82,0x72, 0x82,0x81, 0x82,0x96, 0x82,0x85, // Save
            0x81,0x40, 0x82,0x63, 0x82,0x81, 0x82,0x94, 0x82,0x81, // " Data"
            0x00
        };
        std::memcpy(icon.title, sjis_title, sizeof(sjis_title));
        std::memcpy(icon.view, "sc64.icn", 9);
        std::memcpy(icon.copy, "sc64.icn", 9);
        std::memcpy(icon.del,  "sc64.icn", 9);

        if (FILE* fp = std::fopen(sys_path.c_str(), "wb")) {
            std::fwrite(&icon, sizeof(icon), 1, fp);
            std::fclose(fp);
        }
    }
}

bool write_file_exact(const std::string& path, const void* buf, size_t len) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const size_t wr = std::fwrite(buf, 1, len, fp);
    const int rc = std::fclose(fp);
    return (wr == len) && (rc == 0);
}

bool read_file_exact(const std::string& path, void* buf, size_t len) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    const size_t rd = std::fread(buf, 1, len, fp);
    std::fclose(fp);
    return rd == len;
}

bool flush_to_storage_locked() {
    if (g_save_path.empty()) return false;

    // Re-verify Memory Card presence and free space before writing (handles card swap/removal!)
    if (g_mc_port >= 0 && g_mc_available) {
        int free_kb = 0;
        if (!check_mc_slot(g_mc_port, free_kb)) {
            g_status.last_write_ok = false;
            std::snprintf(g_status.status_msg, sizeof(g_status.status_msg),
                          "MC%d REMOVED OR UNFORMATTED", g_mc_port);
            std::printf("[FLASH] Error: %s\n", g_status.status_msg);
            return false;
        }
        g_status.free_kb = free_kb;
        FILE* exist = std::fopen(g_save_path.c_str(), "rb");
        const bool already_exists = (exist != nullptr);
        if (exist) std::fclose(exist);
        if (!already_exists && free_kb < MIN_FREE_KB_NEW) {
            g_status.last_write_ok = false;
            std::snprintf(g_status.status_msg, sizeof(g_status.status_msg),
                          "MC%d FULL (%d KB FREE, NEED %d KB)", g_mc_port, free_kb, MIN_FREE_KB_NEW);
            std::printf("[FLASH] Error: %s\n", g_status.status_msg);
            return false;
        }
        int ret = 0;
        mcMkDir(g_mc_port, 0, "/STARCRAFT64");
        mcSync(0, nullptr, &ret);
        ensure_ps2_browser_icon(g_save_dir);
    }

    // Back up previous verified save before overwriting (if space allows on MC)
    // Static buffer (protected by g_flash_mutex) — NEVER allocate 128 KiB on a 64 KiB EE thread stack!
    if (!g_bak_path.empty() && (g_mc_port < 0 || g_status.free_kb >= 280)) {
        static std::array<uint8_t, FLASH_CAPACITY> prev{};
        if (read_file_exact(g_save_path, prev.data(), prev.size())) {
            write_file_exact(g_bak_path, prev.data(), prev.size());
        }
    }

    const uint32_t crc = calc_crc32(g_data.data(), g_data.size());
    if (!write_file_exact(g_save_path, g_data.data(), g_data.size())) {
        g_status.last_write_ok = false;
        std::snprintf(g_status.status_msg, sizeof(g_status.status_msg), "WRITE FAILED (%s)", g_status.device);
        static int warn_cnt = 0;
        if (warn_cnt++ < 4) {
            std::printf("[FLASH] Warning: failed to write %s\n", g_save_path.c_str());
        }
        return false;
    }

    ++g_status.save_count;
    g_status.last_crc32 = crc;
    g_status.last_write_ok = true;
    if (!g_meta_path.empty()) {
        FlashMeta meta{0x34364353u, 1u, g_status.save_count, crc};
        write_file_exact(g_meta_path, &meta, sizeof(meta));
    }
    g_dirty = false;
    std::snprintf(g_status.status_msg, sizeof(g_status.status_msg),
                  "SAVED #%u (%s, CRC=%08X)", g_status.save_count, g_status.device, crc);
    std::printf("[FLASH] %s\n", g_status.status_msg);
    return true;
}

void command_locked(uint32_t value) {
    const uint8_t opcode = static_cast<uint8_t>(value >> 24);
    if (opcode == 0xD2 && !g_pending_status) {
        g_pending_status = true;
        return;
    }
    g_pending_status = false;

    switch (opcode) {
        case 0x3C: // Select Chip Erase
            g_erase = FlashErase::Chip;
            break;
        case 0x4B: // Select Sector Erase
            g_erase = FlashErase::Sector;
            g_sector = (value & 0x3FFu) >> 7;
            break;
        case 0x78: // Execute Erase
            if (g_erase != FlashErase::None) {
                if (g_erase == FlashErase::Chip) {
                    g_data.fill(0xFF);
                } else {
                    const size_t off = size_t(g_sector) * FLASH_SECTOR_SIZE;
                    if (off + FLASH_SECTOR_SIZE <= g_data.size()) {
                        std::memset(g_data.data() + off, 0xFF, FLASH_SECTOR_SIZE);
                    }
                }
                g_dirty = true;
                g_last_dirty_tp = Clock::now();
                g_erase = FlashErase::None;
                g_mode = FlashMode::Status;
            }
            break;
        case 0xA5: { // Program Page (bitwise AND onto erased flash)
            const size_t base = size_t(value & 0x3FFu) * FLASH_PAGE_SIZE;
            if (base + FLASH_PAGE_SIZE <= g_data.size()) {
                for (size_t i = 0; i < FLASH_PAGE_SIZE; ++i) {
                    g_data[base + i] &= g_page[i];
                }
                g_dirty = true;
                g_last_dirty_tp = Clock::now();
            }
            g_page.fill(0xFF);
            g_mode = FlashMode::Status;
            break;
        }
        case 0xB4: // Load Page Buffer
            g_mode = FlashMode::Page;
            break;
        case 0xD2: // Status Mode (2nd consecutive D2)
            g_mode = FlashMode::Status;
            break;
        case 0xE1: // Silicon ID
            g_mode = FlashMode::Silicon;
            break;
        case 0xF0: // Read Array (end of flash write sequence -> commit dirty buffer once!)
            g_mode = FlashMode::Array;
            if (g_dirty) {
                flush_to_storage_locked();
            }
            break;
        default:
            std::printf("[FLASH] Unsupported command 0x%08X\n", value);
            break;
    }
}

void read_locked(uint32_t offset, uint8_t* output, size_t count) {
    for (size_t index = 0; index < count; ++index) {
        const uint32_t address = (offset & ~0x7FFFu) | ((offset + static_cast<uint32_t>(index)) & 0x7FFFu);
        switch (g_mode) {
            case FlashMode::Array:
                output[index] = (address < FLASH_CAPACITY) ? g_data[address] : 0u;
                break;
            case FlashMode::Page:
                output[index] = g_page[(offset + index) & 0x7Fu];
                break;
            case FlashMode::Silicon:
                output[index] = SILICON_ID[index & 7u];
                break;
            case FlashMode::Status:
                output[index] = (offset & 0x20000u) ? 0xFFu : ((index & 1u) ? READY_STATUS : 0u);
                break;
        }
    }
}

void write_locked(uint32_t offset, const uint8_t* input, size_t count) {
    if (g_mode == FlashMode::Page) {
        for (size_t index = 0; index < count; ++index) {
            g_page[(offset + index) & 0x7Fu] = input[index];
        }
    }
}

} // namespace

bool flash_init(bool mc_available, std::string& out_path) {
    std::lock_guard<std::mutex> lock(g_flash_mutex);
    g_data.fill(0xFF);
    g_page.fill(0xFF);
    g_mode = FlashMode::Array;
    g_erase = FlashErase::None;
    g_sector = 0;
    g_pending_status = false;
    g_dirty = false;
    g_mc_available = mc_available;
    g_mc_port = -1;
    std::memset(&g_status, 0, sizeof(g_status));
    std::strcpy(g_status.device, "NONE");
    g_status.mc_port = -1;

    // 1. Probe PS2 Memory Card Slot 0 (mc0:) then Slot 1 (mc1:), NEVER formatting any card!
    if (mc_available) {
        mcInit(MC_TYPE_XMC);
        for (int port = 0; port < 2; ++port) {
            int free_kb = 0;
            if (check_mc_slot(port, free_kb)) {
                const std::string dev = (port == 0) ? "mc0:" : "mc1:";
                const std::string dir = dev + "/STARCRAFT64";
                const std::string candidate = dir + "/sc64.fla";
                FILE* exist = std::fopen(candidate.c_str(), "rb");
                const bool has_existing = (exist != nullptr);
                if (exist) std::fclose(exist);
                if (has_existing || free_kb >= MIN_FREE_KB_NEW) {
                    int ret = 0;
                    mcMkDir(port, 0, "/STARCRAFT64");
                    mcSync(0, nullptr, &ret);
                    ensure_ps2_browser_icon(dir);
                    g_mc_port = port;
                    g_save_dir = dir;
                    g_save_path = candidate;
                    g_bak_path = dir + "/sc64.bak";
                    g_meta_path = dir + "/sc64.crc";
                    std::strcpy(g_status.device, dev.c_str());
                    std::snprintf(g_status.dir_path, sizeof(g_status.dir_path), "%s", dir.c_str());
                    g_status.mc_port = port;
                    g_status.free_kb = free_kb;
                    break;
                } else {
                    std::printf("[FLASH] %s formatted but low space (%d KB free, need %d KB)\n",
                                dev.c_str(), free_kb, MIN_FREE_KB_NEW);
                }
            }
        }
    }

    // 2. Fallback to USB mass:/STARCRAFT64/ if no usable Memory Card
    if (g_save_path.empty()) {
        if (FILE* test = std::fopen("mass:/STARCRAFT64/sc64.fla", "rb")) {
            std::fclose(test);
            g_save_dir = "mass:/STARCRAFT64";
            g_save_path = "mass:/STARCRAFT64/sc64.fla";
            g_bak_path = "mass:/STARCRAFT64/sc64.bak";
            g_meta_path = "mass:/STARCRAFT64/sc64.crc";
            std::strcpy(g_status.device, "mass:");
            std::strcpy(g_status.dir_path, "mass:/STARCRAFT64");
        } else if (FILE* test2 = std::fopen("mass:sc64.fla", "rb")) {
            std::fclose(test2);
            g_save_dir = "mass:";
            g_save_path = "mass:sc64.fla";
            g_bak_path = "mass:sc64.bak";
            g_meta_path = "mass:sc64.crc";
            std::strcpy(g_status.device, "mass:");
            std::strcpy(g_status.dir_path, "mass:");
        } else {
            g_save_dir = "host:";
            g_save_path = "host:sc64.fla";
            g_bak_path.clear();
            g_meta_path.clear();
            std::strcpy(g_status.device, "host:");
            std::strcpy(g_status.dir_path, "host:");
        }
    }

    // 3. Load existing FlashRAM with CRC verification and automatic sc64.bak recovery
    FlashMeta meta{};
    const bool has_meta = !g_meta_path.empty() && read_file_exact(g_meta_path, &meta, sizeof(meta)) &&
                          meta.magic == 0x34364353u;
    bool loaded = false;
    if (read_file_exact(g_save_path, g_data.data(), g_data.size())) {
        const uint32_t crc = calc_crc32(g_data.data(), g_data.size());
        if (!has_meta || meta.crc32 == crc) {
            loaded = true;
            g_status.last_crc32 = crc;
            g_status.save_count = has_meta ? meta.rev : 1u;
            std::snprintf(g_status.status_msg, sizeof(g_status.status_msg),
                          "LOADED %s (CRC=%08X)", g_status.device, crc);
            std::printf("[FLASH] Loaded 128 KiB from %s (CRC=%08X, free=%d KB)\n",
                        g_save_path.c_str(), crc, g_status.free_kb);
        } else {
            std::printf("[FLASH] CRC mismatch on %s (got %08X, expected %08X), trying backup...\n",
                        g_save_path.c_str(), crc, meta.crc32);
        }
    }
    if (!loaded && !g_bak_path.empty() && read_file_exact(g_bak_path, g_data.data(), g_data.size())) {
        loaded = true;
        g_status.last_crc32 = calc_crc32(g_data.data(), g_data.size());
        std::snprintf(g_status.status_msg, sizeof(g_status.status_msg), "RECOVERED FROM BACKUP");
        std::printf("[FLASH] Recovered 128 KiB from backup %s\n", g_bak_path.c_str());
    }
    if (!loaded) {
        g_data.fill(0xFF);
        std::snprintf(g_status.status_msg, sizeof(g_status.status_msg),
                      "NEW SAVE READY (%s, %d KB FREE)", g_status.device, g_status.free_kb);
        std::printf("[FLASH] New 128 KiB FlashRAM at %s (%d KB free)\n",
                    g_save_path.c_str(), g_status.free_kb);
    }

    g_status.loaded_existing = loaded;
    g_status.last_write_ok = true;
    out_path = g_save_path;
    g_initialized = true;
    return true;
}

void flash_tick() {
    std::lock_guard<std::mutex> lock(g_flash_mutex);
    if (!g_dirty) return;
    if (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_last_dirty_tp).count() >= 500) {
        flush_to_storage_locked();
    }
}

bool flash_flush_now() {
    std::lock_guard<std::mutex> lock(g_flash_mutex);
    if (!g_dirty) return true;
    return flush_to_storage_locked();
}

std::string flash_save_dir() {
    std::lock_guard<std::mutex> lock(g_flash_mutex);
    return g_save_dir;
}

FlashStatus flash_get_status() {
    std::lock_guard<std::mutex> lock(g_flash_mutex);
    return g_status;
}

} // namespace sc64::ps2

extern "C" uint32_t sc64_flash_pio_read(uint32_t physical) {
    if (physical < 0x08000000u || physical >= 0x10000000u) return 0;
    std::lock_guard<std::mutex> lock(sc64::ps2::g_flash_mutex);
    uint8_t bytes[4] = {0, 0, 0, 0};
    sc64::ps2::read_locked(physical - 0x08000000u, bytes, 4);
    return (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) |
           (uint32_t(bytes[2]) << 8)  |  uint32_t(bytes[3]);
}

extern "C" void sc64_flash_pio_write(uint32_t physical, uint32_t value) {
    if (physical < 0x08000000u || physical >= 0x10000000u) return;
    std::lock_guard<std::mutex> lock(sc64::ps2::g_flash_mutex);
    const uint32_t offset = physical - 0x08000000u;
    if (offset == 0x10000u) {
        sc64::ps2::command_locked(value);
    } else {
        const uint8_t bytes[4] = {
            uint8_t(value >> 24), uint8_t(value >> 16),
            uint8_t(value >> 8),  uint8_t(value)
        };
        sc64::ps2::write_locked(offset, bytes, 4);
    }
}

extern "C" void sc64_flash_dma(uint8_t* rdram, uint32_t guest,
                               uint32_t physical, uint32_t size, uint32_t direction) {
    if (physical < 0x08000000u || physical >= 0x10000000u) return;
    const uint32_t address = guest & 0x1FFFFFFFu;
    if (address >= 0x800000u || size > 0x800000u - address || direction > 1u) return;

    std::lock_guard<std::mutex> lock(sc64::ps2::g_flash_mutex);
    const uint32_t offset = physical - 0x08000000u;
    if (direction == 0u) { // Flash -> RDRAM
        uint8_t tmp[256];
        uint32_t done = 0;
        while (done < size) {
            const uint32_t chunk = (size - done) < sizeof(tmp) ? (size - done) : sizeof(tmp);
            sc64::ps2::read_locked(offset + done, tmp, chunk);
            for (uint32_t i = 0; i < chunk; ++i) {
                rdram[(address + done + i) ^ 3u] = tmp[i];
            }
            done += chunk;
        }
    } else { // RDRAM -> Flash
        uint8_t tmp[256];
        uint32_t done = 0;
        while (done < size) {
            const uint32_t chunk = (size - done) < sizeof(tmp) ? (size - done) : sizeof(tmp);
            for (uint32_t i = 0; i < chunk; ++i) {
                tmp[i] = rdram[(address + done + i) ^ 3u];
            }
            sc64::ps2::write_locked(offset + done, tmp, chunk);
            done += chunk;
        }
    }
}
