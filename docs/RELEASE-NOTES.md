Dump the BIOS of **your own** Game Boy Advance, back up **cartridge saves** and
**write saves back** to a cartridge, using only an **Analogue Pocket** and a **GBA link cable**. No flash cart, no
PC adapter, no GameCube.

Step-by-step guide with photos: `docs/GUIDE.md` in the zip.

## New in v0.6.0: fast mode (about 1 second instead of 1 minute)

After the GBA has read the save, both screens offer **fast mode**: turn the
link cable around (small purple plug into the GBA, both stay on) and press
**A on the GBA**. The GBA then sends the save at 2 MHz instead of 115200 bps.
Every 1 KiB block has its own CRC32 and is sent up to three times, so a lost
bit only costs a repeat. **B on the Pocket** keeps the normal way, with no
cable turn. Turn the cable back afterwards for the next run.

Also new: `link-meter/`, a small tool that measured which link modes and
speeds the Pocket's link port really handles (source only, for the curious).

## New in v0.5.0: write a save to a cartridge

Start the save dumper and press **R**. It writes a `.sav` from the SD card to
the cartridge in the GBA (prepare the file with `tools/prepare-write.ps1`).
Safety first:

- The cartridge's **old save is read and stored first**, before anything is written.
- The Pocket shows both CRC32 values. You must **hold SELECT and press A** to write; **B** cancels and nothing changes.
- After writing, the GBA reads the save back and checks it.
- Running the write again puts the old save back (undo).

Also fixed: reading a reproduction cartridge with SRAM no longer sends Flash
bank switch commands to it.

## What's in the zip

| File | What it does |
|---|---|
| `pocket-gba-bios-dumper.gba` (v0.3.1) | Reads the BIOS of the GBA connected by cable |
| `pocket-gba-save-dumper.gba` (v0.6.0) | Reads the save of a cartridge inserted in that GBA, and (press R) writes a save to it |
| `tools/verify-dump.ps1` | Extracts `gba_bios.bin` and checks its MD5 |
| `tools/extract-save.ps1` | Extracts the game's `.sav` and checks its CRC32 |
| `tools/prepare-write.ps1` | Prepares a `.sav` for writing to a cartridge |
| `tools/read-log.ps1` | Shows the BIOS dumper's diagnostic log |

Copy both `.gba` files to `Assets/gba/common/` on the SD card and start them
with the openFPGA **Spiritualized GBA** core. Step by step: `docs/GUIDE.md`.

## Tested on real hardware (GBA SP, original AGB-005 cable, Pocket firmware 2.7)

- **BIOS:** CRC32 `81977335` on GBA and Pocket, MD5 `a860e8c0b6d573d191e4ec7db1b1e4f6` (the known GBA BIOS), about 20 seconds.
- **EEPROM 512 B** (Rayman Raving Rabbids): CRC OK.
- **EEPROM 8 KiB** (NES Classic: Zelda): CRC OK, byte-identical to a CartTools dump.
- **Flash 128 KiB** (Pokémon Emerald): CRC OK, about 1 minute; with fast mode about 1 second, byte-identical. The Pocket's cartridge tools can't back up this save type.

**Writing** (each time an earlier backup was written over a changed save and checked):

- **EEPROM 512 B** (Rayman Raving Rabbids): OK.
- **EEPROM 8 KiB** (NES Classic: Zelda): OK, the game shows the restored save.
- **Flash 128 KiB** (Pokémon Emerald): OK, play time back as before.

SRAM and Flash 64 KiB (reading and writing) are tested in the emulator only.
**Reproduction cartridges are untested.** One with real 128 KiB Flash should
work. Many use 64 KiB SRAM with a patched game instead: then a 128 KiB save is
refused and nothing is written. Reports welcome!

## Legal

Dump only hardware and games you own. Never share `gba_bios.bin` or the BIOS
dumper's `.sav` (it contains the BIOS). This release contains no Nintendo code.
