#include "audio_player.h"
#include "audio_out_cyd.h"

#include <Arduino.h>
#include "audio_source_http.h"
#include <AudioGeneratorMP3.h>

static AudioFileSourceHttpAuth*   s_src = nullptr;
static char s_user[33] = {0};
static char s_pass[65] = {0};
static AudioGeneratorMP3*         s_mp3 = nullptr;
static AudioOutputCydDac          s_out;

static volatile bool s_busy = false;
static volatile bool s_stop_req = false;
static uint8_t s_vol = 60;
static char s_url[192] = {0};
static TaskHandle_t s_task = nullptr;
static ap_event_cb_t s_cb = nullptr;

static void audio_task(void* arg) {
    (void)arg;
    Serial.println("[AP] decoder task on core 0");

    for (;;) {
        if (!s_busy) {
            vTaskDelay(pdMS_TO_TICKS(50));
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
                // let the IDLE task run; the decoder paces itself
                vTaskDelay(1);
            }
        } else {
            s_busy = false;
        }
    }
}

bool ap_init(void) {
    if (s_task) return true;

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

    ap_stop();
    delay(30);

    strncpy(s_url, url, sizeof(s_url) - 1);
    s_url[sizeof(s_url) - 1] = '\0';

    s_src = new AudioFileSourceHttpAuth(s_url, s_user, s_pass);
    if (!s_src) return false;

    s_mp3 = new AudioGeneratorMP3();
    if (!s_mp3) {
        delete s_src; s_src = nullptr;
        return false;
    }

    s_out.setVolume(s_vol);
    if (!s_out.begin()) {
        Serial.println("[AP] DAC output failed to start");
        delete s_mp3; s_mp3 = nullptr;
        delete s_src; s_src = nullptr;
        if (s_cb) s_cb(2);
        return false;
    }

    if (!s_mp3->begin(s_src, &s_out)) {
        Serial.printf("[AP] cannot open stream: %s\n", s_url);
        s_out.stop();
        delete s_mp3; s_mp3 = nullptr;
        delete s_src; s_src = nullptr;
        if (s_cb) s_cb(2);
        return false;
    }

    Serial.printf("[AP] streaming %s\n", s_url);
    s_busy = true;
    return true;
}

void ap_stop(void) {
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
