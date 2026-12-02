Dump the BIOS of **your own** Game Boy Advance and back up **cartridge saves**,
using only an **Analogue Pocket** and a **GBA link cable**. No flash cart, no
PC adapter, no GameCube.

Step-by-step guide with photos: `docs/GUIDE.md` in the zip.
🇩🇪 Deutsche Anleitung: `docs/ANLEITUNG.md`.

## What's in the zip

| File | What it does |
|---|---|
| `pocket-gba-bios-dumper.gba` (v0.3.1) | Reads the BIOS of the GBA connected by cable |
| `pocket-gba-save-dumper.gba` (v0.4.1) | Reads the save of a cartridge inserted in that GBA (read only) |
| `tools/verify-dump.ps1` | Extracts `gba_bios.bin` and checks its MD5 |
| `tools/extract-save.ps1` | Extracts the game's `.sav` and checks its CRC32 |
| `tools/read-log.ps1` | Shows the BIOS dumper's diagnostic log |

Copy both `.gba` files to `Assets/gba/common/` on the SD card and start them
with the openFPGA **Spiritualized GBA** core. Step by step: `docs/GUIDE.md`
(English) or `docs/ANLEITUNG.md` (German).

## Tested on real hardware (GBA SP, original AGB-005 cable, Pocket firmware 2.7)

- **BIOS:** CRC32 `81977335` on GBA and Pocket, MD5 `a860e8c0b6d573d191e4ec7db1b1e4f6` (the known GBA BIOS), about 20 seconds.
- **EEPROM 512 B** (Rayman Raving Rabbids): CRC OK.
- **EEPROM 8 KiB** (NES Classic: Zelda): CRC OK, byte-identical to a CartTools dump.
- **Flash 128 KiB** (Pokémon Emerald, German): CRC OK, about 1 minute. The Pocket's cartridge tools can't back up this save type.

SRAM and Flash 64 KiB are tested in the emulator only. Reports welcome.

## Legal

Dump only hardware and games you own. Never share `gba_bios.bin` or the BIOS
dumper's `.sav` (it contains the BIOS). This release contains no Nintendo code.
