# Save converter (`tools/save-convert.py`)

A small PC tool that changes GBA save files so they fit another place: an
emulator, a Pocket core, the original cartridge or a reproduction
("repro", bootleg) cartridge. It goes with the save dumper: the dumper moves
saves between the cartridge and the SD card, the converter fixes the format
in between.

Python 3.8 or newer, nothing else to install. On Windows:

```
python tools\save-convert.py info "Pokemon Emerald.sav"
```

The input file is **never changed**. The result is always a new file, and an
existing file is only replaced with `--overwrite`. Keep a copy of every save
anyway.

## Commands

| Command | What it does |
|---|---|
| `info FILE` | Shows size, save type, CRC32, an emulator clock trailer, and for Pokémon Ruby/Sapphire/Emerald/FireRed/LeafGreen both save slots (player name, play time, save counter). Changes nothing. |
| `pokemon-to-64k IN OUT` | 128 KiB Pokémon save → layout for a repro cartridge with a **64 KiB** save chip. `--pad-128k` writes 128 KiB (the 64 KiB result twice) for writers that always write 128 KiB. |
| `pokemon-to-128k IN OUT` | The other way: dump of such a 64 KiB repro cartridge → normal 128 KiB save for the original cartridge, emulators and Pocket cores. |
| `eeprom-swap IN OUT` | Reverses each 8-byte block of an EEPROM save (512 B / 8 KiB). Some emulators store EEPROM saves in this other byte order. Running it twice gives back the original. |
| `resize IN OUT SIZE` | Pads with `0xFF` or cuts to `512`, `8k`, `32k`, `64k` or `128k`. Cutting is refused if the removed part holds data, unless `--force`. |

mGBA adds 16 bytes of clock state to saves of games with a clock
(128 KiB + 16). All commands remove that trailer and say so. The clock time
itself is not converted.

## Pokémon on a 64 KiB reproduction cartridge

### The problem

Pokémon Ruby, Sapphire, Emerald, FireRed and LeafGreen save to a 128 KiB
Flash chip. The save holds **two copies** (slots) of the game, 14 blocks of
4 KiB each: slot A in blocks 0-13, slot B in blocks 14-27. Every time you
save, the game writes the other slot, so one good copy always survives a
power cut. Blocks 28-31 hold the Hall of Fame and other extras.

Many repro cartridges only have a **64 KiB** chip, but the game still thinks it
has 128 KiB and switches between the two 64 KiB halves ("banks"). The chip
ignores that switch, so the upper half lands on the lower half again: slot B
is read from blocks 14, 15, 0, 1, … 11. A normal 128 KiB save copied onto
such a cartridge often shows "the save file is corrupted" or no save at all.
Our save dumper therefore refuses to write a 128 KiB save to a 64 KiB chip.

### What `pokemon-to-64k` does

1. Finds the **newest complete save** (all 14 blocks with a valid signature
   and checksum, highest save counter). The game data inside the blocks is
   copied unchanged.
2. Puts it into blocks 0-13 of a 64 KiB file.
3. Copies blocks 12 and 13 to blocks 14 and 15. Now the game's slot B view
   (14, 15, 0 … 11) is the same complete save as slot A, so the game finds
   two good slots at the first start.
4. Checks the result before writing it.

**Lost on the way** (no room in 64 KiB): the older backup slot, Hall of Fame,
Trainer Hill and Battle Recorder data.

`pokemon-to-128k` goes back: it finds the newest complete save in a 64 KiB
dump (sorted by save counter, wherever the blocks are) and writes a normal
128 KiB save with that copy in the slot the game expects. A 128 KiB dump whose
two halves are identical (a 64 KiB chip read as 128 KiB) is accepted too.

### Writing it with the save dumper

```
python tools\save-convert.py pokemon-to-64k "Pokemon Emerald.sav" "Emerald 64k.sav"
powershell -ExecutionPolicy Bypass -File tools\prepare-write.ps1 -SavPath "Emerald 64k.sav" -OutPath "F:\Saves\gba\common\pocket-gba-save-dumper.sav"
```

Then write it with the save dumper as usual (menu **R**). The dumper reads
and keeps the cartridge's old save first, so you can undo. It writes to
cartridges it recognises as "SRAM 64 KB (reproduction cartridge)" or as a known
Flash chip; a Flash chip with an unknown ID is only read, never written.

### Tested

- Unit tests with made-up data: `python3 -I test/save-convert/test_save_convert.py`
  (20 tests: both slot positions, round trip, broken checksums, the layout
  after the game saved on a 64 KiB chip, size and overwrite checks).
- Emulator, with an own Pokémon Emerald (German) cartridge dump and its save,
  128 KiB, read with the save dumper:
  - mGBA with a **simulated 64 KiB repro chip** (`test/save-convert/mgba-repro64k.patch`:
    bank switch ignored, Flash 1M chip ID): the converted file loads at once,
    same player, badges, Pokédex and play time. Saving in the game works three
    times in a row.
  - Back with `pokemon-to-128k` and loaded in normal mGBA: loads without a
    message, saving in the game works.
- **Not tested on a real repro cartridge yet.** Repro boards differ; some use
  SRAM with a patched ROM and their own layout.

### What a converter cannot fix

In the simulated 64 KiB chip, after you **save in the game**, the next start
shows "The save file is corrupted. The previous save file will be loaded".
The newest save **is** loaded (checked: play time and save counter go up with
each save). The message comes from the game reading its second slot over the
first one on a chip without banks; a save file cannot change that, only a
patched ROM could. Real cartridges may behave differently.

## Security notes

The tool only reads and writes local files given on the command line. It
refuses inputs over 1 MiB, empty files and anything that is not a regular
file, never writes onto the input file, does not replace an existing output
without `--overwrite`, and writes through a temporary file that is renamed at
the end (no half-written output). All offsets come from fixed constants, not
from the file, and every block is bounds-checked. Standard library only
(`argparse`, `os`, `struct`, `tempfile`, `zlib`).

## Sources

- Pokémon Gen 3 save layout: the pret/pokeemerald decompilation, `src/save.c`
  and `include/save.h` (sector footer, checksum, slot choice).
- EEPROM byte order: profi200's "GBA EEPROM save fix" for open_agb_firm
  (reverse every 64-bit word).
- mGBA clock trailer: mGBA forum, endrift ("16 bytes … store the state of the
  realtime clock").
