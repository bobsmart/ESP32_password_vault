#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Remote command codes received over BLE
enum {
    BT_CMD_PLAY_PAUSE = 0x01,
    BT_CMD_NEXT       = 0x02,
    BT_CMD_PREV       = 0x03,
    BT_CMD_VOL_UP     = 0x04,
    BT_CMD_VOL_DOWN   = 0x05,
    BT_CMD_SEEK_FWD   = 0x06,
    BT_CMD_SEEK_BACK  = 0x07,
};

typedef void (*bt_command_cb_t)(uint8_t cmd);

// NOTE: ESP32-S3 has BLE 5.0 only — no Classic Bluetooth / A2DP, so this is a
// BLE peripheral (pairable remote) rather than an audio sink.
bool bt_remote_enable(const char* device_name);
void bt_remote_disable(void);

bool bt_remote_is_enabled(void);
bool bt_remote_is_connected(void);

// Human readable state for the UI
const char* bt_remote_status_text(void);

// Advertised/paired device name
const char* bt_remote_name(void);

void bt_remote_set_command_cb(bt_command_cb_t cb);

// Publish "Title - Artist" so connected peers can display it
void bt_remote_publish_now_playing(const char* text);

#ifdef __cplusplus
}
#endif
