#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "pin_config.h"

#ifdef __cplusplus
extern "C" {
#endif

// Initialize the I2S Audio Pipeline (ES8311 Codec + I2S Master + FM8002E Amp)
bool audio_pipeline_init(uint32_t sample_rate);

// Set hardware output volume (0 - 100%)
void audio_pipeline_set_volume(uint8_t volume_pct);

// Enable or mute the external speaker amplifier (FM8002E)
void audio_pipeline_set_mute(bool mute);

// Write 16-bit Stereo PCM data to I2S DMA buffer
// (blocks up to timeout_ms, returns number of bytes written)
size_t audio_pipeline_write(const void* src, size_t size_bytes, uint32_t timeout_ms);

// Generate and play a synthetic sine wave tone
void audio_pipeline_play_tone(uint32_t freq_hz, uint32_t duration_ms);

// Play a soft, bell-like musical chime note with exponential decay envelope
void audio_pipeline_play_chime(uint32_t freq_hz, uint32_t duration_ms);

// Play a sparkling, multi-note music-box welcome jingle
void audio_pipeline_play_jingle(void);

// Check if audio pipeline is active
bool audio_pipeline_is_ready(void);

#ifdef __cplusplus
}
#endif
