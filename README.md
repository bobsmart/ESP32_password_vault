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

* driven as a **continuous DAC on GPIO26** — in ESP-IDF 5.x the masks are 0-indexed:
  `DAC_CHANNEL_MASK_CH0` = GPIO25, **`DAC_CHANNEL_MASK_CH1` = GPIO26**
* **CH0/GPIO25 is the touch controller's SPI clock.** Driving it gives no sound and disturbs
  touch, so this project ships its own `AudioOutputCydDac` (`include/audio_out_cyd.h`) that
  enables CH1 only
* clocked from **APLL**, falling back to PLL_D2. The default PLL_D2 clock only supports
  **≥ 19.6 kHz** on ESP32, so a 16 kHz or 8 kHz MP3 fails to open the DAC and stays silent;
  APLL covers 648 Hz and up
* 8-bit mono, filtered above ~4 kHz: fine for speech/podcasts, admittedly lo-fi for music
* **MP3 only** — the AAC decoder needs ~45 KB of working memory this board does not have

## Server side

Any static file server that emits directory listings works. Simplest:

```bash
python3 -m http.server 8000 --directory ~/media
```

Then, in **Settings → Server**, point at it, e.g. `http://192.168.1.20:8000/`.

### .htpasswd / HTTP Basic auth

If the server is protected, set **Settings → HTTP user** and **Settings → HTTP pass** to the
`.htpasswd` credentials. All three request paths send `Authorization: Basic ...`:

| Request | How the credentials are applied |
| :--- | :--- |
| directory listing | `HTTPClient::setAuthorization()` |
| image download | `HTTPClient::setAuthorization()` (then decoded from RAM) |
| MP3 stream | `AudioFileSourceHttpAuth` (`include/audio_source_http.h`) — ESP8266Audio's own HTTP source cannot send auth |

To protect a `python3 -m http.server`, put it behind nginx or Apache:

```nginx
location /media/ {
    auth_basic           "restricted";
    auth_basic_user_file /etc/nginx/.htpasswd;
    autoindex            on;
}
```
```bash
printf 'user:%s\n' "$(openssl passwd -apr1 'secret')" > /etc/nginx/.htpasswd
```

A `401` in the serial log (`[AUDIO] HTTP 401`, `[IMG] HTTP 401`) means the credentials are wrong.
niginx `autoindex on;` / Apache `Options +Indexes` also work.

### Required directory names

The firmware looks for **two fixed subdirectories** off the server URL — lowercase:

```
~/media/                    ← "Server" = http://1.2.3.4:8000/
├── music/                  ← Home → Music browses http://1.2.3.4:8000/music/
│   ├── track.mp3
│   └── Album/track2.mp3
└── pics/                   ← Home → Images browses http://1.2.3.4:8000/pics/
    ├── beach-320x240.jpg
    └── trip/sunset.jpg
```

So with `Server = http://1.2.3.4:8000/` the device opens `…/music/` and `…/pics/` directly.
Both roots are browsable (subdirectories included) and **Back stops at the root**, then returns home.
If a root is missing or empty the firmware falls back to the server root, so other layouts still work.

## Troubleshooting WiFi

`[NET] timeout, WiFi.status()=6` (or `4`) means the radio never associated — with WiFi down,
browsing, streaming and the slideshow all fail while the test tone still works.

The firmware now retries three times with a **full radio reset** between attempts
(`WIFI_OFF` → `WIFI_STA` → `begin`) and, if all fail, scans and reports what the radio can see:

```
[NET] target 'SkyWalker', password 11 chars
[NET] attempt 1/3
[NET] attempt 1 failed: status 6 = disconnected (auth/assoc refused)
...
[NET]   'SkyWalker' visible: RSSI -54 dBm, ch 6, auth mode 3
```

| Log | Meaning |
| :--- | :--- |
| `SSID not found` / not in the scan list | wrong name/case, or a **5 GHz-only** SSID (ESP32 has no 5 GHz radio) |
| visible but `status 6`, password length suspicious | wrong password — retype it, the on-screen keyboard is easy to mistype |
| `auth mode 6` | **WPA3-only** AP; set the router to WPA2 or WPA2/WPA3 mixed |
| `auth mode` enterprise | 802.1X, unsupported |
| visible, right password, still refused | router-side MAC filtering or **PMF / 802.11w required** — disable it |

### Settings → Net test

Runs a full report on core 0 and prints it to the serial console (tap it, then read the log):

