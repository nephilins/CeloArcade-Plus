# Celo Arcade - PLUS
Offline NES & SNES Retro Mini Console on ESP32 (4MB+) + microSD card (32GB)

Turn any **ESP32 board with 4MB+ Flash** (**ESP32-C3 SuperMini**, **ESP32-S3 SuperMini / Zero**, **ESP32-S2 Mini**, **ESP32-C6 SuperMini**, or **Classic ESP32 DevKit / D1 Mini**) — with **zero wires, no soldering, and no external components** — into a **100% offline retro console** for **Nintendo (NES)** and **Super Nintendo (SNES)**. Open it in any Smart TV or PC browser and play using **smartphones as wireless controllers** or **Xbox / PlayStation / USB gamepads**, with built-in **English & Portuguese (`EN` / `PT`)** language switching and full gamepad navigation across every screen! An optional **microSD card (classic ESP32, up to 32 GB)** expands the game library beyond the internal 2.5 MB and stores per-game battery saves (`.srm`) — see [microSD Expansion](#microsd-expansion-optional--classic-esp32-only).

<p align="center">
  <img src="docs/tela-inicial.png" alt="Celo Arcade Home Screen" width="760">
</p>

> [!IMPORTANT]
> **NO GAMES / ROMS ARE INCLUDED IN THIS REPOSITORY OR FIRMWARE.**
> For copyright reasons, Celo Arcade ships empty. You must provide **your own legally obtained ROM files** and place them in the `roms/` folder (or upload them from your PC or smartphone).

---

## Supported Nintendo Consoles

Both emulators run **100% offline directly from the ESP32 Flash** (no internet required) and render in the **original 4:3 aspect ratio** (never stretched on 16:9 TVs):

| Console | Supported Formats | Local Folder (`roms/`) | Emulator Core |
| :--- | :--- | :--- | :--- |
| **Nintendo Entertainment System (NES)** | `.nes` | `roms/Nintendo (NES)/` | *JSNES* (~22 KB gzip) |
| **Super Nintendo (SNES)** | `.sfc`, `.smc` | `roms/Super Nintendo (SNES)/` | *Snes9x 2005 JS* (~204 KB gzip) |

---

## Supported ESP32 Boards (4MB+ Flash)

Celo Arcade automatically detects your ESP32 chip at compile time and configures the onboard LED and `BOOT` reset button:

| Board / Family | Flash Required | Onboard LED | `BOOT` Reset Button | Arduino IDE Board |
| :--- | :---: | :---: | :---: | :--- |
| **ESP32-C3 SuperMini** *(tested)* | 4 MB+ | `GPIO 8` (active LOW) | `GPIO 9` | `ESP32C3 Dev Module` |
| **ESP32-S3 SuperMini / Zero** | 4 MB+ | `LED_BUILTIN` / `GPIO 48` | `GPIO 0` | `ESP32S3 Dev Module` |
| **ESP32-S2 Mini** | 4 MB+ | `GPIO 15` | `GPIO 0` | `ESP32S2 Dev Module` |
| **ESP32-C6 SuperMini** | 4 MB+ | `GPIO 15` | `GPIO 9` | `ESP32C6 Dev Module` |
| **Classic ESP32 (WROOM / D1 Mini)** | 4 MB+ | `GPIO 2` | `GPIO 0` | `ESP32 Dev Module` |

> **microSD support:** currently available **only on Classic ESP32** (SPI module, up to 32 GB FAT32). On C3/S3/S2/C6 the firmware automatically uses the internal LittleFS for ROMs and saves.

---

## Step-by-Step Setup & Usage Guide

### Step 1 — Flash the Firmware (Arduino IDE)

1. Install **Arduino IDE** (2.x recommended).
2. In **File → Preferences**, add the Espressif board manager URL to *Additional Boards Manager URLs*:
   ```
   https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```
3. In **Tools → Board → Boards Manager**, install **esp32** (by Espressif Systems).
4. Clone or download this repository and open [`CeloArcade.ino`](CeloArcade.ino).
5. Configure **Tools**:
   - **Board**: select your ESP32 board (e.g., `ESP32C3 Dev Module`)
   - **USB CDC On Boot**: `Enabled` *(recommended for C3/S3/C6 USB Serial logs)*
   - **Partition Scheme**: `Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)` *(required — firmware + NES & SNES cores use ~1.40 MB)*
   - **Port**: select your ESP32 COM / `/dev/ttyACM*` port
6. Click **Upload**.

> **Zero external libraries** and **no SPIFFS/LittleFS upload required** — everything is gzip-compressed inside `web_assets.h` (~257 KB total).

---

### Step 2 — First Boot & Wi-Fi Setup

<p align="center">
  <img src="docs/config-wifi.png" alt="Celo Arcade Wi-Fi Setup Screen" width="420">
</p>

1. Power on your ESP32 (USB charger, PC, or your TV's USB port).
2. Connect your phone or PC to the **`CELOARCADE`** Wi-Fi network *(open, no password)*.
3. Open your browser and navigate to:
   ```
   http://192.168.4.1
   ```
4. Pick your **2.4 GHz home Wi-Fi**, enter the password (using mouse/touch or the built-in **gamepad virtual keyboard**), and set a fixed IP (e.g., `192.168.1.200`) — or click **USE DIRECT AP MODE** to play offline without a router.
5. After reboot (~5 seconds), open `http://192.168.1.200/` or `http://celoarcade.local/` on your Smart TV or PC.
6. **Language Switcher**: select **`LANGUAGE: ENGLISH` / `IDIOMA: PORTUGUES`** right on the Home screen — it automatically syncs across the TV, phone controller, and Wi-Fi page.
7. **Wi-Fi Reset**: hold the onboard **`BOOT`** button for **3 seconds** until the LED flashes rapidly to clear Wi-Fi credentials and return to AP mode.

---

### Step 3 — Connect Your Controllers (Smartphone, Xbox / PS / USB, or Keyboard)

<p align="center">
  <img src="docs/controle-celular.png" alt="Mobile Virtual Controller in SNES Mode" width="640">
</p>

- **Smartphone Virtual Controller (`/controle` or `/c`)**:
  - From the Home screen, open **CONNECT CONTROLLER** and scan the QR Code with up to **2 smartphones** (`PLAYER 1` blue, `PLAYER 2` pink).
  - Layout automatically switches between **NES** and **SNES** (`X`, `Y`, `A`, `B`, `L`, `R`, `START`, `SELECT`).
  - Tap the red **`HOME`** button anytime to close the running game and return to the Home screen.
- **Two independent stations (2 screens + up to 4 phones)**:
  - Open the home page on a second tablet/TV as well — it becomes **SCREEN 2** (the footer shows the number; the first screen is SCREEN 1).
  - Each screen's QR Code is station-specific: scan **that screen's** QR with its phones (1st/2nd phone → SCREEN 1 PLAYER 1/2, 3rd/4th → SCREEN 2 PLAYER 1/2; the phone chip confirms e.g. `SCREEN 2 • PLAYER 1`). Plain `/controle` links without the QR keep the old connection-order pairing.
  - Stations are fully independent: inputs, `HOME`, and NES/SNES layout switching affect only that station's game — two different games can run at once.
  - Extra phones are **spectators** (connected, controlling nothing) until a slot frees and they reconnect; a third screen shows **SCREENS FULL**, can browse/play locally, and is promoted to a vacant station automatically when one frees up.
  - Caveat: playing the **same ROM on both stations** shares one battery save per game — the last autosave wins.
- **Xbox / PlayStation / Switch Pro / 8BitDo / USB Gamepads**:
  - Pair up to **2 Bluetooth or USB controllers** directly to your **PC or Smart TV** (uses the browser's native *Gamepad API* — works even mixed: e.g., P1 Xbox + P2 Phone!).
  - **Exit running game**: hold **`START + SELECT`** for ~1 second.
- **PC Keyboard**:
  - **P1**: Arrow keys, `X` (A), `Z` (B), `S` (X), `A` (Y), `Q` (L), `W` (R), `Enter` (Start), `Right Shift` (Select), `Esc` (Exit).
  - **P2**: `I/J/K/L`, `U` (A), `H` (B), `O` (X), `N` (Y), `P` (L), `M` (R), `B` (Start), `V` (Select).

---

### Step 4 — Add Your Own Games (ROMs)

<p align="center">
  <img src="docs/add-game-modal.png" alt="Add Game Modal with Phone QR Code and PC Import" width="760">
</p>

Place your own legally obtained ROM files into the `roms/` folder:

```text
roms/
├── Nintendo (NES)/          # .nes files
└── Super Nintendo (SNES)/   # .sfc and .smc files
```

**With a microSD card (classic ESP32):** you can also copy ROM files directly into the card's `/roms` folder (`FAT32`) from your PC card reader — they appear in the grid on the next refresh. Uploads from the methods below are stored **on the card** while it is inserted (otherwise on the internal flash).

Then open **GAMES** → press **`Y`** (or click **`+ ADD`**) and choose any method:
1. **From Smartphone (QR Code `/rom` — best for Smart TVs)**: scan the QR Code shown on the left side of the modal, select a `.nes` / `.sfc` / `.smc` file on your phone, and it streams over Wi-Fi through the ESP32 straight to the TV!
2. **Import Entire `roms/` Folder (PC — 1 click)**: click **`IMPORT roms/ FOLDER (PC)`** and select your local `roms/` folder.
3. **Individual Files or Drag & Drop (PC)**: click **`CHOOSE FILE (PC)`** or drag and drop ROM files anywhere onto the browser window.

---

### Step 5 — Browse, Play & Manage Storage

<p align="center">
  <img src="docs/menu-jogos.png" alt="Celo Arcade Cartridge Grid & Storage Bar" width="760">
</p>

- **Cartridge Grid or Compact List**: toggle between the retro cartridge grid and a dense list view (one row per game: `NES`/`SNES` badge, title, size, play/delete) with the **`☰ LIST` / `▦ GRID`** button in the header — the choice is saved in the browser and the grid remains the default. The list is the fast way to browse large microSD libraries: `D-Pad ↑↓` moves row by row, `←→` jumps 10 at a time. In both views navigate with `D-Pad / Left Stick`, switch categories (`ALL` / `NES` / `SNES`) with **`L` / `R`**, and press **`A`** to play in crisp **4:3** original aspect ratio.
- **Instant Search**: type in the header search field (or press **`/`** on a physical keyboard) to filter the library instantly, combined with the active category. Matching is case- and accent-insensitive (`pokemon` finds *Pokémon*) and also matches raw file names (tags like `(USA)`), with a result count, a `×` clear button, and a "no game found" state with clear-search. Typing never triggers game actions; **`Enter`/`Esc`** returns focus to navigation. *(Search typing requires a physical keyboard/mouse — gamepad and phone controllers browse the filtered results.)*
- **Storage Meter**: at the top-right, after **HOME**, the meter displays used space per console (red = NES, purple = SNES) and estimates how many more games fit. It reflects the **active backend**: internal flash (`2.5 MB` total) or `microSD X / Y GB` when a card is mounted.
- **Delete Games Anytime**: highlight any cartridge/row and press **`X`** (or click **DELETE**) to free up space for new games (deletes from the active backend — the card when mounted, otherwise the internal flash).

<p align="center">
  <img src="docs/games-list-search.png" alt="Celo Arcade List View with Instant Search" width="760">
</p>

---

## Project Structure

```text
CeloArcade/
├── CeloArcade.ino            # Multi-ESP32 firmware (Wi-Fi, HTTP, WebSocket, ROM Relay, mDNS, OTA, microSD + battery saves)
├── web_assets.h              # Gzip-compressed web UI + NES & SNES emulators (~257 KB)
├── build_assets.ps1          # PowerShell script to rebuild web_assets.h after editing web/
├── roms/                     # Local folder for your own ROMs (ROM files are gitignored)
│   ├── Nintendo (NES)/
│   ├── Super Nintendo (SNES)/
│   └── README.md
├── web/
│   ├── tv.html               # TV/PC UI + NES/SNES emulators (4:3) + grid/list library + instant search + storage meter (internal/microSD) + battery saves + Gamepad API
│   ├── pad.html              # Mobile virtual controller (NES/SNES) + /rom upload screen
│   ├── wifi.html             # Wi-Fi setup with full gamepad navigation & virtual keyboard
│   ├── nes.min.js            # NES emulator core (JSNES)
│   └── snes.min.js           # SNES emulator core (Snes9x 2005 JS)
├── docs/                     # English screenshots used in this README
│   └── technical-manual-micro-sd.md  # Technical manual: microSD wiring, GPIO/port/IP maps, troubleshooting
├── .gitignore
└── LICENSE
```

---

## microSD Expansion (Optional — Classic ESP32 Only)

Classic ESP32 boards can use a microSD card over SPI (VSPI: SCK=18, MOSI=23, MISO=19, CS=5) for the full game library plus per-game battery saves (`.srm`). Without a card (or on C3/S3/S2/C6 boards), everything transparently falls back to the internal LittleFS — including battery saves.

- Card format: **FAT32 up to 32 GB**; firmware creates `/roms` and `/saves` automatically (you can also drag ROMs onto the card from your PC)
- **Active backend**: when the card is mounted at boot it becomes the storage for ROMs and saves (the TV storage meter shows `microSD X / Y GB`); without a card the internal 2.5 MB LittleFS is used exactly as before. Inserting a card later is picked up on the next ROM listing; removing it requires a reboot to switch back
- **Uploads/deletes** in the UI operate on the active backend (card when mounted, internal flash otherwise)
- **Battery saves**: the TV loads `<rom>.srm` when a game starts and autosaves during play (NES) / periodically and on exit (SNES), flushing on HOME, `START+SELECT`, phone `CMD:HOME` or tab close. Saves are keyed by ROM filename — renaming a ROM file starts a fresh save slot. Limit: 512 KiB per save
- **SNES save load**: the first launch of an SNES game discovers the emulator SRAM location in the background and stores it on the card (`/saves/.celo-base-*.txt`) so later launches (any browser, even incognito) load saves directly without resetting the emulator. If a launch still freezes when loading a save, close the game and reopen it once — the discovered base is then reused
- Power the module's **5V pin from the board's 5V pin** (its AMS1117 regulator needs the headroom — never feed the module from the ESP32 3V3 pin, and never apply 5V to a module's 3.3V pin)
- Use a direct USB port or a 5V/2A charger — unpowered USB hubs can brownout-reset the board when Wi-Fi starts
- Limitations: classic ESP32 only; FAT32 ≤32 GB (format on the PC — there is no web formatter); no savestates (the SNES in-emulator SAVE button remains session-only); no hot-swap during gameplay
- Full wiring diagrams for both common modules (MH-SD 8-pin and 6-pin/74HC4050), GPIO/port/IP maps, flash partition map and troubleshooting: [Technical manual](docs/technical-manual-micro-sd.md)

---

## Wireless OTA Updates

- **Arduino IDE**: select the network port `celoarcade` under **Tools → Port**.
- **HTTP (`POST /api/ota`)**: upload the compiled `.bin` directly to `http://<CONSOLE_IP>/api/ota`.

> **Security note**: OTA and `/wifi` are unauthenticated for home convenience. Use Celo Arcade only on trusted local networks.

---

## Credits & License

- NES Emulator Core: [bfirsh/jsnes](https://github.com/bfirsh/jsnes) (MIT License)
- SNES Emulator Core: [lrusso/SuperNintendo](https://github.com/lrusso/SuperNintendo) / `snes9x2005`
- Licensed under the **MIT License** — see [LICENSE](LICENSE) for details.
