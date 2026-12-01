#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Callback fired when the current track finishes (or fails to start)
typedef void (*mp3_finished_cb_t)(void);

// Init ES8311 codec + I2S decoder engine
bool mp3_player_init(void);

// Must be called often (Arduino loop task) to pump the decoder
void mp3_player_loop(void);

// Play a mount-relative path, e.g. "/Music/song.mp3"
bool mp3_player_play(const char* path);
void mp3_player_stop(void);
void mp3_player_pause_resume(void);

bool mp3_player_is_playing(void);
bool mp3_player_is_paused(void);

// Volume 0..100
void mp3_player_set_volume(uint8_t pct);
uint8_t mp3_player_get_volume(void);

uint32_t mp3_player_duration_sec(void);
uint32_t mp3_player_position_sec(void);

const char* mp3_player_current_path(void);

void mp3_player_on_finished(mp3_finished_cb_t cb);

#ifdef __cplusplus
}
#endif
