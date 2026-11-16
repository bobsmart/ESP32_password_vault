#include "audio_pipeline.h"
#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <driver/i2s_std.h>
#include <esp_log.h>

static const char* TAG = "AudioPipeline";

static i2s_chan_handle_t s_tx_chan = NULL;
static bool s_is_ready = false;
static uint8_t s_current_volume = 45; // Soft & pleasant default volume

// =============================================================================
// ES8311 Low-Level I2C Register Control
// =============================================================================
static bool es8311_write_reg(uint8_t reg, uint8_t val) {
    Wire.beginTransmission(AUDIO_I2C_ADDR);
    Wire.write(reg);
    Wire.write(val);
    uint8_t err = Wire.endTransmission();
    if (err != 0) {
        ESP_LOGE(TAG, "ES8311 write error reg 0x%02X -> err %d", reg, err);
        return false;
    }
    return true;
}

static uint8_t es8311_read_reg(uint8_t reg) {
    Wire.beginTransmission(AUDIO_I2C_ADDR);
    Wire.write(reg);
    Wire.endTransmission(false);
    Wire.requestFrom((uint8_t)AUDIO_I2C_ADDR, (uint8_t)1);
    if (Wire.available()) {
        return Wire.read();
    }
    return 0xFF;
}

static bool es8311_codec_init(void) {
    Wire.begin(AUDIO_I2C_SDA, AUDIO_I2C_SCL, AUDIO_I2C_FREQ);
    delay(20);

    // Test I2C presence
    Wire.beginTransmission(AUDIO_I2C_ADDR);
    if (Wire.endTransmission() != 0) {
        Serial.printf("[%s] ES8311 not detected at I2C address 0x%02X!\n", TAG, AUDIO_I2C_ADDR);
        return false;
    }

    uint8_t chip_id1 = es8311_read_reg(0xFD);
    uint8_t chip_id2 = es8311_read_reg(0xFE);
    Serial.printf("[%s] ES8311 detected at 0x%02X (Chip ID: 0x%02X%02X)\n", TAG, AUDIO_I2C_ADDR, chip_id1, chip_id2);

    // 1. Chip reset & power-on sequence
    es8311_write_reg(0x00, 0x1F); // Soft reset all registers
    delay(20);
    es8311_write_reg(0x00, 0x00); // Release reset
    es8311_write_reg(0x00, 0x80); // Power on command
    delay(10);

    // 2. Clock configuration
    es8311_write_reg(0x01, 0x3F); // Enable all internal clocks
    es8311_write_reg(0x02, 0x08); // Clock pre-divider
    es8311_write_reg(0x03, 0x10); // Normal DAC clock
    es8311_write_reg(0x04, 0x10); // Normal ADC clock
    es8311_write_reg(0x05, 0x00); // ADC clock div
    es8311_write_reg(0x06, 0x03); // DAC clock div
    es8311_write_reg(0x07, 0x00); // LRCK divider high
    es8311_write_reg(0x08, 0xFF); // LRCK divider low

    uint8_t v0 = es8311_read_reg(0x00);
    es8311_write_reg(0x00, v0 & 0xBF);

    // 3. Audio format (Standard Philips I2S, 16-bit)
    es8311_write_reg(0x09, 0x0C); // SDP In: 16-bit I2S
    es8311_write_reg(0x0A, 0x0C); // SDP Out: 16-bit I2S

    // 4. Analog & Power Management
    es8311_write_reg(0x0D, 0x01); // Power up analog bias
    es8311_write_reg(0x0E, 0x02); // Enable VMID
    es8311_write_reg(0x12, 0x00); // Power on DAC core (PDN_DAC = 0, reference enabled)
    es8311_write_reg(0x13, 0x10); // Enable output driver (HPSW = 1)
    es8311_write_reg(0x1C, 0x6A); // Charge pump / power config
    es8311_write_reg(0x37, 0x08); // Bypass equalizer
    es8311_write_reg(0x17, 0xA8); // Bias current
    es8311_write_reg(0x14, 0x1A); // Output driver bias voltage

    // 5. DAC Configuration (Full scale initial volume)
    es8311_write_reg(0x31, 0x00); // Unmute DAC
    es8311_write_reg(0x32, 0xFF); // 0xFF = Max volume

    ESP_LOGI(TAG, "ES8311 codec initialized successfully.");
    return true;
}