```
[DIAG] ---------------- network report ----------------
[DIAG] ssid   skynet  ch 2  RSSI -66 dBm
[DIAG] ip     192.168.84.81
[DIAG] mask   255.255.255.0
[DIAG] gw     192.168.84.1
[DIAG] dns    192.168.84.1
[DIAG] server 192.168.86.24:8000
[DIAG] server is a literal IP (192.168.86.24), no DNS needed
[DIAG] subnet   server is NOT ON this subnet (192.168.84.81/255.255.255.0 vs 192.168.86.24)
[DIAG]   reachable only if a router forwards between the two LANs.
[DIAG]   A DHCP reservation only helps on the LAN it belongs to.
[DIAG] TCP 192.168.86.24:8000 -> FAILED (3002 ms)
[DIAG] different subnet and no TCP: the CYD cannot reach this server
[DIAG]   -> join the SSID whose LAN holds 192.168.86.24, or move the server
[DIAG] ------------------------------------------------
```

It then repeats the **exact HTTP calls the app makes** — server root, the `music/` and `pics/`
listings (with `.htpasswd` credentials), and one file from each — printing status, size and the
first bytes:

```
[DIAG] ---------- HTTP checks (same calls the app makes) ----------
[DIAG] root   http://192.168.86.24:8000/ -> HTTP 200, 812 bytes, head: 3C 21 44 4F ...  "<!DO"
[DIAG] music  http://192.168.86.24:8000/music/ -> 6 entries
[DIAG] file   http://192.168.86.24:8000/music/track.mp3 -> HTTP 200, 4231234 bytes, head: 49 44 33 03 ...
[DIAG] pics   http://192.168.86.24:8000/pics/ -> 12 entries
[DIAG] file   http://192.168.86.24:8000/pics/beach.jpg -> HTTP 200, 41230 bytes, head: FF D8 FF E0 ...
[DIAG] ---------------------------------------------------------
```

| Observation | Meaning |
| :--- | :--- |
| `HTTP 401` | `.htpasswd` credentials wrong |
| `HTTP 404` | wrong path, or the server has no directory listing (`autoindex`/`Options +Indexes`) |
| `HTTP 200` but `0 entries` | the page is not a parseable listing — the console then prints the first 180 bytes of the payload |
| `head: 49 44 33` on an mp3 | valid ID3/MP3, decoder path is next |
| `head: FF D8 FF` on a photo | valid JPEG |

This distinguishes the cases that look identical from the outside: wrong LAN, server down on the
right LAN, and HTTP-level failures on a reachable host.

### The server URL is tied to the LAN it was typed on

Changing networks changes the **server's** IP, not just the CYD's. The device now probes the
stored Server right after associating and says so on screen and in the log:

```
[NET] connected on attempt 2, IP 192.168.84.81, RSSI -66 dBm, ch 2
[SRV] http://192.168.86.24:8000/ unreachable (-1)
[SRV] this device is 192.168.84.81 - if the server IP changed with the network,
[SRV] update Settings -> Server, or use http://<host>.local:8000/
```

Point **Server** at an mDNS name and it follows the machine across networks:

```
http://mypc.local:8000/          # Windows 10+, macOS, Linux with avahi-daemon
```
mDNS is started on the device as `cyd.local` after every successful connect, which also enables
`.local` resolution for the server hostname. If the router blocks multicast, fall back to the
numeric IP.

The Settings screen shows the failure reason on the Network row and on the home screen, so the
device is diagnosable without a serial console.

## Troubleshooting audio

Two fixed buttons in the Settings footer isolate the audio chain. Neither touches HTTP or the
MP3 decoder:

* **`🔊 Tone`** — 1.5 s, 1 kHz sine through the continuous (DMA) DAC driver
* **`🔔 Click`** — 2 s, ~4 Hz square through `dac_oneshot`, a completely separate driver that
  bypasses DMA. If Tone is silent but Click is audible (or vice versa), the fault is in that
  driver path, not the speaker.

**Amplifier enable:** `AUDIO_AMP_EN_PIN` in `include/pin_config.h` (default GPIO4, active low).
Most ESP32-2432S028R boards have the amp permanently on and use GPIO4 for the red LED leg, so
driving it low is harmless; some revisions gate the amp's SHUTDOWN pin on GPIO4, and on those
audio stays silent until it is driven low.

Interpretation:

| Result | Meaning |
| :--- | :--- |
| Tone audible | DAC, amp and speaker are fine — the problem is the stream or the decoder |
| Click audible but Tone silent | the continuous/DMA DAC path is at fault |
| Both silent | hardware: no speaker in the **P4** 1.25 mm JST connector, or the amp is not enabled |

The serial log walks the whole path:

