#include <Arduino.h>
#include <esp_heap_caps.h>
#include "pin_config.h"
#include "LGFX_ESP32S3_ST7796.hpp"
#include <lvgl.h>
#include "ui/ui_player.h"
#include "audio_pipeline.h"
#include "display_instance.h"
#include "sd_card_manager.h"
#include "video_decoder.h"

// Display driver instance
static LGFX_ESP32S3_ST7796 tft;

LGFX_ESP32S3_ST7796& get_display(void) {
    return tft;
}

// LVGL buffer configuration
// 480x40 pixels for double buffering in internal SRAM for maximum DMA speed
#define LV_BUF_PIXELS (480 * 40)
static lv_disp_draw_buf_t draw_buf;
static lv_color_t* buf1 = nullptr;
static lv_color_t* buf2 = nullptr;

// LVGL Display Flush Callback
static void my_disp_flush(lv_disp_drv_t* disp_drv, const lv_area_t* area, lv_color_t* color_p) {
    uint32_t w = (area->x2 - area->x1 + 1);
    uint32_t h = (area->y2 - area->y1 + 1);

    tft.startWrite();
    tft.setAddrWindow(area->x1, area->y1, w, h);
    tft.writePixels((uint16_t*)&color_p->full, w * h, true);
    tft.endWrite();

    lv_disp_flush_ready(disp_drv);
}

// LVGL Touch Input Read Callback
static void my_touch_read(lv_indev_drv_t* indev_drv, lv_indev_data_t* data) {
    uint16_t touchX, touchY;
    bool touched = tft.getTouch(&touchX, &touchY);

    if (touched) {
        data->state = LV_INDEV_STATE_PR;
        data->point.x = touchX;
        data->point.y = touchY;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
}

// Media player callbacks connected to the video decoder & audio engine
static void on_play_pause(bool play) {
    Serial.printf("[UI] Play/Pause requested: %s\n", play ? "PLAY" : "PAUSE");
    audio_pipeline_play_tone(play ? 880 : 440, 60);
    video_player_toggle_play_pause();

    // Hide the inline browser while frames are on screen
    const video_player_info_t* info = video_player_get_info();
    ui_show_file_list(!(info && info->state == VIDEO_STATE_PLAYING));
}

static void on_seek(uint32_t target_sec) {
    Serial.printf("[UI] Seek requested to %u seconds\n", (unsigned)target_sec);
    video_player_seek(target_sec);
}

static void on_volume(uint8_t vol) {
    Serial.printf("[UI] Volume changed to %u%%\n", vol);
    audio_pipeline_set_volume(vol);
}

static void on_file_open(void) {
    Serial.println("[UI] File browser opened");
}

static void on_file_selected(const char* full_path, const char* filename) {
    Serial.printf("[UI] Selected media file: %s (%s)\n", filename, full_path);
    if (video_player_open(full_path)) {
        video_player_play();
        ui_show_file_list(false);
    }
}

void setup() {
    Serial.begin(115200);
    delay(500);

    Serial.println("\n==============================================");
    Serial.println("  ESP32-S3 4.0\" Video Player UI Starting...   ");
    Serial.println("==============================================");

    // 1. Mute audio amplifier initially (FM8002E: HIGH = Mute, LOW = Enable)
    pinMode(AUDIO_PIN_AMP, OUTPUT);
    digitalWrite(AUDIO_PIN_AMP, HIGH);

    // 2. Hardware Memory Diagnostics
    Serial.printf("[SYS] CPU Freq: %lu MHz\n", (unsigned long)getCpuFrequencyMhz());
    Serial.printf("[SYS] Internal Heap: %u KB free\n", (unsigned)(ESP.getFreeHeap() / 1024));
    if (psramInit()) {
        Serial.printf("[SYS] Octal PSRAM: Initialized! %u KB total, %u KB free\n",
                      (unsigned)(ESP.getPsramSize() / 1024),
                      (unsigned)(ESP.getFreePsram() / 1024));
    } else {
        Serial.println("[SYS] WARNING: PSRAM initialization failed or not enabled!");
    }

    // 3. Initialize Display & Touch
    tft.init();
    tft.setRotation(1); // Landscape mode (480 x 320)
    tft.setBrightness(200); // 0-255 Backlight
    tft.fillScreen(TFT_BLACK);
    Serial.printf("[TFT] ST7796 Display initialized (%ldx%ld)\n", (long)tft.width(), (long)tft.height());

    // 4. Initialize LVGL
    lv_init();

    // Allocate DMA-capable draw buffers
    buf1 = (lv_color_t*)heap_caps_malloc(LV_BUF_PIXELS * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    buf2 = (lv_color_t*)heap_caps_malloc(LV_BUF_PIXELS * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);

    if (!buf1) {
        Serial.println("[LVGL] Fallback: Allocating buffer in PSRAM...");
        buf1 = (lv_color_t*)heap_caps_malloc(LV_BUF_PIXELS * sizeof(lv_color_t), MALLOC_CAP_SPIRAM);
    }

    lv_disp_draw_buf_init(&draw_buf, buf1, buf2, LV_BUF_PIXELS);

    // Register Display Driver
    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = tft.width();
    disp_drv.ver_res = tft.height();
    disp_drv.flush_cb = my_disp_flush;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);

    // Register Touch Driver
    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = my_touch_read;
    lv_indev_drv_register(&indev_drv);

    Serial.println("[LVGL] Drivers registered successfully.");

    // 5. Construct Video Player UI
    ui_init();
    ui_register_callbacks(on_play_pause, on_seek, on_volume, on_file_open);
    ui_set_file_select_callback(on_file_selected);
    ui_set_title("No Video Selected");
    ui_set_progress(0, 0);

    // 6. Initialize MicroSD Storage (4-bit SDIO Mode)
    if (sd_card_init()) {
        ui_set_status(LV_SYMBOL_SD_CARD " SD Ready");
    } else {
        ui_set_status(LV_SYMBOL_WARNING " No SD");
    }

    // 6b. Populate the inline media browser in the main viewport
    ui_refresh_file_list();
    ui_show_file_list(true);

    // 7. Initialize I2S Audio Pipeline & ES8311 Codec
    if (audio_pipeline_init(44100)) {
        Serial.println("[AUDIO] Pipeline active: ES8311 codec + FM8002E amplifier unmuted!");
        // Play soft, sparkling music-box welcome jingle
        audio_pipeline_play_jingle();
    } else {
        Serial.println("[AUDIO] ERROR: Failed to initialize audio pipeline!");
    }

    // 8. Initialize MJPEG Video Player Engine (starts idle — user picks a file from the list)
    if (video_player_init()) {
        Serial.println("[VIDEO] Engine initialized & background decoder task active!");
    } else {
        Serial.println("[VIDEO] ERROR: Failed to initialize video player engine!");
    }

    Serial.println("[UI] Video player interface ready!");
}

void loop() {
    lv_timer_handler();
    video_player_ui_sync();   // marshals decoder-task progress into LVGL (UI thread only)

    // Keep the inline browser visible whenever we are not actively playing
    static video_playback_state_t s_last_state = VIDEO_STATE_STOPPED;
    const video_player_info_t* info = video_player_get_info();
    if (info && info->state != s_last_state) {
        s_last_state = info->state;
        ui_show_file_list(info->state != VIDEO_STATE_PLAYING);
        if (info->state == VIDEO_STATE_STOPPED || info->state == VIDEO_STATE_ERROR) {
            ui_refresh_file_list();
        }
    }

    delay(5);
}
