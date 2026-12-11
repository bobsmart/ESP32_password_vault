#pragma once

// =============================================================================
// ESP32-2432S028R "Cheap Yellow Display" (CYD) pin map
// Verified against a working TFT_eSPI setup for this board:
//   USE_HSPI_PORT, ILI9341_2_DRIVER, TFT_RGB_ORDER=TFT_BGR, TFT_INVERSION_OFF,
//   SPI_FREQUENCY=55000000, SPI_READ_FREQUENCY=20000000,
//   SPI_TOUCH_FREQUENCY=2500000
//
// Buses:
//   HSPI (SPI2_HOST) : ILI9341-class display  13/12/14/15/2, BL 21
//   SPI3             : XPT2046 resistive touch 32/39/25/33, IRQ 36
//   separate bus     : microSD                 5/23/19/18
//
// NOTE: some CYD clones fit an ST7789 (+DCYD_PANEL_ST7789) and a few use
// GPIO 27 instead of 21 for the backlight.
// =============================================================================

// --- Display (ILI9341-class, HSPI) ---
#define LCD_WIDTH        240
#define LCD_HEIGHT       320
#define LCD_PIN_MOSI     13
#define LCD_PIN_MISO     12
#define LCD_PIN_SCLK     14
#define LCD_PIN_CS       15
#define LCD_PIN_DC        2
#define LCD_PIN_RST      -1    // wired to the board reset
#define LCD_PIN_BL       21    // active HIGH (clone variant: 27)
#define LCD_SPI_HOST     SPI2_HOST   // HSPI on classic ESP32
#define LCD_SPI_FREQ     55000000    // reference value from the working config

// Display orientation: LovyanGFX counts rotation clockwise,
//   0 = portrait (240x320), 1 = 90° CW, 2 = 180°, 3 = 270° CW (= 90° CCW)
#define LCD_ROTATION     3           // landscape, rotated 90° counter-clockwise

// The touch panel is driven with SOFTWARE SPI (src/touch_soft.cpp): on this board
// the display uses HSPI and both the touch controller and the microSD card sit on
// VSPI with different pins, so mounting the card kills a hardware-SPI touch panel.
// Raw 12-bit window of this panel, and how it maps onto the landscape canvas:
#define TOUCH_RAW_MIN    200
#define TOUCH_RAW_MAX   3900
#define TOUCH_SWAP_XY    0    // screen X derives from the raw Y axis (rotation 3)
#define TOUCH_INVERT_X   0    // set to 1 if left/right are swapped on your panel
#define TOUCH_INVERT_Y   0    // set to 1 if up/down are swapped

// --- Audio amplifier enable ---
// Most ESP32-2432S028R boards have the SC8002B/LTK8002D amp permanently on and
// use GPIO4 for the red RGB LED leg, so driving it LOW is harmless there.
// Some revisions put the amp's SHUTDOWN pin on GPIO4 (active low) instead -- on
// those, audio is silent until this line is driven LOW.
// Set to -1 to disable entirely.
#define AUDIO_AMP_EN_PIN    4
#define AUDIO_AMP_EN_LEVEL  0

// --- Touch (XPT2046, resistive, own SPI bus) ---
#define TOUCH_PIN_MOSI   32
#define TOUCH_PIN_MISO   39
#define TOUCH_PIN_SCLK   25
#define TOUCH_PIN_CS     33
#define TOUCH_PIN_IRQ    36    // input-only pin
#define TOUCH_SPI_HOST   SPI3_HOST
#define TOUCH_SPI_FREQ   2500000

// --- microSD (shares its own SPI bus on the CYD) ---
#define SD_PIN_CS         5
#define SD_PIN_MOSI      23
#define SD_PIN_MISO      19
#define SD_PIN_SCLK      18

// --- On-board extras ---
#define PIN_RGB_LED_R     4
#define PIN_RGB_LED_G    16
#define PIN_RGB_LED_B    17
#define PIN_LDR          34    // light dependent resistor (ADC1)
#define PIN_SPEAKER      26    // optional passive buzzer/speaker pad
