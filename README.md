# ESP32-S3 Touchscreen Media Player (4.0" ST7796 + ES8311)

Music and photo player firmware for the **ESP32-S3 (ES3C40P)** module with integrated 4.0" IPS touch display, ES8311 I2S audio codec and 4-bit SDIO card reader.

> Video (MJPEG/AVI) playback was **removed** — this display pipeline cannot sustain per-frame MJPEG decode + blit at a usable rate. The player now focuses on **MP3/WAV/FLAC audio** and **JPEG/BMP/PNG images**, which are well within the hardware's capability.

## Hardware
* **SoC:** ESP32-S3-WROOM-1 N16R8 (16 MB flash, 8 MB octal PSRAM)
* **Display:** 4.0" IPS 320x480, ST7796S over 4-line SPI (DMA, 40 MHz)
* **Touch:** FT6336U capacitive, I2C `0x38`
* **Audio:** ES8311 codec (I2C `0x18`) + FM8002E speaker amp
* **Storage:** MicroSD, 4-bit SDIO @ 40 MHz
* **UI:** LVGL 8 on LovyanGFX

## Pinout (ES3C40P)

| Block | Signal | GPIO |
| :--- | :--- | :--- |
| ST7796S | CS / DC / SCLK / MOSI / MISO / BL | 10 / 46 / 12 / 11 / 13 / 45 |
| FT6336U | SDA / SCL / INT / RST | 16 / 15 / 17 / 18 |
| ES8311 | I2C SDA / SCL (`0x18`) | 16 / 15 |
| I2S | MCLK / BCLK / DOUT / WS / DIN | 4 / 5 / **8** / 7 / **6** |
| FM8002E | AMP_EN (active LOW = unmuted) | 1 |
| MicroSD | CLK / CMD / D0-D3 | 38 / 40 / 39,41,48,47 |

> ⚠️ The vendor wiki swaps I2S DO/DI: **DOUT is GPIO 8** (speaker) and **DIN is GPIO 6** (mic).

## App structure

```
Home
├── Music
│   ├── Folders     navigate SD, short-press = play, long-press = queue
│   ├── Artists     from ID3 TPE1, tap = track list, long-press = queue all
│   ├── Albums      from ID3 TALB, same interaction
│   └── Playlist    current queue, long-press removes, Clear button
│   └── Fixed mini player:  ⏮  ⏯  ⏭   title/artist + elapsed   volume   ☰ playlist
├── Images          tap a file to view full-screen, tap again to return
└── Settings        volume, brightness, Bluetooth pairing, SD usage, rescan
```

## Bluetooth

ESP32-S3 has **BLE 5.0 only** — there is no Classic Bluetooth stack, so it cannot act as an A2DP speaker/headphone sink. Bluetooth is therefore a **BLE media remote**: toggle it on in *Settings → Bluetooth* and the device advertises as `ESP32-Media`.

* **State shown in Settings:** `Off` → `Advertising` → `Connected`
* The BLE stack is only initialised while the switch is on (`BLEDevice::deinit(true)` frees the heap again)
* Advertising restarts automatically after a disconnect

GATT profile:

| UUID | Type | Purpose |
| :--- | :--- | :--- |
| `a0e10000-1234-5678-9abc-def012345678` | Service | Media remote |
| `a0e10001-…` | Write / Write-NoRsp | Command byte (see below) |
| `a0e10002-…` | Read / Notify | `"Title - Artist"` of the current track |

Command bytes: `0x01` play/pause · `0x02` next · `0x03` prev · `0x04` volume up · `0x05` volume down

Connect with any BLE scanner app (nRF Connect, LightBlue) and write to the command characteristic.


* **Short press** on a song/folder → plays it
* **Long press** on a song/folder/artist/album → appends to the current playlist
* The mini player bar stays fixed at the bottom of Music mode and its `☰` button opens the playlist
* Auto-advances to the next entry when a track finishes

## Supported files
| Type | Extensions |
| :--- | :--- |
| Audio | `.mp3`, `.wav`, `.flac`, `.aac`, `.m4a` |
| Images | `.jpg`, `.jpeg`, `.png`, `.bmp` |

SD card must be **FAT32** (MBR). Expected layout:

```
/                      ← card root
├── Music/             ← folder browser + library start here
│   ├── Album A/
│   │   ├── 01.mp3
│   │   └── 02.mp3
│   └── loose-track.mp3
└── Images/            ← image browser starts here
    ├── wallpaper.jpg
    └── holiday/
        └── beach.jpg
```

* Music browsing and the ID3 library index start at **`/Music`** (falling back to `/` when that folder is absent)
* Images browsing starts at **`/Images`** (same fallback)
* **Scanning is recursive**: the folder tab appends nested tracks (shown as `sub/file.mp3`), the library walks up to 6 levels, and the image list recursively collects photos under `/Images`


## Build & flash

```bash
pio run                 # build
pio run -t upload       # flash over USB-C
pio device monitor -b 115200
```

Expected boot log:

```
[SD] Card Type: SDHC/SDXC | 30436 MB total, 1200 MB used
[LIB] Indexed 42 audio track(s)
[MP3] I2S MP3/AAC engine ready
[UI] Ready
```

## Notes / gotchas
* `ESP32-audioI2S` 4.0.1 ships without `Decoder::getStreamTitle()/whoIsIt()` definitions — `src/audio_decoder_shim.cpp` supplies them so the library links unmodified.
* `FS.h` must be included **before** `LovyanGFX.hpp`, otherwise the `drawJpgFile(fs, …)` templates instantiate as abstract types.
* LVGL is single-threaded: only the Arduino `loop()` task may call `lv_*`.
