# CYD Password Vault

An offline password manager for the **ESP32-2432S028R "Cheap Yellow Display"**. Credentials are
stored **AES-256 encrypted** in `/passwords/vault.enc` on the microSD card, unlocked with a master
password typed on the touchscreen. No cloud, no accounts, no network access to the vault itself.

The device keeps persistent WiFi settings and, when it has none, raises its own access point with
an on-screen SSID/password so it can be configured from a phone.

## Hardware

| Item | Value |
| :--- | :--- |
| SoC | ESP32-WROOM-32, 4 MB flash, **no PSRAM** |
| Display | 2.8" 240×320 ILI9341-class, HSPI 55 MHz, BGR, inversion off, used **landscape 320×240** (`LCD_ROTATION 3`) |
| Touch | XPT2046 resistive, driven over **software SPI** (see below) |
| Storage | microSD on SPI — CS 5, MOSI 23, MISO 19, SCLK 18 |
| Extras | RGB LED (4/16/17), LDR (34) |

Everything board-specific lives in `include/pin_config.h` and `include/LGFX_CYD.h`, carried over
from the earlier media-player work on this branch.

## Web interface

The device serves a management UI on **port 80 in both modes** — at its LAN address when joined,
or at `http://192.168.4.1/` in AP mode. Nothing to install; it works from a phone.

| Page | What it does |
| :--- | :--- |
| `/` | unlock form, then the entry list (name, username, note preview) |
| `/new`, `/edit?id=N` | create or edit an entry: name, username, password, **notes**; the password field has a show toggle |
| `/save`, `/delete` | write or remove an entry (re-encrypts the file) |
| `/settings` | same as the display's vault settings: entry count, **change master password** (re-encrypts), **lock** |
| `/lock` | lock the vault and drop the browser session |
| `/wifi` | network mode toggle (stay an AP / rejoin the saved network), scan and join, rename/re-key the access point, forget the saved network |

### One radio at a time: WiFi or Bluetooth

BLE and WiFi share the radio *and* the heap on the ESP32, so the device runs **only one of them**
and remembers the choice in NVS. The **WiFi / Bluetooth icon** in the status bar switches modes;
it asks for confirmation because switching restarts the device.

| Mode | Radio | Web UI | Vault | Arrows |
| :--- | :--- | :--- | :--- | :--- |
| **WiFi** (default) | station + AP | on | yes | report that Bluetooth is off |
| **Bluetooth** | BLE HID keyboard | off | yes | type the credential |

In Bluetooth mode there is no network at all, so the `WiFi setup` button is hidden and the status
screen shows the pairing instructions instead of connection details.

The switch is implemented as *store + `ESP.restart()`* rather than a live teardown
(`include/radio.h`): tearing NimBLE down and bringing esp_wifi up in the same boot tends to leave
the heap fragmented and occasionally wedges the coexistence layer. A restart costs about three
seconds and guarantees the chosen radio starts from a clean heap — the vault is locked afterwards,
so the PIN (or master password) is needed again.

### Bluetooth keyboard (type a credential into another device)

The CYD also advertises itself as a **BLE HID keyboard** named after its access point
(`CYD-Vault-F0A4`), so a stored credential can be typed into a phone, tablet, TV or laptop
login box without retyping it.

- every row in the entry list carries a green **➤** arrow that sends **username → TAB → password**
- the detail screen has a green **➤** beside *each* field (username, password) to type that one
  value on its own, plus a blue **➤ user + TAB + pass** button for the whole credential — useful when
  a site asks for the fields on separate pages or the TAB lands in the wrong box
- the status screen shows `Bluetooth: advertising` / `host connected`
- pair from the host once; bonding + LE Secure Connections are used, so it reconnects by itself
- typing runs on its own task (`btkbd`), so the radio never stalls the touch UI
- the password is sent as keystrokes, so the receiving device sees it — only pair hosts you trust

Implemented on **NimBLE-Arduino** (`src/ble_kbd.cpp`) rather than the older `ESP32-BLE-Keyboard`
library, which does not build against arduino-esp32 3.x; NimBLE also needs roughly a third of the
RAM, which matters beside WiFi and the vault.

