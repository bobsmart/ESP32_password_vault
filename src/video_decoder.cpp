#include "video_decoder.h"
#include "display_instance.h"
#include "ui/ui_player.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <FS.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#define JPEG_MAX_FRAME_SIZE (128 * 1024) // 128 KB frame buffer in PSRAM

static video_player_info_t s_info = {
    .current_file = "",
    .total_frames = 0,
    .current_frame = 0,
    .fps = 24,
    .duration_sec = 0,
    .current_sec = 0,
    .width = 480,
    .height = 320,
    .state = VIDEO_STATE_STOPPED
};

static TaskHandle_t s_decoder_task_handle = NULL;
static File s_video_file;
static SemaphoreHandle_t s_file_mutex = NULL;
static uint8_t* s_frame_buf = NULL;
static int s_draw_offset_x = 0;
static int s_draw_offset_y = 0;
static bool s_is_avi = false;
static volatile bool s_progress_dirty = false;
static int s_consecutive_failures = 0;

// Find next JPEG frame bounded by 0xFF,0xD8 (SOI) and 0xFF,0xD9 (EOI)
static int read_next_mjpeg_frame(File& file, uint8_t* buf, size_t max_size) {
    if (!file || !file.available()) {
        return -1;
    }

    // 1. Search for Start of Image (SOI: 0xFF, 0xD8)
    int prev = -1;
    while (file.available()) {
        int b = file.read();
        if (prev == 0xFF && b == 0xD8) {
            buf[0] = 0xFF;
            buf[1] = 0xD8;
            break;
        }
        prev = b;
    }

    if (!file.available()) {
        return -1;
    }

    // 2. Read until End of Image (EOI: 0xFF, 0xD9)
    size_t index = 2;
    prev = -1;
    while (file.available() && index < max_size) {
        int b = file.read();
        buf[index++] = (uint8_t)b;
        if (prev == 0xFF && b == 0xD9) {
            return (int)index; // Found complete frame!
        }
        prev = b;
    }

    return (int)index;
}

// Parse next chunk in an AVI (MJPEG) file
static int read_next_avi_frame(File& file, uint8_t* buf, size_t max_size) {
    while (file.available() >= 8) {
        char chunk_id[5] = {0};
        file.read((uint8_t*)chunk_id, 4);

        uint32_t chunk_size = 0;
        file.read((uint8_t*)&chunk_size, 4);

        // Word alignment padding in AVI
        uint32_t padded_size = (chunk_size + 1) & ~1;

        if (strncmp(chunk_id, "00dc", 4) == 0 || strncmp(chunk_id, "00db", 4) == 0) {
            // Compressed JPEG Video Chunk!
            if (chunk_size > max_size) {
                file.seek(file.position() + padded_size);
                continue;
            }
            int read_bytes = file.read(buf, chunk_size);
            if (padded_size > chunk_size) {
                file.read(); // skip padding byte
            }
            return read_bytes;
        } else {
            // Skip non-video chunks (e.g. headers, audio or indexes)
            file.seek(file.position() + padded_size);
        }
    }
    return -1;
}

