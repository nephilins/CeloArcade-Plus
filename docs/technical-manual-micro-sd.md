# Technical Manual — SPI microSD on CeloArcade (Classic ESP32)

Construction, electronic interconnection, ports/addresses and operation guide for the
**`openspec/changes/add-micro-sd-support`** upgrade (microSD card for ROMs + `.srm` battery saves).

> Scope of this version: **classic ESP32 only** (DevKit/D1 Mini, e.g. ESP32-D0WDQ6).
> On the other chips from the README (C3/S3/S2/C6) the firmware compiles and runs, but
> SD stays disabled and storage remains on the internal LittleFS (fallback).

---

## 1. Materials

| Item | Description |
|---|---|
| Board | Classic ESP32 DevKit 4 MB (CP2102 or CH340) |
| Module A (reference) | **MH-SD Card Module**, 8 pins, AMS1117 3.3 V regulator |
| Module B (alternative) | 6-pin microSD module with AMS1117 + 74HC4050 |
| Card | microSD **FAT32 up to 32 GB** (8–32 GB, class 4+ recommended) |
| Cables | Male–female jumper wires (≥7) and breadboard (optional) |
| Power supply | Direct PC USB port (no hub) **or** 5 V/2 A charger — see §3.3 |
| Tool | Multimeter (measurements in §4) |

## 2. Electrical overview

```
                        Classic ESP32 (DevKit)          microSD module
  ┌───────────────────────────────────────────┐    ┌────────────────────────┐
  │ 5V ───────────────────────────────────────┼────┤ VCC(5V)                │
  │ GND ──────────────────────────────────────┼────┤ GND                    │
  │ GPIO18 (VSPI SCK) ────────────────────────┼────┤ CLK / SCK              │
  │ GPIO23 (VSPI MOSI) ───────────────────────┼────┤ MOSI / SI              │
  │ GPIO19 (VSPI MISO) ───────────────────────┼────┤ MISO / SO              │
  │ GPIO5  (CS) ──────────────────────────────┼────┤ CS                     │
  │ GPIO2  LED_BUILTIN (status, do not touch) │    │ AMS1117 → 3.3 V → card │
  │ GPIO0  BOOT (Wi-Fi reset 3 s, do not touch)│    └────────────────────────┘
  └───────────────────────────────────────────┘
        SPI 8 MHz (SD.begin) · FAT32 · /roms and /saves folders
```

The bus is the ESP32 **hardware VSPI** (`SPIClass` default for the `esp32` variant:
SCK=18, MISO=19, MOSI=23) with **CS=GPIO5** passed to `SD.begin(5, …)`.
Configured speed in the firmware: **8 MHz** — plenty, since the real bottleneck is
Wi-Fi/HTTP streaming in 2 KB chunks when serving a ROM.

## 3. Golden rules (electrical safety)

### 3.1 Signal voltage

- ESP32 GPIOs are **3.3 V and do not tolerate 5 V**. Fortunately the host here is
  already 3.3 V: MOSI/SCK/CS come out at 3.3 V and the card's MISO is also 3.3 V.
  **No level shifter is needed** on module A.
- Module B's 74HC4050 is a **unidirectional buffer** meant for 5 V hosts
  (Arduino Uno etc.). Powered at 3.3 V by the AMS1117, it merely re-drives the
  ESP32's 3.3 V signals. It works, but **measure first** (§4.2): some variants power
  the buffer from 5 V and would return 5 V to the card.

### 3.2 Module power — the classic mistake

- Connect the module's **5V/VCC pin to the DevKit's 5V pin** (USB rail).
- **Never** power the module's `VCC` from the ESP32's `3V3` pin: the AMS1117 has
  ~1.1–1.3 V dropout; 3.3 V in would become ~2.1 V at the card (failure/brownout).
- On **module A**, the `3V3` pin is a regulator **output**: leave it **unconnected**.
  Never apply 5 V to that pin and never connect module 5V and 3V3 at the same time.
- Module A's two GND pins are equivalent (breadboard convenience).

### 3.3 Power supply

ESP32 with Wi-Fi + card reading/writing has current peaks. An **unpowered USB hub**
already caused a brownout reboot loop on this board (USB disappears/returns every
~1 s, with the firmware stopping right after filesystem mount). Use a **direct PC
USB port** or a **5 V/2 A charger**. A hub is OK only with its own ≥2 A supply.

### 3.4 GPIO5 (CS) is a strapping pin

