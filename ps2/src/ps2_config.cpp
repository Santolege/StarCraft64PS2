#include "ps2_config.hpp"
#include "ps2_flash.hpp"

#include <cstdio>
#include <cstring>
#include <libpad.h>
#include <mutex>

namespace sc64::ps2 {

namespace {

constexpr uint32_t CFG_MAGIC = 0x34474353u; // "SCG4"
constexpr uint16_t CFG_VERSION = 1;

Ps2Config g_cfg{};
std::mutex g_cfg_mutex;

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

void clamp_config(Ps2Config& c) {
    if (uint8_t(c.preset) > 2) c.preset = GraphicsPreset::Enhanced;
    if (uint8_t(c.filter_mode) > 3) c.filter_mode = FilterMode::Adaptive;
    if (uint8_t(c.fog_filter) > 2) c.fog_filter = FogFilterMode::Bilinear;
    c.enhanced_effects = c.enhanced_effects ? 1u : 0u;
    c.enhanced_fonts = c.enhanced_fonts ? 1u : 0u;
    c.hw_renderer = c.hw_renderer ? 1u : 0u;
    c.perf_osd = c.perf_osd ? 1u : 0u;
    if (uint8_t(c.hud_scale) > 2) c.hud_scale = HudScale::Normal;
    if (uint8_t(c.video_mode) > 3) c.video_mode = VideoModeId::Ntsc480i;
    if (uint8_t(c.aspect_mode) > 1) c.aspect_mode = AspectMode::Original4x3;
    if (c.offset_x < -32) c.offset_x = -32;
    if (c.offset_x > 32)  c.offset_x = 32;
    if (c.offset_y < -24) c.offset_y = -24;
    if (c.offset_y > 24)  c.offset_y = 24;
    if (c.overscan_pct < 90) c.overscan_pct = 90;
    if (c.overscan_pct > 100) c.overscan_pct = 100;
    if (c.safe_area_pct < 90) c.safe_area_pct = 90;
    if (c.safe_area_pct > 100) c.safe_area_pct = 100;
    if (c.brightness_pct < 80) c.brightness_pct = 80;
    if (c.brightness_pct > 120) c.brightness_pct = 120;
    c.flicker_filter = c.flicker_filter ? 1u : 0u;
    if (uint8_t(c.prompt_style) > 2) c.prompt_style = PromptStyle::PlayStationDS2;
    c.show_prompt_bar = c.show_prompt_bar ? 1u : 0u;
    if (c.master_volume > 100) c.master_volume = 100;
    c.audio_mono = c.audio_mono ? 1u : 0u;
}

void apply_preset_locked(Ps2Config& c, GraphicsPreset preset) {
    c.preset = preset;
    switch (preset) {
        case GraphicsPreset::Original:
            c.filter_mode = FilterMode::Nearest;
            c.fog_filter = FogFilterMode::Bilinear;
            c.enhanced_effects = 0;
            c.enhanced_fonts = 0;
            c.hw_renderer = 1;
            c.aspect_mode = AspectMode::Original4x3;
            c.video_mode = VideoModeId::Ntsc480i;
            c.prompt_style = PromptStyle::OriginalN64;
            c.show_prompt_bar = 0;
            c.brightness_pct = 100;
            break;
        case GraphicsPreset::Enhanced:
            c.filter_mode = FilterMode::Adaptive;
            c.fog_filter = FogFilterMode::SoftSmooth;
            c.enhanced_effects = 1;
            c.enhanced_fonts = 1;
            c.hw_renderer = 1;
            c.prompt_style = PromptStyle::PlayStationDS2;
            c.show_prompt_bar = 1;
            c.brightness_pct = 102;
            break;
        case GraphicsPreset::Performance:
            c.filter_mode = FilterMode::Nearest;
            c.fog_filter = FogFilterMode::Nearest;
            c.enhanced_effects = 0;
            c.enhanced_fonts = 1;
            c.hw_renderer = 1;
            c.video_mode = VideoModeId::Perf480i;
            c.show_prompt_bar = 0;
            c.brightness_pct = 100;
            break;
    }
    clamp_config(c);
}

std::string get_config_path() {
    const std::string dir = flash_save_dir();
    if (!dir.empty()) return dir + "/sc64_ps2.cfg";
    return "host:sc64_ps2.cfg";
}

} // namespace

const Ps2Config& config_get() {
    return g_cfg;
}

void config_set(const Ps2Config& cfg) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg = cfg;
    clamp_config(g_cfg);
}

void config_apply_preset(GraphicsPreset preset) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    apply_preset_locked(g_cfg, preset);
}

void config_reset_defaults() {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg = Ps2Config{};
    apply_preset_locked(g_cfg, GraphicsPreset::Enhanced);
}

void config_reset_safe_video() {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.video_mode = VideoModeId::Ntsc480i;
    g_cfg.aspect_mode = AspectMode::Original4x3;
    g_cfg.offset_x = 0;
    g_cfg.offset_y = 0;
    g_cfg.overscan_pct = 100;
    g_cfg.flicker_filter = 0;
}

