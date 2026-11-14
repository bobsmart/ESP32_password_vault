# ESP32-S3 Touchscreen Video Player (4.0" ST7796 + ES8311)

High-performance Motion JPEG & AVI video player firmware for the ESP32-S3 (ES3C40P) with integrated 4.0-inch IPS display, capacitive touch, I2S audio codec (ES8311), and 4-bit SDIO MicroSD card reader.

## Hardware Specifications
* **SoC:** ESP32-S3-WROOM-1 N16R8 (Dual-core Xtensa LX7 @ 240MHz, 16MB Flash, 8MB Octal PSRAM)
* **Display:** 4.0" IPS TFT (320x480 resolution, ST7796S SPI Controller with hardware DMA)
* **Touchscreen:** Capacitive Multi-touch (FT6336U over I2C, address `0x38`)
* **Audio Subsystem:**
  * Everest Semi ES8311 Low-Power Audio Codec (I2C address `0x18`, 16-bit Stereo I2S DAC)
  * FM8002E Speaker Power Amplifier (`AMP_EN` on GPIO 1, active-LOW)
* **Storage:** MicroSD Card Slot running in 4-bit SDIO mode (`SD_MMC` @ 40MHz)
* **UI Engine:** LVGL 8 (custom dark video player theme) driven by LovyanGFX

---

## Hardware Pinout (ES3C40P)

| Subsystem | Signal | ESP32-S3 GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **ST7796S Display** | CS | IO10 | Chip Select (Active LOW) |
| | DC / RS | IO46 | Command / Data Select |
| | SCLK | IO12 | Hardware SPI Clock |
| | MOSI | IO11 | SPI Data Out |
| | MISO | IO13 | SPI Data In |
| | Backlight | IO45 | PWM Backlight Control |
| **FT6336U Touch** | SDA | IO16 | Shared I2C0 Bus |
| | SCL | IO15 | Shared I2C0 Bus |
| | INT | IO17 | Touch Interrupt Input |
| | RST | IO18 | Touch Hardware Reset |
| **Audio Subsystem** | I2C SDA / SCL | IO16 / IO15 | ES8311 Control (0x18) |
| | MCLK | IO4 | I2S Master Clock (256 * fs) |
| | BCLK | IO5 | I2S Bit Clock |
| | DOUT | IO8 | I2S Data Out (DAC / Speaker - *Note: LCDWiki table swapped IO6/IO8*) |
| | WS / LRCK | IO7 | I2S Word Select |
| | DIN | IO6 | I2S Data In (Microphone) |
| | AMP_EN | IO1 | FM8002E Amp Enable (**Active LOW**) |
| **MicroSD (SDIO 4-Bit)**| CLK | IO38 | SDIO Clock |
| | CMD | IO40 | SDIO Command |
| | D0, D1, D2, D3 | IO39, 41, 48, 47 | SDIO 4-Bit Data Bus |
| **Status RGB LED** | DIN | IO42 | WS2812B NeoPixel |

---

## Features
1. **Interactive Touchscreen GUI (LVGL 8):**
   * Top bar with media title, playback status, and MicroSD card detection indicator.
   * Central high-speed video viewport panel.
   * Scrubber progress bar with dynamic `MM:SS / MM:SS` time display.
   * Play / Pause toggle with tactile audio tone feedback.
   * Interactive File Browser modal: scans `/sdcard` for `.mjpeg`, `.mjpg`, and `.avi` files.
   * Hardware volume slider: directly writes to ES8311 digital volume registers in real-time.
2. **Dual-Core Architecture:**
   * **Core 1:** Dedicated high-priority video decoder task reading chunks and pushing frames to the ST7796 display with precision frame rate synchronization.
   * **Core 0:** LVGL event handling, capacitive touch reading, and I2S audio stream feeding.
3. **Anti-Pop Audio Sequencing:**
   * Keeps FM8002E muted on boot until ES8311 registers and I2S clocks stabilize, then cleanly unmutes and plays a welcome chime.

---

## Preparing Video Files on MicroSD

Format your MicroSD card with FAT32 / exFAT. You can convert any MP4 or video file to Motion JPEG using `ffmpeg`:

### Standard 320x240 @ 24fps (Fastest decode):
```bash
ffmpeg -i input.mp4 -vf "scale=320:240:force_original_aspect_ratio=decrease,pad=320:240:(ow-iw)/2:(oh-ih)/2" -r 24 -q:v 7 -an output.mjpeg
```

### Full Landscape 480x320 @ 20fps:
```bash
ffmpeg -i input.mp4 -vf "scale=480:320:force_original_aspect_ratio=decrease,pad=480:320:(ow-iw)/2:(oh-ih)/2" -r 20 -q:v 8 -an movie.mjpeg
```

Copy the `.mjpeg` or `.avi` files into the root directory of your MicroSD card and insert it into the board!

---

## Building and Flashing

Build firmware:
```bash
pio run
```

Flash firmware over USB-C (ensure USB CDC on boot is enabled):
```bash
pio run -t upload
```

Monitor serial logs:
```bash
pio device monitor -b 115200
```
