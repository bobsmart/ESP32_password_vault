#include "touch_soft.h"
#include "pin_config.h"

#include <Arduino.h>

#define SCR_W 320
#define SCR_H 240

// --- XPT2046 command bytes (12-bit, differential, powered) ---
#define CMD_X 0xD0
#define CMD_Y 0x90

static inline void clk_pulse(void) {
    digitalWrite(TOUCH_PIN_SCLK, HIGH);
    delayMicroseconds(1);
    digitalWrite(TOUCH_PIN_SCLK, LOW);
    delayMicroseconds(1);
}

// One 12-bit conversion over software SPI
static uint16_t xpt_read(uint8_t cmd) {
    digitalWrite(TOUCH_PIN_CS, LOW);
    delayMicroseconds(2);

    for (int i = 7; i >= 0; i--) {
        digitalWrite(TOUCH_PIN_MOSI, (cmd >> i) & 1);
        delayMicroseconds(1);
        clk_pulse();
    }

    uint16_t v = 0;
    for (int i = 0; i < 16; i++) {
        digitalWrite(TOUCH_PIN_SCLK, HIGH);
        delayMicroseconds(1);
        v = (uint16_t)((v << 1) | (digitalRead(TOUCH_PIN_MISO) ? 1 : 0));
        digitalWrite(TOUCH_PIN_SCLK, LOW);
        delayMicroseconds(1);
    }

    digitalWrite(TOUCH_PIN_CS, HIGH);
    delayMicroseconds(2);

    return (uint16_t)((v >> 3) & 0x0FFF);   // drop the trailing status bits
}

void touch_soft_begin(void) {
    pinMode(TOUCH_PIN_CS,   OUTPUT);
    digitalWrite(TOUCH_PIN_CS, HIGH);
    pinMode(TOUCH_PIN_SCLK, OUTPUT);
    digitalWrite(TOUCH_PIN_SCLK, LOW);
    pinMode(TOUCH_PIN_MOSI, OUTPUT);
    digitalWrite(TOUCH_PIN_MOSI, LOW);
    pinMode(TOUCH_PIN_MISO, INPUT);
    pinMode(TOUCH_PIN_IRQ,  INPUT);        // optional, we poll instead

    Serial.printf("[TOUCH] software SPI on clk %d miso %d mosi %d cs %d (VSPI left to the SD card)\n",
                  TOUCH_PIN_SCLK, TOUCH_PIN_MISO, TOUCH_PIN_MOSI, TOUCH_PIN_CS);
}

static inline int32_t map_raw(uint16_t raw, uint16_t lo, uint16_t hi, int32_t out) {
    if (hi <= lo) return 0;
    int32_t v = (int32_t)raw - (int32_t)lo;
    int32_t span = (int32_t)hi - (int32_t)lo;
    if (v < 0) v = 0;
    if (v > span) v = span;
    return (v * out) / span;
}

bool touch_soft_read(uint16_t* out_x, uint16_t* out_y) {
    // Ask twice and require agreement: a single sample on a resistive panel is
    // noisy, and this also filters spurious presses.
    uint16_t x1 = xpt_read(CMD_X);
    uint16_t y1 = xpt_read(CMD_Y);
    uint16_t x2 = xpt_read(CMD_X);
    uint16_t y2 = xpt_read(CMD_Y);

    if (x1 == 0 || y1 == 0 || x2 == 0 || y2 == 0) return false;

    int dx = (int)x1 - (int)x2;
    int dy = (int)y1 - (int)y2;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (dx > 120 || dy > 120) return false;      // unstable: treat as not pressed

    uint16_t rx = (uint16_t)((x1 + x2) / 2);
    uint16_t ry = (uint16_t)((y1 + y2) / 2);

    // Reject samples outside a generous window (the panel idles near the rails);
    // the tighter TOUCH_RAW_MIN/MAX pair is only used for the mapping.
    if (rx < 50 || rx > 4050) return false;
    if (ry < 50 || ry > 4050) return false;

    static bool logged_raw = false;
    if (!logged_raw) {
        logged_raw = true;
        Serial.printf("[TOUCH] first press: raw x=%u y=%u (window %d..%d)\n",
                      rx, ry, TOUCH_RAW_MIN, TOUCH_RAW_MAX);
    }

    // Landscape (rotation 3): screen X comes from the raw Y axis and vice versa
    int32_t sx = map_raw(ry, TOUCH_RAW_MIN, TOUCH_RAW_MAX, SCR_W - 1);
    int32_t sy = map_raw(rx, TOUCH_RAW_MIN, TOUCH_RAW_MAX, SCR_H - 1);

#if TOUCH_SWAP_XY
    int32_t t = sx; sx = sy; sy = t;
#endif
#if TOUCH_INVERT_X
    sx = (SCR_W - 1) - sx;
#endif
#if TOUCH_INVERT_Y
    sy = (SCR_H - 1) - sy;
#endif

    if (sx < 0) sx = 0;
    if (sx > SCR_W - 1) sx = SCR_W - 1;
    if (sy < 0) sy = 0;
    if (sy > SCR_H - 1) sy = SCR_H - 1;

    *out_x = (uint16_t)sx;
    *out_y = (uint16_t)sy;
    return true;
}