The service tree comes from the library's **`NimBLEHIDDevice`** (HID `0x1812` with HID Information,
Report Map, Control Point, Protocol Mode, input report `0x2A4D` + CCCD + report reference, boot
keyboard input `0x2A22`, plus the Device Information and Battery services). Two things that cost
real debugging time:

1. **`NimBLEDevice::createServer()` only allocates; `server->start()` registers the services.**
   Without it the host connects to a device with no services, never subscribes to the input report,
   and drops every keystroke while the firmware logs `typing … done`.
2. **No bonding.** Bond keys need NVS space this board does not spare, and a failed bond leaves the
   link unencrypted — hosts then silently discard HID reports. Pairing per connection
   (`setSecurityAuth(false, false, true)`) avoids both.

The log states what the host did, because the four failure modes look identical from the panel:

```
[BT] GATT services registered (HID 0x1812 + device info + battery)
[BT] host connected: 5c:… mtu 64 encrypted yes bonded no
[BT] host enabled notifications (subValue 0x0001)
[BT] typing 4 + TAB + 8 characters
[BT] done
```

If it says `host never subscribed to the report`, the host did not recognise the HID service; if it
says `report not delivered (subscribed no…)`, check the subscription line above it.

Two host tests guard the parts that are painful to debug on hardware:

```bash
# ASCII -> HID usage mapping against an independently written US layout table
g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
    test/host/hid_map_test.cpp src/hid_map.cpp -o /tmp/hm && /tmp/hm     # 202 checks

# the report descriptor must describe exactly the 8-byte report we send
g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
    test/host/hid_report_map_test.cpp -o /tmp/rm && /tmp/rm             # 64 bits, closed collection
```

### Reading a password off the panel

On a 320×240 panel `0/O`, `1/l/I`, `5/S` and `2/Z` are easy to misread, so in the detail view
**every run of digits is drawn in blue** (`#3BA9FF`) while letters keep the normal colour:

```
  P4ssw0rd!#2024      ->  P 4ssw 0rd!# 2024
                          ‾ in blue    ‾‾‾‾ in blue
```

`vport_recolor_digits()` builds LVGL recolour markup (`#RRGGBB text#`), doubling any literal `#`
so a password containing it cannot inject a colour command. The web editor shows the same key
next to the field. The host test feeds the generated markup back through a port of LVGL's own
`_lv_txt_is_cmd()` state machine to prove the visible text is identical and only digits are blue.

### Password generator and rotation

The new/edit form has a **⟳** button beside the password field. It asks the device for a password
rather than generating in the browser, so there is one implementation to test:

```
GET /generate?len=24&l=1&u=1&d=1&s=1   ->   {"password":"Ab3&x!Q","length":7}
```

| Option | Meaning |
| :--- | :--- |
| `len` | 8…64 characters |
| `l` `u` `d` `s` | lower, upper, digits, special (`1`/`0`, all on by default) |

`vport_generate_password()` (plain C in `vault_port.cpp`) draws from the ESP32 hardware RNG and picks
with **rejection sampling** — `rng() % n` is biased whenever `n` does not divide 2³², which is the
classic bug in hand-rolled generators. It guarantees at least one character from every selected class
and shuffles afterwards so the guaranteed characters are not stuck at the front. The special set
excludes `"`, `\` and space so a generated password survives CSV, HTML and shell round-trips.

Saving an entry whose **password changed** appends the previous value to the note as
`prev: <password>` (keeping the last two, separated by ` | `), so a rotation is not a one-way door:

```
work, main | prev: pass2 | prev: pass3
```

`VAULT_NOTE_LEN` grew from 48 to 96 for this. When a note is already long, the user's own text is
trimmed before history is dropped, and a password too long to fit is refused rather than stored
truncated. Rotation history lives inside the ciphertext like everything else.

Host tests for both:

```bash
g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
    test/host/vault_gen_test.cpp src/vault_port.cpp -o /tmp/vg && /tmp/vg      # 2632 checks