static void video_decoder_task(void* param) {
    Serial.println("[VIDEO] Decoder task running on Core 0");

    while (true) {
        if (s_info.state == VIDEO_STATE_PLAYING && s_video_file) {
            int64_t t_start = esp_timer_get_time();
            int frame_len = -1;

            // Guard the File handle: the UI task may close/reopen it concurrently
            if (xSemaphoreTake(s_file_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }

            if (s_info.state == VIDEO_STATE_PLAYING && s_video_file) {
                if (s_is_avi) {
                    frame_len = read_next_avi_frame(s_video_file, s_frame_buf, JPEG_MAX_FRAME_SIZE);
                } else {
                    frame_len = read_next_mjpeg_frame(s_video_file, s_frame_buf, JPEG_MAX_FRAME_SIZE);
                }
            }

            xSemaphoreGive(s_file_mutex);

            if (frame_len > 0) {
                // Decode & render directly via LovyanGFX's hardware SPI DMA pipeline
                bool ok = get_display().drawJpg(s_frame_buf, frame_len, s_draw_offset_x, s_draw_offset_y);
                if (ok) {
                    s_consecutive_failures = 0;
                    s_info.current_frame++;
                    if (s_info.fps > 0) {
                        s_info.current_sec = s_info.current_frame / s_info.fps;
                    }

                    // NEVER touch LVGL from this task — just flag the UI task
                    // (LVGL calls from a second task corrupt its heap and reboot)
                    if (s_info.current_frame % 15 == 0) {
                        s_progress_dirty = true;
                    }
                }

                // Precision Frame Rate Sync
                int64_t t_decode = esp_timer_get_time() - t_start;
                int64_t target_frame_us = 1000000 / (s_info.fps > 0 ? s_info.fps : 24);
                int64_t delay_us = target_frame_us - t_decode;

                if (delay_us > 1000) {
                    vTaskDelay(pdMS_TO_TICKS(delay_us / 1000));
                } else {
                    vTaskDelay(pdMS_TO_TICKS(1)); // Yield
                }
            } else {
                // Decode/parse failed — guard against looping forever on a bad file
                if (++s_consecutive_failures > 200) {
                    Serial.println("[VIDEO] Too many consecutive bad frames — stopping.");
                    s_info.state = VIDEO_STATE_ERROR;
                    s_consecutive_failures = 0;
                    continue;
                }

                // End of stream: rewind under the file mutex
                if (xSemaphoreTake(s_file_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    if (s_video_file) s_video_file.seek(0);
                    s_info.current_frame = 0;
                    s_info.current_sec = 0;
                    s_progress_dirty = true;
                    xSemaphoreGive(s_file_mutex);
                }
                Serial.println("[VIDEO] End of video stream reached — restarting.");
                vTaskDelay(pdMS_TO_TICKS(200));
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

bool video_player_init(void) {
    if (s_decoder_task_handle != NULL) {
        return true;
    }

    // Allocate frame buffer in PSRAM
    s_frame_buf = (uint8_t*)heap_caps_malloc(JPEG_MAX_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!s_frame_buf) {
        Serial.println("[VIDEO] Fallback: Allocating frame buffer in internal RAM...");
        s_frame_buf = (uint8_t*)heap_caps_malloc(JPEG_MAX_FRAME_SIZE, MALLOC_CAP_DEFAULT);
    }

    if (!s_frame_buf) {
        Serial.println("[VIDEO] ERROR: Insufficient memory for video frame buffer!");
        return false;
    }

    // Viewport centering (viewport is centered vertically between header and footer)
    s_draw_offset_x = 0;
    s_draw_offset_y = 38;

    if (s_file_mutex == NULL) {
        s_file_mutex = xSemaphoreCreateMutex();
        if (s_file_mutex == NULL) {
            Serial.println("[VIDEO] ERROR: Failed to create file mutex!");
            return false;
        }
    }

    // Spawn decoder task pinned to Core 0 so LVGL/touch stays smooth on Core 1
    BaseType_t res = xTaskCreatePinnedToCore(
        video_decoder_task,
        "vid_dec_task",
        16384,   // drawJpg needs generous stack
        NULL,
        5,
        &s_decoder_task_handle,
        0 // Core 0
    );

    return (res == pdPASS);
}

bool video_player_open(const char* file_path) {
    if (!file_path) return false;

    video_player_stop();

    Serial.printf("[VIDEO] Opening file: %s\n", file_path);

    xSemaphoreTake(s_file_mutex, portMAX_DELAY);
    s_video_file = SD_MMC.open(file_path);
    bool opened = (bool)s_video_file;
    xSemaphoreGive(s_file_mutex);

    if (!opened) {
        Serial.printf("[VIDEO] ERROR: Failed to open %s\n", file_path);
        s_info.state = VIDEO_STATE_ERROR;
        return false;
    }

    strncpy(s_info.current_file, file_path, sizeof(s_info.current_file) - 1);
    s_info.current_file[sizeof(s_info.current_file) - 1] = '\0';
    s_info.current_frame = 0;
    s_info.current_sec = 0;
    s_info.fps = 24; // Default target

    // Detect format
    const char* dot = strrchr(file_path, '.');
    s_is_avi = (dot && strcasecmp(dot, ".avi") == 0);

    // Approximate duration from file size (assuming ~80KB/sec for 320x240 @ 20fps)
    size_t fsize = s_video_file.size();
    s_info.duration_sec = (fsize > 0) ? (fsize / (90 * 1024)) : 60;
    if (s_info.duration_sec == 0) s_info.duration_sec = 1;

    // Extract filename leaf for UI title
    const char* leaf = strrchr(file_path, '/');
    ui_set_title(leaf ? leaf + 1 : file_path);
    ui_set_progress(0, s_info.duration_sec);
    ui_set_status("Loaded");

    s_info.state = VIDEO_STATE_PAUSED;
    Serial.printf("[VIDEO] File opened (%u KB, ~%u sec duration)\n",
                  (unsigned)(fsize / 1024), (unsigned)s_info.duration_sec);

    return true;
}

void video_player_play(void) {
    if (s_video_file) {
        s_info.state = VIDEO_STATE_PLAYING;
        ui_set_playback_state(true);
        ui_set_status("Playing");
        Serial.println("[VIDEO] Playback started");
    }
}

void video_player_pause(void) {
    if (s_video_file) {
        s_info.state = VIDEO_STATE_PAUSED;
        ui_set_playback_state(false);
        ui_set_status("Paused");
        Serial.println("[VIDEO] Playback paused");
    }
}

void video_player_toggle_play_pause(void) {
    if (s_info.state == VIDEO_STATE_PLAYING) {
        video_player_pause();
    } else {
        video_player_play();
    }
}

void video_player_stop(void) {
    s_info.state = VIDEO_STATE_STOPPED;

    // Wait for the decoder task to release the File handle before closing it
    if (s_file_mutex == NULL || xSemaphoreTake(s_file_mutex, pdMS_TO_TICKS(300)) == pdTRUE) {
        if (s_video_file) {
            s_video_file.close();
        }
        if (s_file_mutex) {
            xSemaphoreGive(s_file_mutex);
        }
    }

    s_info.current_frame = 0;
    s_info.current_sec = 0;
    ui_set_playback_state(false);
    ui_set_status("Stopped");
    ui_set_progress(0, s_info.duration_sec);
    Serial.println("[VIDEO] Playback stopped");
}

void video_player_seek(uint32_t target_sec) {
    if (s_info.duration_sec == 0) return;
    if (s_file_mutex == NULL || xSemaphoreTake(s_file_mutex, pdMS_TO_TICKS(200)) != pdTRUE) return;

    if (s_video_file) {
        size_t fsize = s_video_file.size();
        size_t target_offset = ((uint64_t)target_sec * fsize) / s_info.duration_sec;
        s_video_file.seek(target_offset);

        s_info.current_sec = target_sec;
        s_info.current_frame = target_sec * s_info.fps;
        ui_set_progress(s_info.current_sec, s_info.duration_sec);
        Serial.printf("[VIDEO] Seek to %u sec (byte offset %u)\n",
                      (unsigned)target_sec, (unsigned)target_offset);
    }

    xSemaphoreGive(s_file_mutex);
}

const video_player_info_t* video_player_get_info(void) {
    return &s_info;
}

bool video_player_is_playing(void) {
    return (s_info.state == VIDEO_STATE_PLAYING);
}

// Called from the Arduino loop task (owner of LVGL) only.
void video_player_ui_sync(void) {
    if (!s_progress_dirty) {
        return;
    }
    s_progress_dirty = false;
    ui_set_progress(s_info.current_sec, s_info.duration_sec);
}