Do not hold GPIO5 low during reset (the module keeps CS high at rest via its
on-board pull-up). Do not connect anything that forces CS low at power-up.

## 4. Module identification (before connecting to the ESP32)

### 4.1 Module A — MH-SD (8 pins)

1. Power **only** the `5V` pin (5.0 V) and one `GND`, with or without a card.
2. Measure the `3V3` pin against GND: it should read **~3.3 V** (AMS1117 output).
   If it reads ~5 V, the board is not what was expected — **do not connect it** to
   the ESP32 and re-check the module.
3. Power everything off before fitting jumpers.

### 4.2 Module B — 6 pins (AMS1117 + 74HC4050)

1. Power `VCC` with 5.0 V and `GND`.
2. With a jumper, apply 3.3 V to `SCK` (or `SI`) and measure on the card side of
   that signal: it must read **~3.3 V**. If it reads ~5 V, that variant's buffer is
   powered from 5 V — **do not use it in this project** (use module A).

## 5. Final wiring

### 5.1 Module A — MH-SD (reference)

| ESP32 (DevKit) | Module A | Function |
|---|---|---|
| 5V | 5V (VCC) | AMS1117 supply |
| GND | GND | Ground |
| GPIO18 | CLK | SPI clock |
| GPIO23 | MOSI | Data ESP → card |
| GPIO19 | MISO | Data card → ESP |
| GPIO5 | CS | Chip select |
| — | 3V3 | **Do not connect** (regulator output) |

### 5.2 Module B — 6 pins (alternative)

| ESP32 (DevKit) | Module B | Function |
|---|---|---|
| 5V | VCC | AMS1117 supply |
| GND | GND | Ground |
| GPIO18 | SCK | SPI clock (= CLK) |
| GPIO23 | SI | Data ESP → card (= MOSI) |
| GPIO19 | SO | Data card → ESP (= MISO) |
| GPIO5 | CS | Chip select |

The firmware is identical for both modules — only the silkscreen pin names differ.

## 6. microSD card: format and layout

1. Format on the PC as **FAT32** (macOS: Disk Utility → MS-DOS FAT; Windows: standard
   format up to 32 GB). **Never format from the web UI** — the firmware never formats.
2. Layout created automatically by the firmware on mount (no need to create by hand):

```
Card (FAT32 root)
├── roms/     ← .nes / .sfc / .smc (optional .gz, as with current uploads)
└── saves/    ← automatically generated per-game .srm (e.g. zelda.nes.srm)
```

3. You can also drag ROMs into `/roms` with the card in a PC reader — they appear on
   the TV games screen (grid or list view, with instant search) on the next listing.
   ROMs sent through the UI go to the card while it is mounted.

## 7. Firmware: build and flashing

Reference environment used for validation: **PlatformIO 6.1/6.2 + espressif32 6.2.0**
(arduino-esp32 core 2.0.8). Minimal layout (`src/main.cpp` is `CeloArcade.ino` and
`web_assets.h` sits alongside it):

```ini
# platformio.ini (adjust upload_port to your port, see §8)
[env:esp32dev]
platform = espressif32
board = esp32dev
framework = arduino
board_build.partitions = partitions.csv
monitor_speed = 115200
upload_speed = 460800
upload_port = /dev/cu.usbserial-0001
```

```bash
pio run                 # builds (expected: Flash ≈76% of the app partition)
pio run -t upload       # flashes bootloader + partitions + app (hash verified)
pio device monitor -b 115200   # serial log: "[SD] microSD mounted..." or fallback
```

Quick board/port check with PlatformIO's esptool
(`~/.platformio/packages/tool-esptoolpy/esptool.py`):

```bash
python3 esptool.py --port /dev/cu.usbserial-0001 chip_id   # ESP32-D0WDQ6, MAC...
python3 esptool.py --port /dev/cu.usbserial-0001 flash_id  # Detected flash size: 4MB
```

If you edit `web/*.html` or `web/*.js`, regenerate `web_assets.h`:
Windows → `build_assets.ps1`; macOS/Linux → gzip level 9 (mtime 0) in the same
format (see `build_assets.ps1` as the specification).

## 8. Ports, addresses and hardware map

### 8.1 Serial port (USB)

| System | Typical port | USB chip | VID:PID | Baud rates |
|---|---|---|---|---|
| macOS | `/dev/cu.usbserial-0001` | CP2102 | `10C4:EA60` | upload 460800 · monitor 115200 |
| Linux | `/dev/ttyUSB0` | CP210x/CH340 | — | same |
| Windows | `COM3`…`COM9` | CP210x/CH340 | — | same |

