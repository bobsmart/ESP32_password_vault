#include "audio_player.h"
#include "audio_out_cyd.h"
#include "pin_config.h"

#include <Arduino.h>
#include "audio_source_http.h"
#include <AudioGeneratorMP3.h>
#include <math.h>
#include <driver/dac_oneshot.h>

static AudioFileSourceHttpAuth*   s_src = nullptr;
static char s_user[33] = {0};
static char s_pass[65] = {0};
static AudioGeneratorMP3*         s_mp3 = nullptr;
static AudioOutputCydDac          s_out;

static volatile bool s_busy = false;
static volatile bool s_stop_req = false;
static volatile bool s_play_req = false;
static char s_req_url[192] = {0};
static uint8_t s_vol = 60;
static char s_url[192] = {0};
static TaskHandle_t s_task = nullptr;
static ap_event_cb_t s_cb = nullptr;
static volatile bool s_tone_active = false;

// Some CYD revisions gate the SC8002B amp with a SHUTDOWN pin on GPIO4 (active
// low); on the plain 2432S028R that pin is the red LED leg, so LOW is harmless.
static void amp_enable(void) {
#if AUDIO_AMP_EN_PIN >= 0
    pinMode(AUDIO_AMP_EN_PIN, OUTPUT);
    digitalWrite(AUDIO_AMP_EN_PIN, AUDIO_AMP_EN_LEVEL);
#endif
}

