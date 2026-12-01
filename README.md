# CYD Branch — ESP32-2432S028R ("Cheap Yellow Display")

> This branch targets a **different device** from `main` / `feature/scaffold-ui-framework`,
> which hold the ESP32-S3 (ES3C40P, 4.0" ST7796 + ES8311) media player.

## Target hardware

| Item | Value |
| :--- | :--- |
| SoC | ESP32-WROOM-32 (dual-core, 240 MHz) |
| Flash | 4 MB, **QIO** (no PSRAM) |
| Display | 2.8" 240x320 **ILI9341-class** — needs the `ILI9341_2` init, on **HSPI**, **BGR** order, inversion OFF, **55 MHz** |
| Touch | **XPT2046** resistive, own SPI bus at 2.5 MHz |
| Audio | **internal DAC** (Mozzi `MOZZI_OUTPUT_INTERNAL_DAC`) → GPIO 26 |
| Extras | microSD (SPI), LDR on GPIO34, RGB LED (4/16/17) |

These constants are taken from a known-good TFT_eSPI setup for this exact board
(`USE_HSPI_PORT`, `ILI9341_2_DRIVER`, `TFT_RGB_ORDER=TFT_BGR`, `TFT_INVERSION_OFF`,
`SPI_FREQUENCY=55000000`, `SPI_READ_FREQUENCY=20000000`, `SPI_TOUCH_FREQUENCY=2500000`)
and translated to LovyanGFX in `include/LGFX_CYD.h`.

Bootable from the board's own USB port (CH340).

## Pin map

| Block | Signal | GPIO |
| :--- | :--- | :--- |
| ILI9341 | MOSI / MISO / SCLK / CS / DC / RST / BL | 13 / 12 / 14 / 15 / 2 / – / 21 |
| XPT2046 | MOSI / MISO / SCLK / CS / IRQ | 32 / 39 / 25 / 33 / 36 |
| microSD | CS / MOSI / MISO / SCLK | 5 / 23 / 19 / 18 |
| RGB LED | R / G / B | 4 / 16 / 17 (active LOW) |
| LDR | analog | 34 |

**Clone variants:** some boards fit an **ST7789** panel — add `-DCYD_PANEL_ST7789` to
`build_flags` (compiles either way; the macro selects `lgfx::Panel_ST7789`) — and a few wire
the backlight to **GPIO 27** instead of 21 (`LCD_PIN_BL` in `include/pin_config.h`).

**Environments:** `cyd2usb` (default, USB-only revision) and `cyd` (also has the native USB
port). Both share the same wiring block.

## Current firmware — bring-up / verification

`src/main.cpp` is a hardware check, not the final app:

* Initialises the panel in landscape (320x240) and LVGL 8
* Three touch buttons with event logging to serial
* **Live touch coordinate readout** — use it to calibrate `x_min/x_max/y_min/y_max` in `LGFX_CYD.h`
* Six colour bars (red green blue yellow cyan magenta) to confirm `rgb_order` / `invert`
* Prints CPU, flash size, heap and PSRAM at boot

## Build & flash

```bash
pio run                # build
pio run -t upload      # flash (upload_speed 921600)
pio device monitor -b 115200
```

Expected boot log:

```
==============================================
  CYD bring-up  ·  ESP32-2432S028R
==============================================
[SYS] CPU 240 MHz | flash 4 MB | heap ... KB | PSRAM 0 KB
[TFT] ILI9341 320x240
[232341][E][LovyanGFX] ...   (none expected)
[TOUCH] XPT2046 cs=33 irq=36
[UI] ready
```

## Notes
* Partition table `min_spiffs.csv` → ~1.9 MB app on the 4 MB part
* No PSRAM: `LV_MEM_SIZE` is 32 KB and the draw buffer is 20 lines double-buffered in internal RAM
* LVGL must only be touched from the Arduino `loop()` task (same rule as the S3 branch)
