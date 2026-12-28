#pragma once
#include "ps2_prof.hpp"
#include <cstddef>
#include <cstdint>

namespace sc64::ps2 {

bool audio_init(bool audsrv_loaded);
void audio_shutdown();
void audio_set_frequency(uint32_t rate);
void audio_queue_samples(int16_t* samples, size_t count);
size_t audio_samples_remaining();
uint32_t audio_ai_status();
prof::AudioSnap audio_prof_snap();

} // namespace sc64::ps2