### 8.2 Network/IP (HTTP port 80)

| Access | Address |
|---|---|
| Initial AP (no password) | SSID `CELOARCADE` → **http://192.168.4.1** (`/wifi` = setup) |
| After configuring home Wi-Fi | Default static IP **192.168.1.200** or **http://celoarcade.local/** (mDNS) |
| Controller (phone) | `/controle`, `/c` |
| ROM upload by phone | `/rom` |
| WebSocket (pads/relay) | `/ws` |

### 8.3 Relevant HTTP endpoints

| Method/Route | Function |
|---|---|
| `GET /api/info` | AP/STA mode, SSID, IP and active **`backend` (`sd`/`littlefs`)** |
| `GET /api/roms` | Listing of the **active backend** + `backend`, `total`, `used`, `free` |
| `POST /api/roms?name=&gz=` | Upload (binary body) to the active backend |
| `GET /api/roms/file?name=` | Download/stream of the ROM (honors `.gz`) |
| `POST /api/roms/delete?name=` | Deletes ROM from the active backend |
| `GET /api/saves?name=<rom>` | Reads `<rom>.srm` (404 if absent) |
| `POST /api/saves?name=<rom>` | Writes `.srm` (max **512 KiB**, temp file + rename) |
| `POST /api/saves/delete?name=<rom>` | Deletes the `.srm` |
| `GET /api/saves/base?name=<rom>` | Reads the cached emulator-SRAM base offset for that ROM (404 if absent) |
| `POST /api/saves/base?name=<rom>` | Stores the discovered base offset (digits, ≤16 bytes) |
| `GET /api/scan` · `POST /api/wifi` | Wi-Fi setup |

### 8.4 Flash memory map (4 MB — `partitions.csv`, unchanged)

| Partition | Offset | Size | Use |
|---|---|---|---|
| nvs | `0x9000` | `0x5000` (20 KB) | Preferences (saved Wi-Fi) |
| otadata | `0xE000` | `0x2000` (8 KB) | OTA/A-B |
| app0 | `0x10000` | `0x170000` (1.44 MB) | Firmware (~76% used) |
| spiffs (LittleFS) | `0x180000` | `0x280000` (2.5 MB) | Fallback: `/r/` ROMs, `/saves/` saves |

With a card mounted, ROMs/saves live on the card and the internal partition is the
reserve. The SD is accessed via VFS at mountpoint `/sd` (firmware logical paths:
`/roms`, `/saves`).

### 8.5 GPIOs in use

| GPIO | Use | Notes |
|---|---|---|
| 18 | SD SCK | VSPI clock |
| 23 | SD MOSI | VSPI MOSI |
| 19 | SD MISO | VSPI MISO |
| 5 | SD CS | Also a strapping pin — see §3.4 |
| 2 | Onboard LED | Status (blinks in AP mode) |
| 0 | BOOT | Hold 3 s = erase saved Wi-Fi and return to AP |

## 9. Operation

- **Boot with card** → log `[SD] microSD mounted: …` + `[FS] Backend ativo: sd`.
  The TV shows `microSD X / Y GB` in the storage meter (top-right, after HOME).
- **Boot without card (or invalid)** → `littlefs` backend, behavior identical to the
  original firmware (ROMs in `/r/`, up to 2.5 MB; saves in `/saves/` on flash).
- **Inserting the card later** → the next ROM listing retries the mount once; if it
  mounts, the listing switches to the card's ROMs (internal ones are **not erased**,
  they just leave the listing while the SD is active).
- **Saves**: opening a game with an `.srm` restores its progress; during play the save
  is re-written with debounce (NES) / every 5 s and on exit (SNES); exiting via HOME,
  `START+SELECT` (1 s), phone (`CMD:HOME`) or closing the tab triggers the final flush.
  Limits: NES = fixed 8 KB; SNES = up to 512 KiB accepted by the server.
- **SNES save load**: the first launch of an SNES game discovers the emulator SRAM
  location in the background (export at ~1.5 s) and stores it on the card
  (`/saves/.celo-base-*.txt`), so later launches in any browser (even incognito)
  copy the save directly into SRAM without resetting the emulator — this avoids a
  known freeze when loading files in some games (e.g. A Link to the Past with this
  core). If a launch still freezes when loading a save, close the game and reopen it
  once — the discovered base is then reused. The copy is verified by re-exporting;
  on mismatch it safely falls back to the core's standard load path and re-discovers.