```
[DAC] GPIO26 (CH1) open at 44100 Hz, clock APLL, vol 60%   <- output opened
[DAC] decoder asked for 44100 Hz                           <- MP3 header parsed
[DAC] first samples flowing (vol 60%)                      <- decoder is producing PCM
[AP] stream finished                                       <- end of file reached
```

If `[AP] cannot open stream` appears instead, the HTTP fetch failed (`[AUDIO] HTTP 404/401`).

## Using it

**Home → Music** — browses `<server>/music/`, tap an `.mp3` to stream it. The fixed dock
has play/pause, stop and a volume slider; the track name scrolls at the top of the dock.

**Home → Images** — lists `<server>/pics/` and **starts the slideshow automatically** from the
first photo; tap a specific file in the list to start there instead. It auto-advances every
*slide interval* seconds (Settings, 3→60 s).

Slideshow touch controls:

| Gesture | Action |
| :--- | :--- |
| tap **right** half | next image |
| tap **left** half | previous image |
| **double tap** | exit back to the home menu |

**Home → Settings** — a scrollable menu (everything fits the landscape screen):

| Row | Action |
| :--- | :--- |
| WiFi | type the SSID, or… |
| WiFi pass | type the password (masked) |
| Network | **scan and pick** a network from a list — avoids typos |
| Server | base URL of the media server |
| HTTP user / HTTP pass | `.htpasswd` credentials |
| Slide | tap to cycle 3→5→8→15→30→60 s |

Two fixed buttons sit in the footer, visible without scrolling:

| Button | Action |
| :--- | :--- |
| `🔊 Test tone` | 1.5 s 1 kHz sine straight to the DAC |
| `💾 Save & Connect` | writes NVS and connects (20 s timeout) |

The row values are written back after each edit; **Save & Connect** is what actually applies and
connects. The current IP or failure reason is shown on that row and on the home screen.

Photos are **streamed and scaled by the decoder** — a 4000×3000, 2 MB phone photo is decoded at
1/8 resolution straight from the socket and fitted to the panel, so nothing has to fit in RAM
(this board has no PSRAM). LovyanGFX picks the decode divisor from the zoom factor
(`scale <= 0.125` → 1/8), then affine-scales the remainder; aspect ratio is preserved and the
photo is centred.

The UI runs in **landscape 320×240** (rotation 3 from `include/pin_config.h`; use 1 for 90° CW).

**Touch axis correction:** in rotation 3 LovyanGFX swaps the touch axes and then mirrors X, which
leaves this panel's X mirrored (press right → registers left). `TOUCH_MIRROR_X` / `TOUCH_MIRROR_Y`
in `include/pin_config.h` flip the axes *after* the driver's mapping. Touch is calibrated for this
panel — no touch-test screen or calibration step is needed.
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
| `src/net_config.cpp` | WiFi connect/scan + NVS settings (incl. `.htpasswd` creds) |
| `include/audio_source_http.h` | `AudioFileSource` with HTTP Basic auth |
| `src/remote_dir.cpp` | HTTP directory-listing parser (`<a href>` → entries) |
| `src/main.cpp` | LVGL UI: Music / Images / Settings, slideshow, player dock |

LVGL is touched only from the Arduino `loop()` task (core 1); the decoder owns core 0.

## Threading model (why a blocking HTTP call used to reset the board)

Nothing network-related runs in the LVGL/`loop()` task:

| Task | Core | Runs |
| :--- | :--- | :--- |
| `loop()` (Arduino) | 1 | LVGL rendering + input, applies finished job results |
| `netjob` (on demand) | 0 | directory listing, image download |
| `ap` (audio) | 0 | MP3 decode + DAC output |

A blocking `HTTPClient::GET()` inside `loop()` starves the idle task for longer than the 5 s task
watchdog, so the board panics and reboots — the symptom is a blank screen followed by the home
menu. Requests are therefore dispatched to `netjob`; `loop()` only copies the result in and renders.

## Chunked transfer encoding

The media server may send bodies **without `Content-Length`**, using HTTP chunked transfer
encoding (`HTTPClient::getSize()` then returns `-1`). Reading the raw socket in that case yields
the framing itself as data:

```
HTTP 200, -1 bytes, head: 31 34 63 0D 0A 3C 68 74 6D 6C 3E   ← "14c\r\n<html>"
```

A JPEG or MP3 arriving like that is garbage to any decoder, which is why both playback paths
appeared broken while the network was fine. Handled in two places:

* **images** — `http.writeToStream(MemSink)`, which decodes chunk framing and stores raw bytes
  (a `String` would truncate at the first NUL in a JPEG)