```

### Import / export

`/import` (linked from the vault page and from settings) moves entries in and out of the vault:

| Route | What it does |
| :--- | :--- |
| `GET /export.csv` | streams `name,username,password,note`, RFC 4180 quoted |
| `GET /export.json` | streams an array of `{name,username,password,note}` objects |
| `GET /import` | paste box plus the download links |
| `POST /import` | parses CSV or JSON (auto-detected) and appends, saving once |

The parsers are plain C (`src/vault_port.cpp`) and are tested on the host under ASan/UBSan:

```bash
g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
    test/host/vault_port_test.cpp src/vault_port.cpp -o /tmp/vp && /tmp/vp
```

They accept RFC 4180 quoting (`""`, commas and newlines inside quotes), CRLF, blank lines, an
optional header row, extra columns, and both `username`/`user`/`login` and `notes`/`comment` JSON
keys. Exports are **plaintext** — they are produced from the unlocked vault in RAM and should be
deleted after use. Import is capped by the vault's 64-entry limit.

The web UI now mirrors the device's own screens one-for-one: everything the touchscreen can do
can also be done from a browser, including changing the master password and switching between
AP-only and station mode.

A browser must unlock the vault itself, even when it is already open on the touchscreen: the
session is a random 64-bit token in an `HttpOnly` cookie, expiring after 10 minutes of inactivity.
Browser requests count as activity, so the 120 s auto-lock does not close the vault under you
while you are editing.

Typing into a form makes **no** requests, so a page with a session also pings `/ping` every 25 s —
purely while the tab is visible. Before that existed, spending two minutes in the new/edit form let
the vault auto-lock underneath you: the save then failed the session check, the change was silently
dropped and the login page appeared. Hiding or closing the tab stops the ping, so the auto-lock still
does its job when you walk away. If a form is submitted after the vault has locked anyway, the unlock
page now says so instead of silently discarding the edit.

> **Transport warning:** the page is plain HTTP. On a shared network the master password crosses
> the air unencrypted — use the access-point mode or the touchscreen for that. This is a LAN
> appliance, not an internet service; do not port-forward it.

## Merged binary image (`merge_bin.py`)

PlatformIO writes the bootloader, partition table, OTA selector and application as four files at four
offsets. Some tools want one image flashed at `0x0` (the Espressif Flash Download Tool, ESP32 flashing
guis, `esptool write_flash 0x0 …`). `merge_bin.py` builds that image:

```bash
pio run                       # build first, the script only merges
python3 merge_bin.py          # -> .pio/build/cyd2usb/cyd2usb-merged.bin

      offset       size  image
  0x00001000      25040  bootloader (esp32)
  0x00008000       3072  partition table
  0x0000e000       8192  OTA selector (boot_app0)
  0x00010000    2331840  application (app0)
                2397376  total (2.29 MB)

flash it with:
  esptool --chip esp32 -p <PORT> -b 460800 write_flash \
      --flash_mode qio --flash_freq 40m --flash_size 4MB 0x0 …/cyd2usb-merged.bin
