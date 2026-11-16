#pragma once

#include <lvgl.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Initialize the Video Player UI
void ui_init(void);

// UI Update Helpers
void ui_set_playback_state(bool is_playing);
void ui_set_progress(uint32_t current_sec, uint32_t total_sec);
void ui_set_title(const char* title);
void ui_set_status(const char* status);
void ui_set_volume(uint8_t vol_percent);

// User Interaction Callbacks (can be hooked by media player engine)
typedef void (*ui_play_pause_cb_t)(bool play);
typedef void (*ui_seek_cb_t)(uint32_t target_sec);
typedef void (*ui_volume_cb_t)(uint8_t volume);
typedef void (*ui_file_open_cb_t)(void);
typedef void (*ui_file_select_cb_t)(const char* full_path, const char* filename);

void ui_register_callbacks(ui_play_pause_cb_t play_cb,
                           ui_seek_cb_t seek_cb,
                           ui_volume_cb_t vol_cb,
                           ui_file_open_cb_t file_cb);

void ui_set_file_select_callback(ui_file_select_cb_t select_cb);

// Open the interactive File Browser modal dialog
void ui_open_file_browser(void);
void ui_close_file_browser(void);

// Rebuild the inline file list shown in the main video viewport
void ui_refresh_file_list(void);

// Show/hide the inline list (hidden while video frames are being drawn)
void ui_show_file_list(bool visible);

#ifdef __cplusplus
}
#endif