static void audio_task(void* arg) {
    (void)arg;
    Serial.println("[AP] decoder task on core 0");

    for (;;) {
        // ---- new stream requested: the blocking HTTP open happens HERE, never
        //      in the LVGL task (that starves the idle task and resets the board)
        if (s_play_req) {
            s_play_req = false;

            if (s_mp3) { if (s_mp3->isRunning()) s_mp3->stop(); delete s_mp3; s_mp3 = nullptr; }
            if (s_src) { s_src->close(); delete s_src; s_src = nullptr; }
            s_out.stop();

            amp_enable();

            s_src = new AudioFileSourceHttpAuth(s_req_url, s_user, s_pass);
            if (!s_src || !s_src->isOpen()) {
                Serial.printf("[AP] cannot open stream: %s\n", s_req_url);
                if (s_src) { delete s_src; s_src = nullptr; }
                s_busy = false;
                if (s_cb) s_cb(2);
                continue;
            }

            s_mp3 = new AudioGeneratorMP3();
            s_out.setVolume(s_vol);

            if (!s_mp3 || !s_out.begin() || !s_mp3->begin(s_src, &s_out)) {
                Serial.println("[AP] decoder start failed");
                if (s_mp3) { delete s_mp3; s_mp3 = nullptr; }
                if (s_src) { s_src->close(); delete s_src; s_src = nullptr; }
                s_out.stop();
                s_busy = false;
                if (s_cb) s_cb(2);
                continue;
            }

            Serial.printf("[AP] playing %s\n", s_req_url);
            continue;
        }

        if (s_stop_req) {
            s_stop_req = false;
            s_busy = false;
            continue;
        }

        if (s_mp3 && s_mp3->isRunning()) {
            if (!s_mp3->loop()) {
                Serial.println("[AP] stream finished");
                s_mp3->stop();
                if (s_src) { s_src->close(); delete s_src; s_src = nullptr; }
                delete s_mp3; s_mp3 = nullptr;
                s_out.stop();
                s_busy = false;
                if (s_cb) s_cb(1);
            } else {
                vTaskDelay(1);
            }
        } else {
            s_busy = false;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

bool ap_init(void) {
    if (s_task) return true;

    amp_enable();

    BaseType_t ok = xTaskCreatePinnedToCore(
        audio_task, "mp3_task", 10240, NULL, 5, &s_task, 0 /* core 0 */);

    if (ok != pdPASS) {
        Serial.println("[AP] failed to create decoder task");
        return false;
    }

    s_out.setVolume(s_vol);
    Serial.println("[AP] ready");
    return true;
}

bool ap_play_url(const char* url) {
    if (!url || !s_task) return false;

    amp_enable();
    ap_stop();
    delay(20);

    strncpy(s_req_url, url, sizeof(s_req_url) - 1);
    s_req_url[sizeof(s_req_url) - 1] = '\0';

    s_busy = true;
    s_play_req = true;
    Serial.printf("[AP] queued %s\n", s_req_url);
    return true;
}

void ap_stop(void) {
    s_play_req = false;

    if (!s_busy) {
        // still make sure the DAC is not left enabled
        s_out.stop();
        return;
    }

    s_stop_req = true;

    uint32_t t0 = millis();
    while (s_busy && millis() - t0 < 1500) {
        delay(10);
    }

    if (s_mp3) {
        if (s_mp3->isRunning()) s_mp3->stop();
        delete s_mp3;
        s_mp3 = nullptr;
    }
    if (s_src) {
        s_src->close();
        delete s_src;
        s_src = nullptr;
    }
    s_out.stop();
    s_busy = false;
    s_stop_req = false;
    Serial.println("[AP] stopped");
}

bool ap_is_busy(void) {
    return s_busy;
}

void ap_set_auth(const char* user, const char* pass) {
    s_user[0] = '\0';
    s_pass[0] = '\0';
    if (user && user[0]) {
        strncpy(s_user, user, sizeof(s_user) - 1);
        strncpy(s_pass, pass ? pass : "", sizeof(s_pass) - 1);
    }
    Serial.printf("[AP] auth %s\n", s_user[0] ? "enabled" : "disabled");
}

// -----------------------------------------------------------------------------
// Test tone: bypasses HTTP and the MP3 decoder entirely
// -----------------------------------------------------------------------------
static void tone_task(void* arg) {
    uint32_t ms = (uint32_t)(uintptr_t)arg;

    amp_enable();

    AudioOutputCydDac out;
    out.setVolume(70);
    out.SetRate(44100);
    if (!out.begin()) {
        Serial.println("[TONE] DAC open failed");
        s_tone_active = false;
        vTaskDelete(nullptr);
        return;
    }

    const uint32_t rate  = 44100;
    const uint32_t total = (rate * ms) / 1000;
    int16_t frames[64];          // 32 stereo frames

    for (uint32_t i = 0; i < total; i += 32) {
        for (int k = 0; k < 32; k++) {
            float t = (float)(i + (uint32_t)k) / (float)rate;
            int16_t v = (int16_t)(sinf(6.2831853f * 1000.0f * t) * 14000.0f);
            frames[k * 2]     = v;
            frames[k * 2 + 1] = v;
        }
        out.ConsumeSamples(frames, 32);
    }

    out.stop();
    s_tone_active = false;
    Serial.printf("[TONE] %u ms written\n", (unsigned)ms);
    vTaskDelete(nullptr);
}

bool ap_test_tone(uint32_t ms) {
    if (s_busy || s_tone_active) {
        Serial.println("[TONE] busy, stopped the stream first");
        ap_stop();
        delay(50);
    }
    if (s_tone_active) return false;

    s_tone_active = true;
    if (xTaskCreatePinnedToCore(tone_task, "tone", 4096, (void*)(uintptr_t)ms, 4, nullptr, 0) != pdPASS) {
        Serial.println("[TONE] task create failed");
        s_tone_active = false;
        return false;
    }
    Serial.printf("[TONE] playing %u ms at 1 kHz, DAC channel 2\n", (unsigned)ms);
    return true;
}

// -----------------------------------------------------------------------------
// Click test: dac_oneshot (no DMA, no continuous mode) - isolates the analog path
// -----------------------------------------------------------------------------
static void click_task(void* arg) {
    uint32_t ms = (uint32_t)(uintptr_t)arg;

    amp_enable();
    ap_stop();                 // the continuous channel must be released first
    delay(60);

    dac_oneshot_config_t cfg = {};
    cfg.chan_id = DAC_CHAN_1;  // GPIO26

    dac_oneshot_handle_t h = nullptr;
    esp_err_t err = dac_oneshot_new_channel(&cfg, &h);
    if (err != ESP_OK) {
        Serial.printf("[CLICK] dac_oneshot_new_channel failed: %s\n", esp_err_to_name(err));
        s_tone_active = false;
        vTaskDelete(nullptr);
        return;
    }

    dac_oneshot_output_voltage(h, 128);
    delay(30);

    uint32_t t0 = millis();
    bool high = false;
    int edges = 0;
    while (millis() - t0 < ms) {
        dac_oneshot_output_voltage(h, high ? 255 : 0);
        high = !high;
        edges++;
        delay(120);            // ~4 Hz square: clearly audible clicks
    }

    dac_oneshot_output_voltage(h, 128);
    delay(20);
    dac_oneshot_del_channel(h);

    s_tone_active = false;
    Serial.printf("[CLICK] %d edges written over %u ms\n", edges, (unsigned)ms);
    vTaskDelete(nullptr);
}

bool ap_test_click(uint32_t ms) {
    if (s_tone_active) return false;
    s_tone_active = true;
    if (xTaskCreatePinnedToCore(click_task, "click", 4096, (void*)(uintptr_t)ms, 4, nullptr, 0) != pdPASS) {
        Serial.println("[CLICK] task create failed");
        s_tone_active = false;
        return false;
    }
    Serial.println("[CLICK] 4 Hz square via dac_oneshot on GPIO26");
    return true;
}

void ap_set_volume(uint8_t pct) {
    if (pct > 100) pct = 100;
    s_vol = pct;
    s_out.setVolume(pct);
}

uint8_t ap_get_volume(void) {
    return s_vol;
}

void ap_set_event_cb(ap_event_cb_t cb) {
    s_cb = cb;
}