// =============================================================================
// Public API Implementation
// =============================================================================

bool audio_pipeline_init(uint32_t sample_rate) {
    if (s_is_ready) {
        return true;
    }

    ESP_LOGI(TAG, "Initializing Audio Pipeline at %lu Hz...", (unsigned long)sample_rate);

    // 1. Keep FM8002E amplifier muted during clock and codec setup
    audio_pipeline_set_mute(true);

    // 2. Initialize Codec over I2C
    if (!es8311_codec_init()) {
        ESP_LOGE(TAG, "Codec initialization failed!");
        return false;
    }

    // 3. Configure ESP32-S3 I2S Master Channel (ESP-IDF 5 driver)
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 240;
    chan_cfg.auto_clear = true;

    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx_chan, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to allocate I2S TX channel: 0x%X", err);
        return false;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = (gpio_num_t)AUDIO_PIN_MCLK,
            .bclk = (gpio_num_t)AUDIO_PIN_BCLK,
            .ws   = (gpio_num_t)AUDIO_PIN_WS,
            .dout = (gpio_num_t)AUDIO_PIN_DOUT,
            .din  = (gpio_num_t)AUDIO_PIN_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };

    err = i2s_channel_init_std_mode(s_tx_chan, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize I2S standard mode: 0x%X", err);
        return false;
    }

    err = i2s_channel_enable(s_tx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enable I2S channel: 0x%X", err);
        return false;
    }

    // 4. Set default volume (80%)
    audio_pipeline_set_volume(s_current_volume);

    // 5. Clocks and DAC are stabilized: unmute the FM8002E speaker amplifier
    delay(50);
    audio_pipeline_set_mute(false);

    s_is_ready = true;
    ESP_LOGI(TAG, "Audio pipeline ready!");
    return true;
}

void audio_pipeline_set_volume(uint8_t volume_pct) {
    if (volume_pct > 100) volume_pct = 100;
    s_current_volume = volume_pct;

    // ES8311 Reg 0x32 volume: 0..255 (0 = -95.5dB, 255 = +32dB boost)
    uint8_t reg_val = (uint8_t)((volume_pct * 255) / 100);
    es8311_write_reg(0x32, reg_val);
}

void audio_pipeline_set_mute(bool mute) {
    pinMode(AUDIO_PIN_AMP, OUTPUT);
    // FM8002E: Active LOW enable (LOW = sound ON, HIGH = sound MUTED)
    digitalWrite(AUDIO_PIN_AMP, mute ? HIGH : LOW);
}

size_t audio_pipeline_write(const void* src, size_t size_bytes, uint32_t timeout_ms) {
    if (!s_is_ready || !s_tx_chan || !src || size_bytes == 0) {
        return 0;
    }

    size_t bytes_written = 0;
    TickType_t ticks = (timeout_ms == 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    esp_err_t err = i2s_channel_write(s_tx_chan, src, size_bytes, &bytes_written, ticks);
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        ESP_LOGE(TAG, "I2S write error: 0x%X", err);
    }
    return bytes_written;
}

