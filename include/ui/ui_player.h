#pragma once

#include <lvgl.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_MODE_HOME = 0,
    UI_MODE_MUSIC,
    UI_MODE_IMAGES,
    UI_MODE_SETTINGS
} ui_mode_t;

enum {
    UI_ACTION_PREV = 0,
    UI_ACTION_PLAY_PAUSE = 1,
    UI_ACTION_NEXT = 2
};

typedef struct {
    void (*play_track)(int lib_index);
    void (*add_track)(int lib_index);
    void (*add_folder)(const char* dir);
    void (*transport)(int action);
    void (*volume)(uint8_t pct);
    void (*brightness)(uint8_t pct);
    void (*rescan)(void);
    void (*bt_set_enabled)(bool on);
    const char* (*bt_status)(void);
} ui_callbacks_t;

void ui_init(void);
void ui_set_callbacks(const ui_callbacks_t* cb);
void ui_show_mode(ui_mode_t mode);

// Rebuild all music lists (folders / artists / albums / playlist)
void ui_refresh_music(void);

// Update the fixed mini player bar
void ui_set_now_playing(const char* title, const char* artist, bool playing, bool paused);
void ui_update_progress(void);

// Transient status message in the music header
void ui_toast(const char* msg);

// Sync a slider without firing its callback
void ui_sync_volume(uint8_t pct);

// Refresh the Bluetooth row (state text + switch) from the app layer
void ui_refresh_bt(void);

#ifdef __cplusplus
}
#endif
