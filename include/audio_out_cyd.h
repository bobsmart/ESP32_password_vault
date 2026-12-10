#pragma once

// =============================================================================
//  AudioOutput for the Cheap Yellow Display's internal DAC
//
//  The CYD has no I2S DAC chip: the speaker JST is driven by the ESP32's own
//  8-bit DAC on GPIO26 (DAC channel 1) through the onboard SC8002B amp.
//
//  Channel mapping in ESP-IDF 5.x — the mask names are 0-indexed:
//      DAC_CHANNEL_MASK_CH0 = BIT(0) = GPIO25   <-- CYD TOUCH SPI CLOCK, never use
//      DAC_CHANNEL_MASK_CH1 = BIT(1) = GPIO26   <-- CYD speaker amp (SC8002B)
//  Driving CH0 hits the touch bus and produces no sound, so only CH1 is allowed.
//
//  ESP8266Audio's own AudioOutputInternalDAC enables both channels, hence this
//  class: 8-bit unsigned samples centred on 128, DAC channel 2 only.
// =============================================================================

#pragma once

#include <Arduino.h>
#include <AudioOutput.h>
#include <driver/dac_continuous.h>
#include <esp_err.h>

class AudioOutputCydDac : public AudioOutput {
public:
    bool begin() override {
        if (_handle) return true;

        dac_continuous_config_t cfg = {};
        cfg.chan_mask = DAC_CHANNEL_MASK_CH1;           // BIT(1) = GPIO26 = speaker amp
        cfg.desc_num  = 6;
        cfg.buf_size  = 1024;
        cfg.freq_hz   = (uint32_t)(hertz > 0 ? hertz : 44100);
        cfg.offset    = 0;
        // APLL first: PLL_D2 (the default) only supports >= 19.6 kHz on ESP32,
        // so a 22.05/16/8 kHz MP3 would fail to open the DAC and stay silent.
        cfg.clk_src = DAC_DIGI_CLK_SRC_APLL;

        esp_err_t err = dac_continuous_new_channels(&cfg, &_handle);
        if (err != ESP_OK) {
            Serial.printf("[DAC] APLL open failed (%s), retrying with PLL_D2\n",
                          esp_err_to_name(err));
            cfg.clk_src = DAC_DIGI_CLK_SRC_DEFAULT;
            err = dac_continuous_new_channels(&cfg, &_handle);
        }
        if (err != ESP_OK) {
            Serial.printf("[DAC] open failed at %u Hz: %s\n",
                          (unsigned)cfg.freq_hz, esp_err_to_name(err));
            _handle = nullptr;
            return false;
        }

        err = dac_continuous_enable(_handle);
        if (err != ESP_OK) {
            Serial.printf("[DAC] enable failed: %s\n", esp_err_to_name(err));
            dac_continuous_del_channels(_handle);
            _handle = nullptr;
            return false;
        }

        _fill = 0;
        _samples = 0;
        Serial.printf("[DAC] GPIO26 (CH1) open at %u Hz, clock %s, vol %u%%\n",
                      (unsigned)cfg.freq_hz,
                      (cfg.clk_src == DAC_DIGI_CLK_SRC_APLL) ? "APLL" : "PLL_D2",
                      (unsigned)_vol);
        return true;
    }

    bool SetRate(int hz) override {
        if (hz != hertz) Serial.printf("[DAC] decoder asked for %d Hz\n", hz);
        hertz = hz;
        // Rate changes require a reopen; the MP3 decoder sets this before begin()
        if (_handle) {
            stop();
            return begin();
        }
        return true;
    }

    bool ConsumeSample(int16_t sample[2]) override {
        return ConsumeSamples(sample, 1) == 1;
    }

    uint16_t ConsumeSamples(int16_t* samples, uint16_t count) override {
        if (!_handle) return 0;

        for (uint16_t i = 0; i < count; i++) {
            int16_t l = samples[i * 2];
            int16_t r = samples[i * 2 + 1];

            int32_t mono = (l + r) / 2;
            mono = (mono * gain()) / 100;   // volume 0..100

            // 16-bit signed -> 8-bit unsigned centred on 128
            int32_t v = (mono >> 8) + 128;
            if (v < 0)   v = 0;
            if (v > 255) v = 255;

            _buf[_fill++] = (uint8_t)v;

            if (_fill >= sizeof(_buf)) {
                if (!flushBuffer()) return i;
            }
        }

        // first decoded samples prove the decoder is actually producing audio
        if (_samples == 0 && count) {
            Serial.printf("[DAC] first samples flowing (vol %u%%)\n", (unsigned)_vol);
        }
        _samples += count;
        return count;
    }

    bool stop() override {
        if (!_handle) return true;
        flushBuffer();
        dac_continuous_disable(_handle);
        dac_continuous_del_channels(_handle);
        _handle = nullptr;
        return true;
    }

    /// Volume 0..100 applied while converting to the 8-bit DAC
    void setVolume(uint8_t pct) {
        if (pct > 100) pct = 100;
        _vol = pct;
    }

private:
    int32_t gain() const {
        return (int32_t)_vol;   // 0..100, applied as /100
    }

    bool flushBuffer() {
        if (!_handle || _fill == 0) return true;
        size_t written = 0;
        esp_err_t err = dac_continuous_write(_handle, _buf, _fill, &written, 200);
        _fill = 0;
        if (err != ESP_OK) {
            Serial.printf("[DAC] write failed: %s\n", esp_err_to_name(err));
            return false;
        }
        return true;
    }

    dac_continuous_handle_t _handle = nullptr;
    uint8_t _buf[512];
    size_t  _fill = 0;
    uint8_t _vol = 60;
    uint32_t _samples = 0;
};
