#pragma once

// =============================================================================
// Hardware Pinout Configuration for ESP32-S3 4.0-inch Display (ES3C40P)
// Module: ESP32-S3-WROOM-1 N16R8 (16MB Flash, 8MB Octal PSRAM)
// =============================================================================

// --- LCD Display (ST7796S 4-Line SPI) ---
#define LCD_WIDTH       320
#define LCD_HEIGHT      480
#define LCD_PIN_CS      10  // Chip Select (Active LOW)
#define LCD_PIN_DC      46  // Data / Command (RS)
#define LCD_PIN_SCLK    12  // SPI Bus Clock
#define LCD_PIN_MOSI    11  // SPI Master Out Slave In
#define LCD_PIN_MISO    13  // SPI Master In Slave Out
#define LCD_PIN_RST     -1  // Shared with system reset (EN pin)
#define LCD_PIN_BL      45  // Backlight PWM Control (Active HIGH)
#define LCD_SPI_HOST    SPI2_HOST
#define LCD_SPI_FREQ    40000000 // 40 MHz SPI (can test up to 80 MHz)

// --- Capacitive Touch (FT6336U I2C) ---
#define TOUCH_PIN_SDA   16
#define TOUCH_PIN_SCL   15
#define TOUCH_PIN_INT   17
#define TOUCH_PIN_RST   18
#define TOUCH_I2C_ADDR  0x38
#define TOUCH_I2C_FREQ  400000   // 400 kHz Fast I2C

// --- Audio Subsystem (ES8311 Codec + FM8002E Amp) ---
// Note: ES8311 control shares the I2C bus with Touch (SDA=16, SCL=15)
#define AUDIO_I2C_SDA   16
#define AUDIO_I2C_SCL   15
#define AUDIO_I2C_ADDR  0x18     // ES8311 7-bit address
#define AUDIO_I2C_FREQ  400000   // 400 kHz Fast I2C
#define AUDIO_PIN_MCLK  4        // I2S Master Clock
#define AUDIO_PIN_BCLK  5        // I2S Bit Clock
#define AUDIO_PIN_DOUT  8        // I2S Data Out (DAC / Speaker - routed to GPIO8 on PCB)
#define AUDIO_PIN_WS    7        // I2S Word Select (LRCK)
#define AUDIO_PIN_DIN   6        // I2S Data In (Microphone - routed to GPIO6 on PCB)
#define AUDIO_PIN_AMP   1        // FM8002E Enable (Active LOW, pull LOW to unmute)

// --- MicroSD Storage (SDIO 4-Bit Mode) ---
#define SDIO_PIN_CLK    38
#define SDIO_PIN_CMD    40
#define SDIO_PIN_D0     39
#define SDIO_PIN_D1     41
#define SDIO_PIN_D2     48
#define SDIO_PIN_D3     47

// --- Onboard RGB Status LED ---
#define LED_PIN_RGB     42       // WS2812B Single-wire
