#pragma once

#define LGFX_USE_V1
#include <FS.h>          // must precede LovyanGFX for its filesystem templates
#include <HTTPClient.h>  // must precede LovyanGFX to enable drawJpgUrl()/drawPngUrl()
#include <LovyanGFX.hpp>
#include "pin_config.h"

// =============================================================================
//  CYD panel selection
//
//  The known-good TFT_eSPI config for this board needs ILI9341_2_DRIVER with
//  TFT_RGB_ORDER = TFT_BGR and TFT_INVERSION_OFF, on HSPI at 55 MHz.
//  Translated here as rgb_order = true (BGR), invert = false, 55 MHz write.
//
//  If your clone shows a white screen or scrambled colours, add
//  -DCYD_PANEL_ST7789 to build_flags — some CYD units ship an ST7789.
// =============================================================================
#ifdef CYD_PANEL_ST7789
using CYD_Panel_t = lgfx::Panel_ST7789;
#else
using CYD_Panel_t = lgfx::Panel_ILI9341;
#endif

class LGFX_CYD : public lgfx::LGFX_Device {
    CYD_Panel_t         _panel;
    lgfx::Bus_SPI       _bus;
    lgfx::Light_PWM     _light;
    lgfx::Touch_XPT2046 _touch;

public:
    LGFX_CYD() {
        {
            auto cfg = _bus.config();
            cfg.spi_host   = LCD_SPI_HOST;   // SPI2_HOST == HSPI on classic ESP32
            cfg.spi_mode   = 0;
            cfg.freq_write = LCD_SPI_FREQ;   // 55 MHz
            cfg.freq_read  = 20000000;
            cfg.spi_3wire  = false;
            cfg.use_lock   = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = LCD_PIN_SCLK;
            cfg.pin_mosi = LCD_PIN_MOSI;
            cfg.pin_miso = LCD_PIN_MISO;
            cfg.pin_dc   = LCD_PIN_DC;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }

        {
            auto cfg = _panel.config();
            cfg.pin_cs           = LCD_PIN_CS;
            cfg.pin_rst          = LCD_PIN_RST;
            cfg.pin_busy         = -1;
            cfg.panel_width      = LCD_WIDTH;
            cfg.panel_height     = LCD_HEIGHT;
            cfg.offset_x         = 0;
            cfg.offset_y         = 0;
            cfg.offset_rotation  = 0;
            cfg.readable         = true;
            cfg.invert           = false;   // TFT_INVERSION_OFF
            cfg.rgb_order        = true;    // TFT_RGB_ORDER = TFT_BGR
            cfg.dlen_16bit       = false;
            cfg.bus_shared       = false;
            _panel.config(cfg);
        }

        {
            auto cfg = _light.config();
            cfg.pin_bl      = LCD_PIN_BL;
            cfg.invert      = false;
            cfg.freq        = 12000;
            cfg.pwm_channel = 7;
            _light.config(cfg);
            _panel.setLight(&_light);
        }

        {
            auto cfg = _touch.config();
            cfg.x_min      = 300;    // XPT2046 raw range — tune with the on-screen test
            cfg.x_max      = 3900;
            cfg.y_min      = 200;
            cfg.y_max      = 3700;
            cfg.pin_int    = TOUCH_PIN_IRQ;
            cfg.bus_shared = false;
            cfg.offset_rotation = 0;
            cfg.spi_host   = TOUCH_SPI_HOST;
            cfg.freq       = TOUCH_SPI_FREQ;
            cfg.pin_sclk   = TOUCH_PIN_SCLK;
            cfg.pin_mosi   = TOUCH_PIN_MOSI;
            cfg.pin_miso   = TOUCH_PIN_MISO;
            cfg.pin_cs     = TOUCH_PIN_CS;
            _touch.config(cfg);
            _panel.setTouch(&_touch);
        }

        setPanel(&_panel);
    }
};
