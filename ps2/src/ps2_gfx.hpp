#pragma once
#include <ultramodern/renderer_context.hpp>
#include <cstdint>
#include <memory>

namespace sc64::ps2 {

// Initializes PlayStation 2 Graphics Synthesizer via gsKit (auto NTSC/PAL).
bool gfx_init();
void gfx_shutdown();

// Displays a simple boot/status splash message before the game starts.
void gfx_show_status_screen(const char* title, const char* line1, const char* line2 = nullptr, const char* line3 = nullptr);

// Creates the N64ModernRuntime RendererContext backed by zero-copy S2DEX2 + PS2 GS.
std::unique_ptr<ultramodern::renderer::RendererContext> create_ps2_renderer(
    uint8_t* rdram, ultramodern::renderer::WindowHandle window_handle, bool developer_mode);

} // namespace sc64::ps2
