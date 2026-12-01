#pragma once

// =============================================================================
//  AudioOutput for the Cheap Yellow Display's internal DAC
//
//  The CYD has no I2S DAC chip: the speaker JST is driven by the ESP32's own
//  8-bit DAC on GPIO26 (DAC channel 1) through the onboard SC8002B amp.
//
//  Two rules matter on this board:
//    * enable ONLY DAC channel 1 — channel 0 is GPIO25, which is the touch
//      controller's SPI clock here, so enabling both breaks touch
//    * ESP8266Audio's own AudioOutputInternalDAC enables both, hence this class
//
//  Verified against the documented CYD finding: drive it as
//  DAC_CHANNEL_MASK_CH1 + 8-bit unsigned samples centred on 128.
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
        cfg.chan_mask = DAC_CHANNEL_MASK_CH1;   // GPIO26 only
        cfg.desc_num  = 6;
        cfg.buf_size  = 1024;
        cfg.freq_hz   = (uint32_t)(hertz > 0 ? hertz : 44100);
        cfg.offset    = 0;

        esp_err_t err = dac_continuous_new_channels(&cfg, &_handle);
        if (err != ESP_OK) {
            Serial.printf("[DAC] open failed: %s\n", esp_err_to_name(err));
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
        Serial.printf("[DAC] DAC channel 1 (GPIO26) at %u Hz\n",
                      (unsigned)(cfg.freq_hz));
        return true;
    }

    bool SetRate(int hz) override {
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
        esp_err_t err = dac_continuous_write(_handle, _buf, _fill, &written, 100);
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
};
