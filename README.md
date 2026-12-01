# CYD Network Media Client — ESP32-2432S028R

Turns the Cheap Yellow Display into a **network media player**: it browses a folder tree
on a remote computer over HTTP, **streams MP3 audio** to the onboard speaker and plays a
**slideshow of photos** from the same server.

## Hardware

| Item | Value |
| :--- | :--- |
| SoC | ESP32-WROOM-32, dual core 240 MHz |
| Flash | 4 MB QIO, **no PSRAM** |
| Display | 2.8" 240x320 ILI9341-class (needs the `ILI9341_2` init), HSPI 55 MHz, **BGR**, inversion off, **landscape 320x240** (`LCD_ROTATION 3` = 90° CCW) |
| Touch | XPT2046 resistive, separate SPI bus, 2.5 MHz |
| Audio | **internal 8-bit DAC on GPIO 26** → SC8002B amp → JST speaker |
| Extras | microSD slot, LDR (GPIO34), RGB LED (4/16/17) |

## Audio path (the part that trips people up)

The CYD has **no I2S DAC chip**. Sound comes from the ESP32's own DAC:

* driven **through I2S in DAC mode**, and **channel 1 only** (`DAC_CHANNEL_MASK_CH1` = GPIO26)
* **channel 0 is GPIO25 — the touch controller's SPI clock.** Enabling both channels
  (which ESP8266Audio's `AudioOutputInternalDAC` does) breaks touch, so this project ships
  its own `AudioOutputCydDac` (`include/audio_out_cyd.h`)
* 8-bit mono, filtered above ~4 kHz: fine for speech/podcasts, admittedly lo-fi for music
* **MP3 only** — the AAC decoder needs ~45 KB of working memory this board does not have

## Server side

Any static file server that emits directory listings works. Simplest:

```bash
python3 -m http.server 8000 --directory ~/media
```

Then, in **Settings → Server URL**, point at it, e.g. `http://192.168.1.20:8000/`.
niginx `autoindex on;` / Apache `Options +Indexes` also work.

Suggested layout:

```
~/media/
├── Music/
│   ├── track.mp3
│   └── Album/track2.mp3
└── Photos/
    ├── 240x320-wallpaper.jpg
    └── trip/beach.jpg
```

## Using it

**Home → Music** — browse the directory tree, tap an `.mp3` to stream it. The fixed dock
has play/pause, stop and a volume slider; the track name scrolls at the top of the dock.

**Home → Images** — browse, tap any `.jpg/.png/.bmp` to start a full-screen slideshow from
that photo. It auto-advances every *slide interval* seconds (Settings, 3–60 s). Touch the
screen to stop.

**Home → Settings** — WiFi SSID, password and server URL via the on-screen keyboard, slide
interval slider, then **Save & Connect**. Everything is stored in NVS and reloaded on boot.

The UI runs in **landscape 320×240** (rotation 3 from `include/pin_config.h`; use 1 for 90° CW).

**Touch axis correction:** in rotation 3 LovyanGFX swaps the touch axes and then mirrors X, which
leaves this panel's X mirrored (press right → registers left). `TOUCH_MIRROR_X` / `TOUCH_MIRROR_Y`
in `include/pin_config.h` flip the axes *after* the driver's mapping. `Settings → Touch test`
shows live mapped coordinates — tap each corner; values must follow the screen.
Images are drawn at native size anchored top-left, so export them at **320×240** for a full frame
(larger images are simply clipped).

## Build & flash

```bash
pio run                # build (env cyd2usb, or -e cyd)
pio run -t upload
pio device monitor -b 115200
```

Expected boot log:

```
=== CYD network media client ===
[DAC] DAC channel 1 (GPIO26) at 44100 Hz      (first time audio starts)
[TFT] 240x320
[CFG] ssid='homewifi' server='http://192.168.1.20:8000/' slide=8s vol=60
[NET] IP 192.168.1.42
[UI] ready
```

## Architecture

| File | Role |
| :--- | :--- |
| `include/pin_config.h` | CYD pin map, panel/touch/audio constants |
| `include/LGFX_CYD.h` | LovyanGFX panel + touch config (`-DCYD_PANEL_ST7789` for clones) |
| `include/audio_out_cyd.h` | DAC‑CH1-only `AudioOutput` (8-bit mono, volume) |
| `src/audio_player.cpp` | HTTP MP3 stream in a FreeRTOS task on core 0 |
| `src/net_config.cpp` | WiFi connect + NVS settings |
| `src/remote_dir.cpp` | HTTP directory-listing parser (`<a href>` → entries) |
| `src/main.cpp` | LVGL UI: Music / Images / Settings, slideshow, player dock |

LVGL is touched only from the Arduino `loop()` task (core 1); the decoder owns core 0.

## Known limitations

* 8-bit DAC through a ~4 kHz filter — podcasts/audiobooks sound fine, music is muffled
* One stream at a time; no queue/playlist yet (browse → tap each track)
* No TLS — plain `http://` only (a `https://` URL will fail)
* Slideshow downloads each photo on demand, so a slow link shows a visible pause per image
* `arduino-audio-tools`' analog output was rejected: it enables both DAC channels
