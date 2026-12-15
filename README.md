# Doki Doki Literature Club! — ESP32 & Cheap Yellow Display (CYD) Engine

An open-source, from-scratch visual novel engine for **ESP32-2432S028 ("Cheap Yellow Display" / CYD-2USB, no PSRAM)** and **ESP32-S3-N16R8**, capable of running the full 4-Act *Doki Doki Literature Club!* script, multi-layer character sprites, CGs, poem minigame, chiptune OST, and `/characters/` file-deletion triggers straight from a microSD card.

> [!IMPORTANT]
> **Copyright & BYOG ("Bring Your Own Game") Notice:**
> This repository and its pre-built `.bin` releases contain **ZERO** copyrighted Team Salvato assets (no official artwork, audio, or scripts). Out of the box, the firmware boots with procedural placeholder art and an interactive engine demo.
> To play with official graphics and full story dialogue, run the included `tools/build_full_ddlc_pack.py` converter on **your own legally obtained copy** of *DDLC* (free at [ddlc.moe](https://ddlc.moe/) / Steam) or *DDLC Plus*, and copy the generated folder to a FAT32 microSD card.
> Flashing firmware onto hardware is done **at your own risk**.

---

## Features
- **Runs on Stock No-PSRAM CYD (`ESP32-2432S028` / 2USB):**
  - Uses only **~8.7% RAM** via dirty-tracked direct TFT streaming + zero-heap byte-offset script streaming from SD/LittleFS.
  - Full touchscreen control (dialogue advance, choices, 10-word Poem minigame, `/characters/` manager).
  - **School / Stealth Mode:** Audio (`0%`) and back RGB LED (`OFF`) start muted by default on CYD, with persistent auto-save (`save.dat`).
  - **Instant Boss Key:** Tap **`[Saat]`** (top-left) or press the **`BOOT`** button at any time to switch immediately to a silent **Scientific Calculator** screen. Press `BOOT` or tap the top-left again to resume where you left off.
- **Full ESP32-S3-N16R8 Support (`320x240` ST7789 + PSRAM):**
  - Full-screen PSRAM framebuffer with glitch-slice, screen-shake, and flash effects.
  - Potentiometer (`GPIO 4`) + `BOOT` (`GPIO 0`) navigation, Dual 6-LED WS2812B mood lighting (`GPIO 16/17`), and 8-track chiptune DDLC OST on a passive buzzer (`GPIO 15`). See [`DDLC_S3_PINOUT.md`](DDLC_S3_PINOUT.md).
- **Auto-SD Setup on Boot (`v1.1+`):**
  - Insert any blank FAT32 microSD card and power on once — the firmware automatically creates `/ddlc/bg/`, `/ddlc/chr/`, `/ddlc/story/`, `/charecterspng/`, modding guides (`HOW_TO_MOD.txt`, `README_SD.txt`), and a ready-to-edit `ddlc_tr.vns` script template without overwriting any existing files!
- **Drop-In `/charecterspng/` Custom Photo Modding:**
  - Drop any `.png` (alpha transparency supported via `PNGdec`) or `.jpg` image into `/charecterspng/` on your SD card (e.g. `sayori.png`, `monika.jpg`, `natsuki.png`, `yuri.png`, or expression-specific like `sayori_happy.png`) — automatically resized & bottom-aligned with zero conversion!
- **Real `/characters/*.chr` File Triggers:** Delete `monika.chr` from the in-game file manager during Act 3 to trigger Act 4 & the credits song.

---

## Quick Start (Pre-Built Releases — No Compiling Needed!)

### 1. Flash the Engine Firmware
Download the binary for your board from [**GitHub Releases**](https://github.com/me547me/ddlc-esp32/releases):
- **CYD-2USB (`ESP32-2432S028`):** `DDLC-ESP32-CYD-2USB-Engine.bin`
- **ESP32-S3 (`16MB Flash / 8MB OPI PSRAM`):** `DDLC-ESP32-S3-Engine.bin`

Flash to offset `0x0` using `esptool`:
```bash
# For CYD-2USB (ESP32):
esptool --chip esp32 -p /dev/ttyUSB0 -b 921600 write-flash -z 0x0 DDLC-ESP32-CYD-2USB-Engine.bin

# For ESP32-S3:
esptool --chip esp32s3 -p /dev/ttyACM0 -b 921600 write-flash -z 0x0 DDLC-ESP32-S3-Engine.bin
```

### 2. Extract Your Own DDLC Assets onto a FAT32 SD Card
Requires Python 3.10+ and `ffmpeg` installed on your PC. Point `tools/build_full_ddlc_pack.py` at your own copy of DDLC (free classic DDLC or DDLC Plus):
```bash
# Full 1:1 English script + all 22 backgrounds/CGs + ~207 character pose sprites:
python3 tools/build_full_ddlc_pack.py "/path/to/Doki Doki Literature Club" --lang en

# Or with Turkish translation (--lang tr):
python3 tools/build_full_ddlc_pack.py "/path/to/Doki Doki Literature Club" --lang tr
```
Then copy `sd_card_pack/ddlc` and `sd_card_pack/charecterspng` onto the **root** of a FAT32 microSD card, insert it into your ESP32/CYD, and power on!

---

## Building from Source (PlatformIO)
```bash
pio run -e ddlc-cyd
pio run -e ddlc-cyd -t buildfs
# or for ESP32-S3:
pio run -e ddlc-s3
pio run -e ddlc-s3 -t buildfs
```

## Türkçe Kısa Özet
Bu repo tamamen açık kaynak kodlu ESP32/CYD motorudur; içinde telifli oyun dosyası bulunmaz. [Releases](https://github.com/me547me/ddlc-esp32/releases) sayfasından `.bin` dosyasını indirip `0x0`'a yazdıktan sonra kendi bilgisayarındaki yasal DDLC / DDLC Plus klasörüne `python3 tools/build_full_ddlc_pack.py "<oyun_klasoru>" --lang tr` çalıştırarak ürettiğin `ddlc/` ve `charecterspng/` klasörlerini FAT32 SD kartın köküne atman yeterlidir.

---

## Credits & License
- **Engine & Asset Importer:** [me547me](https://github.com/me547me) — Released under the [MIT License](LICENSE).
- *Doki Doki Literature Club!* is created by **Team Salvato** (all rights to original characters, story, and artwork belong to Team Salvato).
- Libraries used: [`TFT_eSPI`](https://github.com/Bodmer/TFT_eSPI), [`JPEGDecoder`](https://github.com/Bodmer/JPEGDecoder), [`PNGdec`](https://github.com/bitbank2/PNGdec), [`FastLED`](https://github.com/FastLED/FastLED), and Paul Stoffregen / Piotr Zapart's MIT `CYD-touch` XPT2046 driver.
