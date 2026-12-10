#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Streaming MP3 player: HTTP source -> MP3 decoder -> CYD internal DAC.
// Runs in its own FreeRTOS task on core 0 so LVGL keeps core 1.
typedef void (*ap_event_cb_t)(int event);   // 1 = finished, 2 = error

bool ap_init(void);

// Start streaming an absolute http:// URL (mp3)
bool ap_play_url(const char* url);

void ap_stop(void);        // stop + release the output
bool ap_is_busy(void);     // decoding / playing
// HTTP Basic auth credentials for the stream (empty user = no auth)
void ap_set_auth(const char* user, const char* pass);

void ap_set_volume(uint8_t pct);

// 1 kHz sine straight to the DAC - proves the output path without any decoding
bool ap_test_tone(uint32_t ms);

// Square-wave clicks through the DAC oneshot driver (independent of the DMA path)
bool ap_test_click(uint32_t ms);
uint8_t ap_get_volume(void);

void ap_set_event_cb(ap_event_cb_t cb);

#ifdef __cplusplus
}
#endif
