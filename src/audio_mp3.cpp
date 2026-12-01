#include "audio_mp3.h"
#include "audio_codec.h"
#include "pin_config.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <Audio.h>

static Audio s_audio;
static bool s_ready = false;
static bool s_playing = false;
static bool s_paused = false;
static uint8_t s_volume = 45;
static char s_current[128] = {0};
static mp3_finished_cb_t s_finished_cb = NULL;

bool mp3_player_init(void) {
    if (s_ready) return true;

    // Keep the amp muted until the decoder + codec are configured
    audio_codec_set_mute(true);

    if (!audio_codec_init()) {
        Serial.println("[MP3] Codec init failed - audio unavailable");
        return false;
    }

    // v4 API: setPinout(BCLK, LRC, DOUT, MCLK)
    s_audio.setPinout(AUDIO_PIN_BCLK, AUDIO_PIN_WS, AUDIO_PIN_DOUT, AUDIO_PIN_MCLK);
    s_audio.setVolume(s_volume);

    // Log decoder events (optional, low noise)
    Audio::audio_info_callback = [](Audio::msg_t m) {
        if (m.msg) Serial.printf("[MP3] %s", m.msg);
    };

    delay(50);
    audio_codec_set_mute(false);

    s_ready = true;
    Serial.println("[MP3] I2S MP3/AAC engine ready");
    return true;
}

void mp3_player_loop(void) {
    if (!s_ready) return;
    s_audio.loop();

    if (s_playing && !s_audio.isRunning()) {
        s_playing = false;
        s_paused = false;
        Serial.println("[MP3] Track finished");
        if (s_finished_cb) s_finished_cb();
    }
}

bool mp3_player_play(const char* path) {
    if (!s_ready || !path) return false;

    s_audio.stopSong();
    strncpy(s_current, path, sizeof(s_current) - 1);
    s_current[sizeof(s_current) - 1] = '\0';

    audio_codec_set_mute(false);

    if (!s_audio.connecttoFS(SD_MMC, path)) {
        Serial.printf("[MP3] Failed to open %s\n", path);
        s_playing = false;
        return false;
    }

    s_audio.setVolume(s_volume);
    s_playing = true;
    s_paused = false;
    Serial.printf("[MP3] Playing %s\n", path);
    return true;
}

void mp3_player_stop(void) {
    if (!s_ready) return;
    s_audio.stopSong();
    s_playing = false;
    s_paused = false;
    s_current[0] = '\0';
}

void mp3_player_pause_resume(void) {
    if (!s_ready || !s_playing) return;
    s_paused = !s_paused;
    s_audio.pauseResume();
    Serial.printf("[MP3] %s\n", s_paused ? "Paused" : "Resumed");
}

bool mp3_player_is_playing(void) {
    return s_playing;
}

bool mp3_player_is_paused(void) {
    return s_paused;
}

void mp3_player_set_volume(uint8_t pct) {
    if (pct > 100) pct = 100;
    s_volume = pct;
    if (s_ready) s_audio.setVolume(pct);
}

uint8_t mp3_player_get_volume(void) {
    return s_volume;
}

uint32_t mp3_player_duration_sec(void) {
    return s_ready ? s_audio.getAudioFileDuration() : 0;
}

uint32_t mp3_player_position_sec(void) {
    return s_ready ? s_audio.getAudioCurrentTime() : 0;
}

const char* mp3_player_current_path(void) {
    return s_current;
}

void mp3_player_on_finished(mp3_finished_cb_t cb) {
    s_finished_cb = cb;
}