bool config_load() {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg = Ps2Config{};
    apply_preset_locked(g_cfg, GraphicsPreset::Enhanced);

    const std::string path = get_config_path();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        std::printf("[CFG] No saved config at %s (using defaults: Enhanced)\n", path.c_str());
        return false;
    }
    Ps2Config loaded{};
    const size_t n = std::fread(&loaded, 1, sizeof(loaded), f);
    std::fclose(f);
    if (n != sizeof(loaded) || loaded.magic != CFG_MAGIC || loaded.version != CFG_VERSION) {
        std::printf("[CFG] Invalid config header at %s (reverting to defaults)\n", path.c_str());
        return false;
    }
    const uint32_t expected_crc = calc_crc32(reinterpret_cast<const uint8_t*>(&loaded),
                                             sizeof(loaded) - sizeof(loaded.crc32));
    if (loaded.crc32 != expected_crc) {
        std::printf("[CFG] Config CRC mismatch (got=0x%08X exp=0x%08X), reverting to defaults\n",
                    loaded.crc32, expected_crc);
        return false;
    }
    clamp_config(loaded);
    g_cfg = loaded;
    std::printf("[CFG] Loaded PS2 config from %s (preset=%s, mode=%s, aspect=%s, filter=%s)\n",
                path.c_str(), config_preset_name(g_cfg.preset),
                config_videomode_name(g_cfg.video_mode),
                config_aspect_name(g_cfg.aspect_mode),
                config_filter_name(g_cfg.filter_mode));
    return true;
}

bool config_save() {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    Ps2Config out = g_cfg;
    out.magic = CFG_MAGIC;
    out.version = CFG_VERSION;
    out.crc32 = calc_crc32(reinterpret_cast<const uint8_t*>(&out),
                           sizeof(out) - sizeof(out.crc32));
    const std::string path = get_config_path();
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        std::printf("[CFG] Failed to save config to %s\n", path.c_str());
        return false;
    }
    const size_t w = std::fwrite(&out, 1, sizeof(out), f);
    std::fclose(f);
    if (w != sizeof(out)) {
        std::printf("[CFG] Short write saving config to %s\n", path.c_str());
        return false;
    }
    std::printf("[CFG] Saved PS2 config to %s (CRC=0x%08X)\n", path.c_str(), out.crc32);
    return true;
}

void config_check_boot_safe_mode(uint16_t raw_ps2_buttons) {
    constexpr uint16_t SAFE_COMBO = PAD_L1 | PAD_R1 | PAD_SELECT;
    if ((raw_ps2_buttons & SAFE_COMBO) == SAFE_COMBO) {
        std::printf("[CFG] Safe-mode combo (L1+R1+SELECT) held at boot -> resetting video to NTSC 480i!\n");
        config_reset_safe_video();
        config_save();
    }
}

const char* config_preset_name(GraphicsPreset p) {
    switch (p) {
        case GraphicsPreset::Original: return "ORIGINAL";
        case GraphicsPreset::Enhanced: return "ENHANCED";
        case GraphicsPreset::Performance: return "PERFORMANCE";
    }
    return "ENHANCED";
}

const char* config_filter_name(FilterMode f) {
    switch (f) {
        case FilterMode::Nearest: return "NEAREST";
        case FilterMode::Bilinear: return "BILINEAR";
        case FilterMode::Adaptive: return "ADAPTIVE";
        case FilterMode::EnhancedPixelArt: return "PIXEL ART+";
    }
    return "ADAPTIVE";
}

const char* config_fog_name(FogFilterMode f) {
    switch (f) {
        case FogFilterMode::Nearest: return "NEAREST";
        case FogFilterMode::Bilinear: return "BILINEAR";
        case FogFilterMode::SoftSmooth: return "SOFT SMOOTH";
    }
    return "BILINEAR";
}

const char* config_videomode_name(VideoModeId m) {
    switch (m) {
        case VideoModeId::Ntsc480i: return "NTSC 480i (640x448)";
        case VideoModeId::Ntsc480p: return "NTSC 480p (640x480)";
        case VideoModeId::Pal576i:  return "PAL 576i (640x512)";
        case VideoModeId::Perf480i: return "PERF 480i (512x448)";
    }
    return "NTSC 480i (640x448)";
}

const char* config_aspect_name(AspectMode a) {
    switch (a) {
        case AspectMode::Original4x3: return "ORIGINAL 4:3";
        case AspectMode::Widescreen16x9Safe: return "16:9 SAFE (NO STRETCH)";
    }
    return "ORIGINAL 4:3";
}

const char* config_hud_scale_name(HudScale h) {
    switch (h) {
        case HudScale::Small: return "SMALL";
        case HudScale::Normal: return "NORMAL";
        case HudScale::Large: return "LARGE";
    }
    return "NORMAL";
}

const char* config_prompt_style_name(PromptStyle s) {
    switch (s) {
        case PromptStyle::PlayStationDS2: return "DUALSHOCK 2";
        case PromptStyle::OriginalN64: return "ORIGINAL N64";
        case PromptStyle::AutoUsb: return "AUTO / USB KB+M";
    }
    return "DUALSHOCK 2";
}

} // namespace sc64::ps2
