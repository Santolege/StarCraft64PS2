#pragma once
#include <cstdint>

namespace sc64::ps2 {

enum class GraphicsPreset : uint8_t {
    Original = 0,
    Enhanced = 1,
    Performance = 2,
};

enum class FilterMode : uint8_t {
    Nearest = 0,
    Bilinear = 1,
    Adaptive = 2,
    EnhancedPixelArt = 3,
};

enum class FogFilterMode : uint8_t {
    Nearest = 0,
    Bilinear = 1,
    SoftSmooth = 2,
};

enum class VideoModeId : uint8_t {
    Ntsc480i = 0,   // 640x448 Interlaced 60Hz (Safe Default)
    Ntsc480p = 1,   // 640x480 Progressive 60Hz (DTV 480p)
    Pal576i  = 2,   // 640x512 Interlaced 50Hz
    Perf480i = 3,   // 512x448 Interlaced 60Hz (Low VRAM / High Perf)
};

enum class AspectMode : uint8_t {
    Original4x3 = 0,
    Widescreen16x9Safe = 1, // Aspect-preserved 4:3 inside 16:9 frame (no stretching)
};

enum class HudScale : uint8_t {
    Small = 0,
    Normal = 1,
    Large = 2,
};

enum class PromptStyle : uint8_t {
    PlayStationDS2 = 0,
    OriginalN64 = 1,
    AutoUsb = 2,
};

struct Ps2Config {
    uint32_t magic = 0x34474353u; // "SCG4"
    uint16_t version = 1;
    uint16_t reserved = 0;

    // Graphics
    GraphicsPreset preset = GraphicsPreset::Enhanced;
    FilterMode filter_mode = FilterMode::Adaptive;
    FogFilterMode fog_filter = FogFilterMode::Bilinear;
    uint8_t enhanced_effects = 1;
    uint8_t enhanced_fonts = 1;
    uint8_t hw_renderer = 1;
    uint8_t perf_osd = 0;
    HudScale hud_scale = HudScale::Normal;

    // Display
    VideoModeId video_mode = VideoModeId::Ntsc480i;
    AspectMode aspect_mode = AspectMode::Original4x3;
    int8_t offset_x = 0;       // -32 .. +32
    int8_t offset_y = 0;       // -24 .. +24
    uint8_t overscan_pct = 100; // 90 .. 100
    uint8_t safe_area_pct = 96; // 90 .. 100
    uint8_t brightness_pct = 100; // 80 .. 120
    uint8_t flicker_filter = 0; // 0=Off, 1=On

    // Controls / Prompts
    PromptStyle prompt_style = PromptStyle::PlayStationDS2;
    uint8_t show_prompt_bar = 1;

    // Audio (only real supported controls — CPU mixes into single stereo stream)
    uint8_t master_volume = 100; // 0 .. 100
    uint8_t audio_mono = 0;      // 0=Stereo, 1=Mono

    uint32_t crc32 = 0;
};

const Ps2Config& config_get();
void config_set(const Ps2Config& cfg);
void config_apply_preset(GraphicsPreset preset);
void config_reset_defaults();
void config_reset_safe_video();

bool config_load();
bool config_save();

// Safe-mode boot check (L1 + R1 + SELECT held at startup resets video to NTSC 480i)
void config_check_boot_safe_mode(uint16_t raw_ps2_buttons);

const char* config_preset_name(GraphicsPreset p);
const char* config_filter_name(FilterMode f);
const char* config_fog_name(FogFilterMode f);
const char* config_videomode_name(VideoModeId m);
const char* config_aspect_name(AspectMode a);
const char* config_hud_scale_name(HudScale h);
const char* config_prompt_style_name(PromptStyle s);

} // namespace sc64::ps2