- **Temporary files**: `.tmp` saves are a normal residue of an interrupted write —
  the previous valid `.srm` is never touched until the temp file is complete
  (atomic rename).

### 9.1 Two independent stations (2 screens + up to 4 phones)

Each connected screen becomes a **station** (the home screen footer shows
`SCREEN 1` / `SCREEN 2`, assigned lowest-free on connect). Each station has its
own local P1/P2: station 1 takes the 1st/2nd phones, station 2 the 3rd/4th.
Pairing is per station — open the screen, then scan **that screen's** QR code
(the QR encodes `?station=<n>`, and the phone chip shows e.g. `SCREEN 2 • PLAYER 1`);
plain `/controle` links without the parameter pair FIFO-style (station 1 first).

Isolation rules:

- Phone inputs, the red `HOME` button, NES/SNES layout switching, vibration and
  the ROM-upload relay only affect **that phone's station** — the other screen's
  game keeps running untouched. Language and game-library updates stay global.
- A 5th phone (or a phone scanning a full station's QR) is a **spectator**: it
  connects but controls nothing until it reconnects after a slot frees.
- Closing a screen releases its phones back to spectator; closing a phone frees
  only its local slot. Phones never migrate between stations mid-game.
- A **third screen** gets no station yet (footer shows `SCREENS FULL`): it can
  still browse and play locally/Bluetooth, but receives no phone controllers
  and does not displace an active station. Waiting screens are queued in
  connection order and **promoted automatically** (footer switches to
  `SCREEN 1`/`SCREEN 2`, no reload needed) when a station screen closes.

Known limitation: battery saves are keyed by ROM name in shared storage, so
playing the **same ROM on both stations at once** can overwrite each other's
`.srm` (last autosave wins). Play different games per station.

Testing caveat — two browsers on the **same PC**: a Bluetooth/USB gamepad pairs
with the PC operating system, so **both** browser windows see the same gamepad
via the Gamepad API (each page polls locally; the ESP never sees BT inputs).
The window in the background has its animation loop throttled, so the gamepad
appears to control only the focused browser; clicking the other window makes
it respond there too, in parallel with that station's QR phone pad. This is
expected behaviour of the shared-OS-device setup, not cross-station leakage.
For clean two-station tests use two separate devices (tablet/phone) or one
gamepad per screen.

## 10. Troubleshooting

| Symptom | Likely cause | Action |
|---|---|---|
| Reboot loop ~1 s, USB disappears/returns | Brownout (unpowered hub / weak cable) | Direct USB port or 5 V/2 A charger; short cable |
| Log `[SD] not mounted`, backend littlefs | Wiring, CS, power or format | Check §5 table; power from the 5 V pin (§3.2); FAT32 ≤32 GB card; try another card |
| Card mounts but listing is empty | ROMs outside `/roms` or wrong extensions | Use `.nes/.sfc/.smc` in the `/roms` root |
| Save does not restore | Game without battery RAM, or interrupted flush | Test with a battery-save title; exit via HOME and wait ~1 s before closing the tab |
| SNES game freezes (black screen) when loading a save | Known core reset interaction (see §9) | Close the game and reopen it once so the cached SRAM base is used |
| Large SNES ROM takes a while to open | Normal: Wi-Fi download + SPI read | Wait; the bottleneck is HTTP, not the card |
| Board does not enter download mode to flash | GPIO5/CS held low, weak hub supply | Disconnect the module to flash; flash on direct power |

## 11. Final assembly checklist

- [ ] §4 measurements done on both modules (3.3 V confirmed, 5 V never on the 3V3 pin)
- [ ] Jumpers correct: 5V→5V, GND→GND, 18→CLK/SCK, 23→MOSI/SI, 19→MISO/SO, 5→CS
- [ ] FAT32 ≤32 GB card formatted on the PC, inserted in the module
- [ ] Direct power (no unpowered hub) connected; firmware flashed (§7)
- [ ] Serial log shows `[FS] Backend ativo: sd` (active backend: SD)
- [ ] TV lists the card's ROMs and the meter shows capacity in GB
- [ ] Battery game (NES/SNES): progress persists after exiting and relaunching

---

*Related: `openspec/changes/archive/2026-12-18-add-micro-sd-support/` (proposal, specs, design, tasks) · README §"microSD Expansion".*