void audio_pipeline_play_tone(uint32_t freq_hz, uint32_t duration_ms) {
    if (!s_is_ready) return;

    const uint32_t sample_rate = 44100;
    const size_t num_samples = (sample_rate * duration_ms) / 1000;
    const size_t buf_samples = 256;
    int16_t buffer[buf_samples * 2]; // 16-bit Stereo (L, R)

    double phase = 0.0;
    double phase_inc = (2.0 * M_PI * freq_hz) / sample_rate;
    size_t samples_played = 0;

    while (samples_played < num_samples) {
        size_t chunk = (num_samples - samples_played > buf_samples) ? buf_samples : (num_samples - samples_played);
        for (size_t i = 0; i < chunk; i++) {
            // Gentle, non-piercing volume level (4000 peak amplitude)
            int16_t sample = (int16_t)(sin(phase) * 4000.0);
            buffer[i * 2]     = sample; // Left
            buffer[i * 2 + 1] = sample; // Right
            phase += phase_inc;
            if (phase >= 2.0 * M_PI) phase -= 2.0 * M_PI;
        }

        size_t bytes_to_write = chunk * 2 * sizeof(int16_t);
        audio_pipeline_write(buffer, bytes_to_write, 200);
        samples_played += chunk;
    }
}

void audio_pipeline_play_chime(uint32_t freq_hz, uint32_t duration_ms) {
    if (!s_is_ready) return;

    const uint32_t sample_rate = 44100;
    const size_t num_samples = (sample_rate * duration_ms) / 1000;
    const size_t buf_samples = 256;
    int16_t buffer[buf_samples * 2]; // 16-bit Stereo (L, R)

    double phase1 = 0.0;
    double phase_inc1 = (2.0 * M_PI * freq_hz) / sample_rate;

    // First bell overtone (octave + fifth shimmer)
    double phase2 = 0.0;
    double phase_inc2 = (2.0 * M_PI * (freq_hz * 2.76)) / sample_rate;

    // High sparkle shimmer
    double phase3 = 0.0;
    double phase_inc3 = (2.0 * M_PI * (freq_hz * 5.40)) / sample_rate;

    size_t samples_played = 0;

    while (samples_played < num_samples) {
        size_t chunk = (num_samples - samples_played > buf_samples) ? buf_samples : (num_samples - samples_played);

        for (size_t i = 0; i < chunk; i++) {
            size_t current_idx = samples_played + i;
            double progress = (double)current_idx / (double)num_samples;

            // Soft anti-click attack ramp over first 60 samples
            double attack = (current_idx < 60) ? ((double)current_idx / 60.0) : 1.0;

            // Exponential musical bell decay
            double decay = exp(-3.8 * progress);
            double envelope = attack * decay;

            // Harmonic combination for a delicate metallic music-box chime
            double wave = (sin(phase1) * 0.72) + (sin(phase2) * 0.22) + (sin(phase3) * 0.06);

            // Peak amplitude ~4800 (soft, delicate, non-jarring)
            int16_t sample = (int16_t)(wave * envelope * 4800.0);

            buffer[i * 2]     = sample; // Left
            buffer[i * 2 + 1] = sample; // Right

            phase1 += phase_inc1;
            if (phase1 >= 2.0 * M_PI) phase1 -= 2.0 * M_PI;

            phase2 += phase_inc2;
            if (phase2 >= 2.0 * M_PI) phase2 -= 2.0 * M_PI;

            phase3 += phase_inc3;
            if (phase3 >= 2.0 * M_PI) phase3 -= 2.0 * M_PI;
        }

        size_t bytes_to_write = chunk * 2 * sizeof(int16_t);
        audio_pipeline_write(buffer, bytes_to_write, 200);
        samples_played += chunk;
    }
}

void audio_pipeline_play_jingle(void) {
    if (!s_is_ready) return;

    // Ascending, sparkling 4-note fairy chime arpeggio:
    // E6 (1319 Hz) -> G6 (1568 Hz) -> B6 (1975 Hz) -> E7 (2637 Hz)
    audio_pipeline_play_chime(1319, 100);
    vTaskDelay(pdMS_TO_TICKS(15));

    audio_pipeline_play_chime(1568, 100);
    vTaskDelay(pdMS_TO_TICKS(15));

    audio_pipeline_play_chime(1975, 120);
    vTaskDelay(pdMS_TO_TICKS(20));

    audio_pipeline_play_chime(2637, 320); // Long, ringing bell decay
}

bool audio_pipeline_is_ready(void) {
    return s_is_ready;
}