```

It also runs as a **PlatformIO extra script** (`extra_scripts = merge_bin.py` in `[env]`): a
post-build action merges automatically, so `pio run` leaves a merged image next to `firmware.bin`,
and `.github/workflows/build.yml` builds and uploads that file on every tag (`v*`) — a firmware
release with the merged image attached.

The file name is **not** hardcoded in the script: each environment sets
`custom_merge_output` (here `esp32-vault-cyd.bin`) and both the hook and the CLI read it, so the name
the workflow uploads and the name the build writes cannot drift apart. Without the option the script
falls back to `esp32-vault-<env>.bin`.

### One release, one binary per platform

Names describe the hardware, not the PlatformIO environment:

| Target | Environment | Release asset |
| :--- | :--- | :--- |
| ESP32-2432S028R "Cheap Yellow Display" | `cyd2usb` | `esp32-vault-cyd.bin` |

Adding a board is three edits and no pipeline work:

1. an `[env:<name>]` section in `platformio.ini`,
2. `custom_merge_output = esp32-vault-<hardware>.bin` in that section,
3. one row in the `matrix.include` of `.github/workflows/build.yml`.

Each row builds its environment, uploads an artifact named `esp32-vault-<platform>`, and attaches its
own binary to the tag's release — so one tag publishes every platform's image side by side. The
workflow fails (rather than publishing an empty release) if the expected file is missing, which is
exactly what happened to v1.0.2 when the workflow and the build disagreed about the name.

It reads the offsets from the **built `partitions.bin`**, not from constants, so the app offset
follows the partition table (and an app that no longer fits its partition is an error, not a brick).
It also finds `boot_app0.bin` in the PlatformIO packages and refuses to write anything if two images
would overlap, then reads every region back out of the merged file to verify it.

| Option | Effect |
| :--- | :--- |
| `--env NAME` | environment (default: `default_envs` in `platformio.ini`) |
| `-o PATH` | output file (default `<build>/firmware_merged.bin`) |
| `--pad 4MB` | pad with `0xff` to a full flash (default: exact size) |
| `--esptool [PATH]` | merge with Espressif's own `esptool merge-bin` instead |
| `-v` | also print the decoded partition table |

The two modes differ only in image **headers**: plain merge keeps each image exactly as built
(a valid `0x0` image), while `--esptool` rewrites the flash-parameter byte and refreshes the appended
SHA256 the way Espressif tooling does. Both were verified against the same inputs — the `--esptool`
output is byte-identical to running `esptool merge-bin` by hand.

## Flash layout and the NVS budget

The stock `huge_app.csv` layout is used **on purpose** — `nvs` 20 KB at 0x9000, `otadata` at
0xE000, **`app0` at 0x10000**, coredump at 0x3F0000.

> Do not grow NVS by moving `app0`. It works on paper (`app0` only has to sit on a 0x10000
> boundary), but it changes the app offset, and a half-applied layout — new partition table, image
> still at the old offset — leaves the board dead with
> `image at 0x20000 has invalid magic byte (nothing flashed here?)` and
> `No bootable app partitions in the partition table`. That is a bricked-looking device for the sake
> of 60 KB of flash the firmware does not otherwise use.

NVS pressure is handled in software, where a mistake costs a log line instead of a boot:

- `radio_nvs_housekeeping()` runs at boot. When fewer than 60 entries are free it erases the
  namespaces this firmware does not own — `nvs.net80211` (WiFi credentials are kept in our own
  namespace, which is what `WiFi.persistent(false)` is for) and `cydmedia`/`cydnet` from the
  media-player firmware that used to live on this board.
- `radio_switch_to()` retries the same reclaim once if the mode write still fails, then reports it.
- The boot log accounts for the partition namespace by namespace:

  ```
  [NVS] 61 used, 241 free of 302 entries
  [NVS]   cydvault       4 entries
  [NVS]   nvs.net80211   12 entries
  [NVS]   phy            45 entries
  ```

If the device ever does not boot after a partition experiment, the way back is a full erase and a
clean rebuild — the vault is on the SD card, so nothing is lost but WiFi credentials and the radio
mode:

```bash
pio run -t fullclean && pio run -t erase && pio run -t upload
```

At boot the partition is accounted for, namespace by namespace:

```
[NVS] 61 used, 2549 free, 2610 entries (3 namespaces)
[NVS]   cydvault       4 entries
[NVS]   nvs.net80211   12 entries
[NVS]   phy            45 entries
```

## Heap budget (WiFi mode)

The ESP32 has no PSRAM here and the WiFi stack asks for roughly 90 KB *contiguous* when its
interface comes up. Two rules keep the join working:

1. **Bring WiFi up first.** `setup()` calls `WiFi.mode(WIFI_STA)` before the SD driver, LVGL and
   the screens run, so the big block is taken from an otherwise empty heap. Allocating it later
   fails with plenty of bytes free but no single block large enough.
2. **Give memory back.** LVGL draws into two 10-line buffers (12.8 KB total, not 25.6), its pool is
   32 KB, and the 16 KB entry table is `free()`d on lock rather than just wiped.

`[MEM]` lines at each boot stage plus `[WIFI] begin: heap …` make the budget visible:

```
[MEM] boot                     free 224512  largest 110580
[MEM] after WiFi.mode(STA)     free 131072  largest  44564
[MEM] after lvgl_init          free 118272  largest  38908
[MEM] after SD mount           free 110344  largest  35828
[MEM] after screens            free 108240  largest  35828
[WIFI] attempt 1/3 -> 'skynet' (heap 105912)
```

If the setup AP cannot be started for lack of memory, the device now says so and stays offline
instead of panicking inside `ieee80211_hostap_attach`.

## Why the touch panel is bit-banged

On this board the display sits on **HSPI** and the touch controller on **VSPI** — and the microSD
card is on **VSPI too**, on different pins (18/19/23 vs 25/32/39). One SPI peripheral cannot hold
two pin sets at once, so the moment the card is mounted on VSPI the touch panel stops answering.

The documented workaround (Random Nerd Tutorials covers exactly this for the CYD) is software SPI
for the touch panel, leaving VSPI entirely to the card. `src/touch_soft.cpp` does that: two 12-bit
conversions per poll, bit-banged on GPIO 25/32/39/33, requiring two agreeing samples so noise
does not register as a press.

Calibration lives in `include/pin_config.h`:

| Knob | Meaning |
| :--- | :--- |
| `TOUCH_RAW_MIN` / `TOUCH_RAW_MAX` | raw 12-bit window mapped onto the canvas |
| `TOUCH_SWAP_XY` | take screen X from the raw Y axis (landscape) |
| `TOUCH_INVERT_X` / `TOUCH_INVERT_Y` | flip an axis if it lands mirrored |

The first press after boot logs its raw values (`[TOUCH] first press: raw x=… y=…`), which is what
you tune those four numbers against.

## What the panel can and cannot do

The device is a **reader**: it unlocks, shows entries and types them. Everything that changes the
vault lives in the web UI, which needs WiFi mode.

| Action | Panel | Web UI |
| :--- | :---: | :---: |
| Unlock (PIN or master password) | ✅ | ✅ |
| Create the vault on a blank card | ✅ | ✅ |
| List / detail / reveal a password | ✅ | ✅ |
| Type a credential over BLE (➤) | ✅ | — |
| Lock the vault | ✅ | ✅ |
| Set / remove the unlock PIN | ✅ | ✅ |
| **Add / edit / delete an entry** | — | ✅ |
| **Change the master password** | — | ✅ |
| **Import / export CSV or JSON** | — | ✅ |
| Radio mode, WiFi setup | ✅ | ✅ (radio: panel only) |

### Searching the list on the panel

A search row sits under the title: tap it, type, and the list filters **as you type** — the modal
stays open while the rows behind it narrow. It matches the **name, username and note**
case-insensitively, so `hub`, `HUB` and `tHu` all find `GitHub` / `octocat`.

```
[ ✕ gitHub            ]      ← search row (✕ appears while a filter is active)
  GitHub   (octocat)   [➤]
  GitHub work          [➤]
