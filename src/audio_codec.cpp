#include "audio_codec.h"
#include <Arduino.h>
#include <Wire.h>

static bool s_ready = false;

static bool wr(uint8_t reg, uint8_t val) {
    Wire.beginTransmission(AUDIO_I2C_ADDR);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
}

static uint8_t rd(uint8_t reg) {
    Wire.beginTransmission(AUDIO_I2C_ADDR);
    Wire.write(reg);
    Wire.endTransmission(false);
    Wire.requestFrom((uint8_t)AUDIO_I2C_ADDR, (uint8_t)1);
    return Wire.available() ? (uint8_t)Wire.read() : 0xFF;
}

bool audio_codec_init(void) {
    if (s_ready) return true;

    Wire.begin(AUDIO_I2C_SDA, AUDIO_I2C_SCL, AUDIO_I2C_FREQ);
    delay(20);

    Wire.beginTransmission(AUDIO_I2C_ADDR);
    if (Wire.endTransmission() != 0) {
        Serial.printf("[CODEC] ES8311 not found at 0x%02X\n", AUDIO_I2C_ADDR);
        return false;
    }

    Serial.printf("[CODEC] ES8311 at 0x%02X (ID 0x%02X%02X)\n",
                  AUDIO_I2C_ADDR, rd(0xFD), rd(0xFE));

    // Reset + power on
    wr(0x00, 0x1F); delay(20);
    wr(0x00, 0x00);
    wr(0x00, 0x80);

    // Clocks
    wr(0x01, 0x3F);
    wr(0x02, 0x08);
    wr(0x03, 0x10);
    wr(0x04, 0x10);
    wr(0x05, 0x00);
    wr(0x06, 0x03);
    wr(0x07, 0x00);
    wr(0x08, 0xFF);

    uint8_t v0 = rd(0x00);
    wr(0x00, v0 & 0xBF);

    // 16-bit I2S in/out
    wr(0x09, 0x0C);
    wr(0x0A, 0x0C);

    // Analog power / DAC
    wr(0x0D, 0x01);
    wr(0x0E, 0x02);
    wr(0x12, 0x00);
    wr(0x13, 0x10);
    wr(0x1C, 0x6A);
    wr(0x37, 0x08);
    wr(0x17, 0xA8);
    wr(0x14, 0x1A);

    wr(0x31, 0x00);   // unmute DAC
    wr(0x32, 0xBF);   // unity gain; software volume lives in the decoder

    s_ready = true;
    Serial.println("[CODEC] ES8311 ready");
    return true;
}

void audio_codec_set_volume(uint8_t volume_pct) {
    if (volume_pct > 100) volume_pct = 100;
    // 0xBF = 0 dB unity gain; keep digital gain fixed, scale in software
    wr(0x32, 0xBF);
    (void)volume_pct;
}

void audio_codec_set_mute(bool mute) {
    pinMode(AUDIO_PIN_AMP, OUTPUT);
    digitalWrite(AUDIO_PIN_AMP, mute ? HIGH : LOW);
}

bool audio_codec_is_ready(void) {
    return s_ready;
}
