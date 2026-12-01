#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "pin_config.h"

#ifdef __cplusplus
extern "C" {
#endif

// ES8311 codec control (I2C). Must run before any I2S audio starts.
bool audio_codec_init(void);

// Hardware output volume 0..100 (writes ES8311 reg 0x32)
void audio_codec_set_volume(uint8_t volume_pct);

// FM8002E speaker amplifier (active LOW enable)
void audio_codec_set_mute(bool mute);

bool audio_codec_is_ready(void);

#ifdef __cplusplus
}
#endif