2 of 12 entries - ✕ clears   ← footer while filtering
```

- tap ✕ on the row (or clear the field) to list everything again; locking the vault also resets it
- the footer switches from `add/edit at http://<ip>/` to `N of M entries - ✕ clears`
- the matcher lives in `vault_port.cpp` (`vport_contains_ci`) so the host test covers the traps a
  hand-written search hits: an empty needle must match everything, a NULL haystack must not crash,
  and `aaab` must match `aab` (a naive matcher restarts the needle and misses it)

The entry list shows where to go (`add/edit at http://<ip>/`), and in Bluetooth mode it says that
mode only types existing entries.

## Unlock PIN

Entering a long master password on a resistive panel is painful, so the vault can also be opened
with a **6-digit PIN** (Vault settings → `Unlock PIN`, or web `/settings`). Once a PIN exists the
unlock screen opens on a numeric keypad; `Use master password` switches back.

What is stored is `passwords/unlock.pin`:

| Offset | Field |
| --- | --- |
| 0 | `"CYDPIN01"` |
| 8 | PBKDF2 iterations (50 000) |
| 12 | salt (16) |
| 28 | IV (16) |
| 44 | HMAC-SHA256 over header‖ciphertext (32) |
| 76 | AES-256-CBC ciphertext of **the two vault keys** (64 → 80 with PKCS#7) |

The file holds the *keys*, not the master password, so no password is ever written to the card.

**A six-digit PIN is only 10⁶ candidates**, so it is deliberately hostile to guessing:

- PBKDF2-HMAC-SHA256 with 50 000 rounds per attempt (~1 s on the ESP32, ~22 s per CPU core
  elsewhere, i.e. roughly five hours of single-core work to exhaust 10⁶ PINs)
- five wrong PINs delete the file — the master password is then the only way in
- changing the master password clears the PIN (the knot holds the old keys)
- the attempt counter lives in NVS on the device, not on the removable card

If that trade-off is not acceptable for your data, don't set a PIN.

## Security design

**What it protects against:** someone who takes the SD card out of the device, or finds the file
on a backup. Without the master password the file is indistinguishable from random bytes.

**What it does not protect against:** an attacker with physical possession of the powered-on
device while the vault is unlocked, or one who can rewrite the firmware. This is a convenience
device, not a hardware security module.

| Property | Implementation |
| :--- | :--- |
| Cipher | AES-256-CBC, PKCS#7 padding, **fresh random IV on every save** |
| Key derivation | PBKDF2-HMAC-SHA256, 12,000 iterations, 16-byte random salt per vault |
| Key split | 64 bytes from PBKDF2 → 32-byte AES key + 32-byte HMAC key |
| Password check | a fixed test block is encrypted with the vault key and stored as a **verifier**; unlock decrypts it and compares. If it is not exactly the expected plaintext, the master password is wrong |
| Integrity | HMAC-SHA256 over **everything except the MAC field itself** (`magic..iv` + `verifier` + ciphertext), so a truncated or tampered file is rejected. A save immediately re-reads the file and re-verifies the MAC (`[VAULT] self-check ok`), and an unlock does the same before decrypting |
| Memory | decrypted entries live only in RAM, wiped with `volatile` writes on lock; keys wiped on lock; auto-lock after **120 s** without touch |
| On screen | password fields masked; entry passwords masked until **Reveal** is tapped |
| Stored elsewhere | nothing — no copy of the master password, and NVS holds only WiFi settings |

A wrong master password is rejected at the HMAC stage, so a corrupted or truncated file never
reaches the decoder.

### File format (`/passwords/vault.enc`)

```
[0]  magic      8   "CYDPWM02"  ("01" files are still readable and upgrade on next save)
[8]  iterations 4   PBKDF2 rounds (LE)
[12] salt      16   random, written once at creation
[28] iv        16   random, new on every save
[44] hmac      32   HMAC-SHA256 over bytes 0..91 + ciphertext
[76] verifier  16   AES-256-CBC of the fixed test block, with an IV derived from the MAC key
[92] ciphertext     AES-256-CBC(PKCS#7) of "name<TAB>user<TAB>pass<TAB>note" lines
```

The verifier is a second derived IV (HMAC of a constant) so the data IV is never reused.

## First run

1. Insert a FAT32 microSD card. `/passwords` is created automatically.
2. Power up. With no WiFi configured the device shows:

```
   No network configured.

   Join this access point:
       SSID:  CYD-Vault-8F3A
       Pass:  K7M4QPX2

   Then open  http://192.168.4.1/
```
3. Join that AP from a phone, open the URL, pick your network from the scanned list, enter the
   password, save. The device reboots and joins as a client.
4. Tap **Vault**, choose a master password (twice, minimum 6 characters). The vault file is
   created immediately, empty.
5. **+** adds an entry: name, username, password, note.

Once configured, the status screen shows the joined SSID, IP, gateway, channel and RSSI, and it
refreshes itself as the address changes.

### WiFi setup screen

**WiFi setup** on the status screen opens a menu with both paths, so the web portal is optional:

| Row | What it does |
| :--- | :--- |
| AP name | rename the setup access point |
| AP password | re-key it (8+ characters); the AP restarts immediately |
| Stay in AP mode | toggle: stay an access point even though a network is saved / rejoin the saved network |
| Join a network | scan, pick an SSID, type the password, connect |
| Forget network | delete the saved credentials and raise the AP again |

### What is remembered across reboots

Everything is in NVS (namespace `cydwifi`), so a power cycle keeps the device configured:

| Key | Written when | Effect at boot |
| :--- | :--- | :--- |
| `ssid` / `pass` | **only after a join succeeds** | the stored network is joined automatically (3 attempts) |
| `verified` | with a successful join | marks the stored network as proven working |
| `aponly` | "AP mode" toggle, or a successful join (cleared) | skip the station connection and stay an access point |
| `apssid` / `appass` | AP name / AP password edits (or generated once) | the setup AP comes up with those credentials |

A **failed** join changes nothing: the attempt is made with the new details held in RAM, and on
failure the previous configuration is restored and the setup AP returns — so a mistyped password
never replaces a network that was working. The log makes it explicit:

```
[NVS] stored network 'skynet' (verified) - reusing it      <- boot
[NVS] saved network 'skynet' (reused on next boot)         <- after a successful join
[NVS] AP credentials loaded: 'CYD-Vault-8F3A' / 'K7M4QPX2' <- boot
[NVS] AP credentials saved: 'Vault-Desk' / 'M4KX9TRA'      <- after an AP edit
```

Renaming the AP re-keys it in place: `softAP()` is restarted with the new credentials, but the web
server is not re-registered (doing that used to attach the same handlers twice).

## Using it

| Screen | What it does |
| :--- | :--- |
| Status | AP instructions, or SSID / IP / gateway / channel / RSSI |
| WiFi setup | AP name/password, AP-only toggle, join a network, forget |
| Unlock | master password; also creates the vault when none exists |
| Entries | list with **+** add, **⚙** vault settings, **X** lock |
| Entry | name, username, masked password (**Reveal**), note, then **Reveal / Edit / Delete** |
| New entry | tap a field to type; **Save** encrypts and writes the file |
| Edit entry | same screen as New, prefilled; **Save** updates the entry |
| Vault settings | entry count, **Change master password**, **Lock vault** (also on the web at `/settings`) |

The vault re-locks itself after two minutes without touch input, and the master password is
cleared from the text field as soon as it is used.

## Build & flash

```bash
pio run                 # env cyd2usb (or -e cyd)
pio run -t upload
pio device monitor -b 115200
```

Expected boot log:

```
=== CYD password vault ===
[SD] mounted, 7623 MB, type 2
[SD] created /passwords
[WIFI] AP 'CYD-Vault-8F3A' pass 'K7M4QPX2'
[WIFI] stored ssid 'skynet' (configured)
[TFT] 320x240
[UI] ready
[WIFI] attempt 1/3 -> 'skynet'
[WIFI] connected 192.168.86.42, gw 192.168.86.1, RSSI -61, ch 6
```

```
RAM:   30.0% (98,228 / 327,680)     static DRAM ~98 KB of the ~122 KB usable
Flash: 56.2% (1,767,983 / 3,145,728)
```

## Layout

| File | Role |
| :--- | :--- |
| `include/pin_config.h` | CYD pin map, rotation, touch axis correction |
| `include/LGFX_CYD.h` | LovyanGFX panel + XPT2046 configuration |
| `include/vault.h`, `src/vault.cpp` | SD storage, PBKDF2/AES/HMAC, encrypted file I/O |
| `include/wifi_portal.h`, `src/wifi_portal.cpp` | NVS credentials, STA connect, AP setup portal, on-device scan/join, AP credential editing |
| `include/web_ui.h`, `src/web_ui.cpp` | HTTP management interface (vault + network), session cookie |
| `src/main.cpp` | LVGL UI and task wiring |

## Notes and limits

* **Keep a backup of `vault.enc` plus the master password.** There is no recovery path: losing the
  password means losing the entries, by design.
* Static DRAM is the binding constraint (~122 KB usable here, not the 320 KB that PlatformIO's
  "RAM %" implies). Big tables go on the heap; only one entry table exists, `calloc`'d (16 KB).
* Everything that can block — WiFi association, SD I/O, PBKDF2 — runs off the LVGL task, and no
  LVGL object is freed from inside its own event handler (`lv_obj_del_async`).
* The setup portal is plain HTTP on the device's own access point: a phone talks to it directly,
  so there is no third party on the path.
* Changing the master password re-encrypts the vault: a fresh salt, fresh keys and a fresh IV are
  generated and the whole file rewritten; if the write fails the previous key is restored so the
  vault keeps opening with the old password.
* Not implemented yet: search, categories, import/export.
* A web unlock also leaves the vault open on the touchscreen (one vault, one state). The session
  cookie controls *web* access only.
* The crypto path is compile-verified only — the first real unlock on hardware is the test.
