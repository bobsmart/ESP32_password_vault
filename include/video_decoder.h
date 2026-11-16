#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VIDEO_STATE_STOPPED = 0,
    VIDEO_STATE_PLAYING,
    VIDEO_STATE_PAUSED,
    VIDEO_STATE_COMPLETED,
    VIDEO_STATE_ERROR
} video_playback_state_t;

typedef struct {
    char current_file[128];
    uint32_t total_frames;
    uint32_t current_frame;
    uint32_t fps;
    uint32_t duration_sec;
    uint32_t current_sec;
    uint16_t width;
    uint16_t height;
    video_playback_state_t state;
} video_player_info_t;

// Initialize the Video Player Engine and background FreeRTOS decoder task
bool video_player_init(void);

// Open a media file (.mjpeg, .mjpg, .avi, .jpg)
bool video_player_open(const char* file_path);

// Playback controls
void video_player_play(void);
void video_player_pause(void);
void video_player_toggle_play_pause(void);
void video_player_stop(void);
void video_player_seek(uint32_t target_sec);

// Query engine status
const video_player_info_t* video_player_get_info(void);
bool video_player_is_playing(void);

// Push engine progress into the LVGL widget tree.
// MUST be called from the thread that owns LVGL (the Arduino loop task) —
// never from the decoder FreeRTOS task, since LVGL is not thread-safe.
void video_player_ui_sync(void);

#ifdef __cplusplus
}
#endif
