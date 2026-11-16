#include <Arduino.h>
#include <esp_heap_caps.h>
#include <lvgl.h>

#include "pin_config.h"
#include "LGFX_ESP32S3_ST7796.hpp"
#include "display_instance.h"
#include "sd_card_manager.h"
#include "media_library.h"
#include "audio_mp3.h"
#include "audio_codec.h"
#include "bt_remote.h"
#include "ui/ui_player.h"

// =============================================================================
// Display
// =============================================================================
static LGFX_ESP32S3_ST7796 tft;

LGFX_ESP32S3_ST7796& get_display(void) {
    return tft;
}

#define LV_BUF_PIXELS (480 * 40)
static lv_disp_draw_buf_t s_draw_buf;
static lv_color_t* s_buf1 = nullptr;
static lv_color_t* s_buf2 = nullptr;

static void disp_flush_cb(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* color_p) {
    uint32_t w = (area->x2 - area->x1 + 1);
    uint32_t h = (area->y2 - area->y1 + 1);

    tft.startWrite();
    tft.setAddrWindow(area->x1, area->y1, w, h);
    tft.writePixels((uint16_t*)&color_p->full, w * h, true);
    tft.endWrite();

    lv_disp_flush_ready(drv);
}

static void touch_read_cb(lv_indev_drv_t* drv, lv_indev_data_t* data) {
    (void)drv;
    uint16_t x, y;
    if (tft.getTouch(&x, &y)) {
        data->state = LV_INDEV_STATE_PR;
        data->point.x = x;
        data->point.y = y;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
}

// =============================================================================
// Playback state
// =============================================================================
static int s_current_lib = -1;

static int playlist_pos_of(int lib_index) {
    for (int i = 0; i < playlist_count(); i++) {
        if (playlist_at(i) == lib_index) return i;
    }
    return -1;
}

static void start_track(int lib_index) {
    const track_t* t = media_library_track(lib_index);
    if (!t) return;

    if (mp3_player_play(t->path)) {
        s_current_lib = lib_index;
        ui_set_now_playing(t->title, t->artist, true, false);
        ui_toast("Playing");

        // Mirror state to paired BLE peers
        char now[80];
        snprintf(now, sizeof(now), "%s - %s", t->title, t->artist);
        bt_remote_publish_now_playing(now);
    } else {
        ui_toast("Cannot open track");
    }
}

static void play_next(int direction) {
    int total = playlist_count();

    if (total > 0) {
        int pos = (s_current_lib >= 0) ? playlist_pos_of(s_current_lib) : -1;
        pos = (pos < 0) ? 0 : pos + direction;
        if (pos < 0) pos = total - 1;
        if (pos >= total) pos = 0;
        start_track(playlist_at(pos));
        return;
    }

    // No playlist: walk the library in order
    int n = media_library_count();
    if (n == 0) return;
    int idx = (s_current_lib < 0) ? 0 : (s_current_lib + direction + n) % n;
    start_track(idx);
}

// =============================================================================
// UI callbacks
// =============================================================================
static void cb_play_track(int lib_index) {
    start_track(lib_index);
}

static void cb_add_track(int lib_index) {
    if (playlist_append(lib_index)) {
        ui_refresh_music();
    }
}

static void cb_add_folder(const char* dir) {
    if (playlist_append_folder(dir) > 0) {
        ui_refresh_music();
    }
}

static void cb_transport(int action) {
    if (action == UI_ACTION_PLAY_PAUSE) {
        if (!mp3_player_is_playing()) {
            if (s_current_lib >= 0) {
                start_track(s_current_lib);
            } else {
                int n = playlist_count();
                if (n > 0) start_track(playlist_at(0));
                else if (media_library_count() > 0) start_track(0);
            }
        } else {
            mp3_player_pause_resume();
            const track_t* t = media_library_track(s_current_lib);
            ui_set_now_playing(t ? t->title : "",
                               t ? t->artist : "",
                               mp3_player_is_playing(),
                               mp3_player_is_paused());
        }
    } else if (action == UI_ACTION_NEXT) {
        play_next(+1);
    } else if (action == UI_ACTION_PREV) {
        play_next(-1);
    }
}

static void cb_volume(uint8_t pct) {
    mp3_player_set_volume(pct);
    ui_sync_volume(pct);
}

static void cb_brightness(uint8_t pct) {
    tft.setBrightness((uint8_t)((pct * 255) / 100));
}

static void cb_rescan(void) {
    media_library_scan();
}

// ---------------------------------------------------------------------------
// Bluetooth (BLE remote)
// ---------------------------------------------------------------------------
static bool s_bt_wanted = false;

static void cb_bt_set_enabled(bool on) {
    s_bt_wanted = on;
    if (on) {
        if (!bt_remote_enable("ESP32-Media")) {
            Serial.println("[BLE] enable failed");
            ui_toast("Bluetooth failed");
            s_bt_wanted = false;
        } else {
            ui_toast("BLE pairing active");
        }
    } else {
        bt_remote_disable();
        ui_toast("Bluetooth off");
    }
}

static const char* cb_bt_status(void) {
    return bt_remote_status_text();
}

static void on_ble_command(uint8_t cmd) {
    switch (cmd) {
        case BT_CMD_PLAY_PAUSE: cb_transport(UI_ACTION_PLAY_PAUSE); break;
        case BT_CMD_NEXT:       cb_transport(UI_ACTION_NEXT); break;
        case BT_CMD_PREV:       cb_transport(UI_ACTION_PREV); break;
        case BT_CMD_VOL_UP: {
            uint8_t v = mp3_player_get_volume();
            v = (v > 90) ? 100 : (uint8_t)(v + 10);
            cb_volume(v);
            break;
        }
        case BT_CMD_VOL_DOWN: {
            uint8_t v = mp3_player_get_volume();
            v = (v < 10) ? 0 : (uint8_t)(v - 10);
            cb_volume(v);
            break;
        }
        default: break;
    }
}

static void on_track_finished(void) {
    play_next(+1);
}

// =============================================================================
// Setup / Loop
// =============================================================================
void setup() {
    Serial.begin(115200);
    delay(400);

    Serial.println("\n================================================");
    Serial.println("  ESP32-S3 Media Player (Music / Images / Settings)");
    Serial.println("================================================");

    // Audio amp muted until decoder is ready
    audio_codec_set_mute(true);

    Serial.printf("[SYS] CPU %lu MHz | Heap %u KB | PSRAM %u KB\n",
                  (unsigned long)getCpuFrequencyMhz(),
                  (unsigned)(ESP.getFreeHeap() / 1024),
                  (unsigned)(ESP.getFreePsram() / 1024));

    // Display
    tft.init();
    tft.setRotation(1);
    tft.setBrightness(200);
    tft.fillScreen(TFT_BLACK);
    Serial.printf("[TFT] ST7796 %ldx%ld\n", (long)tft.width(), (long)tft.height());

    // LVGL
    lv_init();
    s_buf1 = (lv_color_t*)heap_caps_malloc(LV_BUF_PIXELS * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_buf2 = (lv_color_t*)heap_caps_malloc(LV_BUF_PIXELS * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    lv_disp_draw_buf_init(&s_draw_buf, s_buf1, s_buf2, LV_BUF_PIXELS);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = tft.width();
    disp_drv.ver_res = tft.height();
    disp_drv.flush_cb = disp_flush_cb;
    disp_drv.draw_buf = &s_draw_buf;
    lv_disp_drv_register(&disp_drv);

    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = touch_read_cb;
    lv_indev_drv_register(&indev_drv);

    // Storage + library
    if (sd_card_init()) {
        Serial.println("[SD] Mounted");
    } else {
        Serial.println("[SD] No card");
    }

    media_library_init();
    media_library_scan();

    // Audio decoder
    if (mp3_player_init()) {
        mp3_player_set_volume(45);
        mp3_player_on_finished(on_track_finished);
    } else {
        Serial.println("[MP3] Audio unavailable");
    }

    // UI
    ui_callbacks_t cb = {
        .play_track = cb_play_track,
        .add_track = cb_add_track,
        .add_folder = cb_add_folder,
        .transport = cb_transport,
        .volume = cb_volume,
        .brightness = cb_brightness,
        .rescan = cb_rescan,
        .bt_set_enabled = cb_bt_set_enabled,
        .bt_status = cb_bt_status,
    };
    ui_init();
    ui_set_callbacks(&cb);
    ui_sync_volume(mp3_player_get_volume());
    ui_refresh_music();
    ui_refresh_bt();

    // BLE remote command routing
    bt_remote_set_command_cb(on_ble_command);

    Serial.println("[UI] Ready");
}

void loop() {
    lv_timer_handler();
    mp3_player_loop();

    static uint32_t last_ui = 0;
    if (millis() - last_ui > 500) {
        last_ui = millis();
        if (mp3_player_is_playing()) {
            ui_update_progress();
        }
        ui_refresh_bt();
    }

    delay(3);
}