* **audio** — `AudioFileSourceHttpAuth` runs a chunk state machine (`<hex size>\r\n<data>\r\n`,
  ending with a zero-length chunk) and hands the decoder only payload bytes

Directory listings were unaffected because `rd_list()` already used `getString()`.

## Host tests for the parser

The HTML listing parser is a pure function (`src/rd_parse.cpp`, no Arduino headers), so it can be
built and fuzzed on a workstation with sanitizers instead of on the device:

```bash
g++ -std=gnu++17 -fsanitize=address,undefined -I include \
    src/rd_parse.cpp test/host/rd_parse_test.cpp -o /tmp/rd_test && /tmp/rd_test
```

It covers python `http.server`, nginx autoindex (date/size columns), single-quoted and
uppercase and unquoted hrefs, odd spacing, 14 malformed/truncated payloads, name/URL truncation,
the entry cap, and a body with no terminating NUL. All pass under ASan+UBSan.

## Directory listing parsing

`rd_list()` scans for `<a>` tags and reads the `href` attribute case-insensitively, accepting
double quotes, single quotes or unquoted values, and any spacing — nginx (`autoindex on`),
Apache (`Options +Indexes`) and `python3 -m http.server` all work. Some servers send:
`<a href='x.mp3'>`, `<A HREF="x.mp3">`, or `<a href=x.mp3>`; all are handled.

If nothing parses, the console prints what actually arrived, so the format is visible instead of
the folder looking empty:

```
[HTTP] 0 entries
[HTTP] no links parsed in http://host:8000/music/
[HTTP]   body: <!DOCTYPE html><html><head><title>Index of /music</title>...
```

A JSON listing or an `index.html` page shows up immediately that way.

## Stack budget

`setup()` builds the UI, starts mDNS and probes the server in a single call frame, and LVGL
event handlers run HTTP requests from the same task. The default Arduino loop-task stack (8 KB)
overflowed — the symptom was a boot panic:

```
Guru Meditation Error: Core 1 panic'ed (InstrFetchProhibited)
PC : 0x00000000   EXCVADDR: 0x00000000
Backtrace: ... net_probe_url ... link_after_connect() ... setup() ... loopTask()
```

A clobbered return address shows up as a jump to address 0, which is why the backtrace points at
the *caller* of the function that actually overflowed. `platformio.ini` sets:

```
-DARDUINO_LOOP_STACK_SIZE=16384
```

Large objects (`HTTPClient`, `WiFiClient`) are `static` in the helpers that use them rather than
locals, to keep frames small.

Task stacks that touch HTTP: the `netjob` worker (12 KB), the diag path (runs on the 16 KB loop
task rather than its own small task), and the audio task (10 KB). Two attempts to run the Net
test on a dedicated 4 KB / 10 KB task both overflowed and panicked with `PC=0`, so anything that
parses a listing runs on a known-good stack.

## Memory budget (read this before adding buffers)

The CYD has **no PSRAM**, so static DRAM (`.dram0.data` + `.dram0.bss`) is the binding constraint —
a few tens of KB, not the 320 KB that PlatformIO's "RAM %" implies. The link fails with
`section .dram0.bss will not fit in region dram0_0_seg` when it runs out.

Current figures (xtensa-esp32-elf-size):

| Section | Bytes |
| :--- | :--- |
| `.dram0.data` | 25,964 |
| `.dram0.bss` | 63,200 |
| **static DRAM total** | **89,164** |

Rules that keep it there:

* **Big tables go on the heap** — the file-entry table (~16 KB) is `calloc`'d at boot, not a static
  array. Do the same for anything over ~1 KB.
* LVGL draw buffers are `heap_caps_malloc`'d (2 × 320 × 20 px = 25 KB) — leave them there.
* Don't keep two copies of the listing: the worker task fills the one shared table directly.

## Known limitations

* 8-bit DAC through a ~4 kHz filter — podcasts/audiobooks sound fine, music is muffled
* One stream at a time; no queue/playlist yet (browse → tap each track)
* No TLS — plain `http://` only (a `https://` URL will fail)
* **2.4 GHz WiFi only** — the ESP32 has no 5 GHz radio, so a 5 GHz-only SSID will not appear in
  the scan list and cannot connect
* Slideshow fetches each photo on demand and decodes it inline (a 2 MB phone JPEG takes roughly
  1-2 s to come up); the previous photo stays on screen meanwhile
* PNG/BMP are still buffered (max 200 KB) — export large ones as JPEG for the slideshow
* `arduino-audio-tools`' analog output was rejected: it enables both DAC channels
