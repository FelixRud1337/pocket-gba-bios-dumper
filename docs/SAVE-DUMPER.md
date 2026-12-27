# Save dumper

`pocket-gba-save-dumper.gba` backs up the **save of a GBA game cartridge**
that is inserted in a real GBA, over the link cable, with the Analogue Pocket
as host. It is a second ROM next to the BIOS dumper and uses the same
multiboot and Multi-Play link code.

**Reading (backup)** never changes the cartridge's save. Since v0.5.0 it can
also **write** a save to the cartridge (menu button **R**, see
[Writing a save](#writing-a-save-v050)). Writing only happens
after the old save has been read and kept, and after you confirm on the
Pocket.

| Part | Runs on | Role |
|---|---|---|
| **save-host** (`save-host/`) | Analogue Pocket, openFPGA GBA core | Link master. Multiboots the payload, pulls the save, writes it into its own 128 KiB Flash save, which the Pocket stores as `Saves/gba/common/pocket-gba-save-dumper.sav`. |
| **save-payload** (`save-payload/`) | Real GBA / GBA SP / Game Boy Micro **with the game cartridge inserted** | Link slave. Detects the save type, reads the save twice, serves it. In write mode it receives the new save, writes it and reads it back. |

## Starting the GBA with a cartridge inserted

The multiboot code is part of the GBA BIOS. With a cartridge inserted, the GBA
normally starts the game. Holding **START + SELECT** while switching the GBA on
makes the BIOS skip the cartridge and wait for multiboot instead (the same way
FIX94's gba-link-cable-dumper does it). The cartridge stays powered and can
then be read by the payload.

So no "hot swap" (inserting the cartridge while the GBA is on) is needed. Hot
swapping is possible (the payload waits until it sees a valid cartridge
header), but it can reset the GBA or, in the worst case, disturb the save
chip, so it is not recommended.

## Save types

The payload looks for the ID string of Nintendo's save library in the ROM
(word aligned, see GBATEK "GBA Cart Backup IDs"), like FIX94's dumper:

| ID string | Type | Size | How it is read |
|---|---|---|---|
| `SRAM_V`, `SRAM_F_V` | SRAM / FRAM | 32 KiB | 8-bit reads at `0x0E000000` |
| `FLASH_V`, `FLASH512_V` | Flash | 64 KiB | 8-bit reads at `0x0E000000` |
| `FLASH1M_V` | Flash | 128 KiB | 8-bit reads, bank switch command (`AA 55 B0`, bank) between the two 64 KiB halves |
| `EEPROM_V` | EEPROM | 512 B or 8 KiB | DMA3 read requests at `0x0DFFFF00` |

What the payload sends to the cartridge when it **reads**:

- **SRAM:** nothing, only reads.
- **Flash:** first the chip ID command (games send it too), then for
  128 KiB Flash the bank switch command. No erase, no program command.
- **EEPROM:** only read requests (they start with the bits `1 1`).

### Reproduction cartridges (SRAM instead of Flash)

Many reproduction ("repro", bootleg) cartridges of Flash games have a
battery-backed SRAM chip instead of Flash and a patched ROM. The ROM still
contains the `FLASH..._V` ID string. Flash commands are byte writes to fixed
addresses, so on SRAM they would **overwrite save bytes** (v0.4.x sent the
bank switch command, which changed 3 bytes of such a save).

Since v0.5.0 the payload checks the chip first, before any bank switch:

1. It reads the bytes at `0x2AAA` and `0x5555`.
2. It sends the Flash ID command (`AA` to `0x5555`, `55` to `0x2AAA`, `90` to
   `0x5555`) and reads `0x0000`, `0x0001`, `0x2AAA`, `0x5555`, then leaves ID
   mode.
3. If `0x2AAA` reads `55` and `0x5555` reads `90`, the chip simply stored the
   command: it is **SRAM**. The two old bytes are written back right away.
   The SRAM test comes first on purpose: a Flash chip mistaken for SRAM is
   harmless (plain writes are ignored by Flash and the check after writing
   fails), SRAM mistaken for Flash would get erase commands.
4. Otherwise the ID must be one of the known chips (below), or the chip is
   "unknown Flash" (read, but never written).

The SRAM size is found by comparing the two 32 KiB halves (a 32 KiB chip
repeats). The save type is then shown as "SRAM 32 KB" or "SRAM 64 KB" with
the note "reproduction cartridge".

**Limits:** a 64 KiB SRAM repro of a 128 KiB game (Pokémon Emerald, Ruby,
Sapphire, FireRed, LeafGreen) uses a patched ROM with its **own save layout**
(for example only one save slot). A normal 128 KiB save does not fit it; the
tool refuses to write it ("must be converted for this cartridge first").
"Batteryless" repros keep the save in the ROM's Flash chip and copy it to
SRAM at power on; a save written into their SRAM is lost when the power goes
off. Neither case is handled.

Known Flash chips (GBATEK "GBA Cart Backup Flash ROM"):

| ID (`0x0000`, `0x0001`) | Chip | Size | How it is written |
|---|---|---|---|
| `BF D4` | SST | 64 KiB | erase 4 KiB sector, program bytes |
| `1F 3D` | Atmel | 64 KiB | 128-byte pages (no separate erase) |
| `32 1B` | Panasonic | 64 KiB | erase 4 KiB sector, program bytes |
| `C2 1C` | Macronix | 64 KiB | erase 4 KiB sector, program bytes |
| `C2 09` | Macronix | 128 KiB | bank switch, erase sector, program bytes |
| `62 13` | Sanyo | 128 KiB | bank switch, erase sector, program bytes |

The chip size must match the game's ID string, otherwise the save is not
written.

EEPROM size: the first 2 KiB are read with 14-bit addresses. A 512-byte chip
answers every request with block 0, so if all 256 blocks are equal the chip is
the small one (method from FIX94 / Chishm's SendSave). A completely empty
8 KiB EEPROM is therefore reported as 512 B; an empty save is not worth
dumping anyway.

The save is read **twice**. The payload keeps the first copy and compares the
CRC32 of the second read. If they differ (bad contacts), the host stops with
"the GBA read the save twice and got different data".

## Transfer (Multi-Play, 115200 bps, 16-bit words)

The payload serves `info block (64 bytes) + save`. Addresses are split into
4 KiB pages.

| Master sends | Slave puts into `SIOMLT_SEND` |
|---|---|
| `0xC0DE` (HELLO) | `0xB5A7` (READY) or `0xB0B1` (BUSY: still reading the cartridge) |
| `0xA000 \| page` (select page) | `0xA000 \| page` |
| `off` with `0 <= off < 0x1000` (request byte `page * 0x1000 + off`) | `((off & 0x7F) << 8) \| byte` |
| `0xD09E` (DONE) | `0xD09E` |

The answer to a request travels with the **next** transfer. The host uses
that: each transfer sends the next request and receives the answer to the
previous one (one transfer per byte). The tag in the high byte must be
`off & 0x7F` of the byte the host expects. If it is not, that byte is fetched
again the safe way (send the request twice, the second reply is the answer,
like the BIOS dumper), and the pipeline starts again.

Info block:

| Offset | Content |
|---|---|
| 0 | `"PGSI"` |
| 4 | save type: 0 none, 1 SRAM 32K, 2 Flash 64K, 3 Flash 128K, 4 EEPROM 512, 5 EEPROM 8K |
| 5 | 1 = both reads identical |
| 6 | 1 = cartridge header OK |
| 8 | save size (u32) |
| 12 | CRC32 of the save, calculated on the GBA (u32) |
| 16 | ROM size estimate (u32) |
| 20 | cartridge header `0xA0..0xB3`: title (12), game code (4), maker (2), ... |
| 40 | ID string found in the ROM (16, zero padded) |
| 56 | Flash ID: manufacturer (56), device (57), 0 if none |
| 58 | chip class: 0 SRAM / EEPROM game, 1 known Flash, 2 unknown Flash, 3 SRAM on a reproduction cartridge |
| 59 | 1 = the payload can write this save memory |

Save type 6 = SRAM 64 KiB (reproduction cartridge).

## Fast mode (v0.6.0): turn the cable around

Measured with the link meter (`link-meter/`, real GBA SP + Pocket with the
Spiritualized GBA core): Normal mode, 32 bit, 2 MHz moves about 200 KB/s
without a single lost word, in both directions. Over the GBA link cable
(AGB-005) Normal mode is one-way, from the device with the **small (purple)
plug** to the other one. Multiboot needs the Pocket to hold the small plug,
so the fast mode turns the cable around after the payload has started:

1. Pocket: menu **A**. Multiboot, the GBA reads the save, the Pocket reads
   the info block (Multi-Play, as before).
2. The Pocket sends `0xFA57` (CMD_FAST); the payload answers `0xFA57`. Both
   screens say: turn the cable around, then press **A on the GBA**.
   **B on the Pocket** instead keeps the normal way (Multi-Play, the cable
   stays as it is; the payload leaves the fast screen when the first page
   request arrives).
3. The GBA checks that it holds the small plug now (Multi-Play `SIOCNT`
   bit 2 = SI reads 0 only on the parent) and sends the save as Normal-mode
   master, 2 MHz, 5 µs between words.
4. The Pocket listens as Normal-mode slave (polling, interrupts off) and
   stores the save; then the CRC32 of the whole save is compared with the
   one from the info block as before.

There is no way back in this direction, so the GBA sends everything
**three times**, cut into 1 KiB blocks:

| Word | Content |
|---|---|
| `0xB10C0000 \| round << 8 \| block` | block header |
| 256 words (fewer for the last block of a 512-byte save) | data, little endian |
| CRC32 of the block | check value |
| 300 µs pause | |

After each round there is a 0.5 s pause, in which the Pocket checks the
CRC32 of every block it got in that round. A block with a matching CRC is
kept; later rounds do not touch it. The Pocket stops as soon as every block
is good (normally after the first round, under a second for 128 KiB).
After the last round the GBA sends `0xE11DE11D`.

Guard against a lost bit: the slave counts 32 clock pulses per word. If it
missed some, every following word would be shifted. So after every pause
of more than 80 µs the Pocket stops listening and starts a fresh word, and
a block that was not complete at that point is dropped (it comes again in
the next round).

The log (in the `.sav` for saves up to 64 KiB) has a `fast:` line with the
counts: words, block headers, good blocks, bad CRCs, words outside a block,
restarts, rounds and the time.

After a fast backup the cable is the wrong way round for the next
multiboot: turn it back (small plug into the Pocket).

Real hardware, 2026-12-04 (GBA SP, AGB-005, Pocket with the Spiritualized
GBA core): Pokémon Emerald, Flash 128 KiB. Fast mode gave CRC32 `AFB8B2FF`
on GBA and Pocket ("CRC OK"), and the `.sav` on the SD card is
byte-identical to the earlier backup made the normal (Multi-Play) way.
The mincer-ray core cannot run the dumper at all: multiboot does not start
there.

## The `.sav` file on the Pocket

The host ROM contains `FLASH1M_V103`, so the core gives it 128 KiB of Flash
(same as Pokémon Emerald). The Flash is only erased and written when a result
is stored, at the end of an attempt. Starting the ROM does not change it.

| Case | Content of the 128 KiB |
|---|---|
| Save of 64 KiB or less | `0x00000`: the save. `0x10000`: meta block. `0x10100`: log (ASCII, zero terminated). |
| Save of 128 KiB | the whole file is the save. No meta block, no log (no room). The CRC32 is on the Pocket's screen. |
| Error | `0x10000`: meta block with status 2-5, `0x10100`: log. |

Meta block at `0x10000`:

| Offset | Content |
|---|---|
| 0 | `"PGSD"` |
| 4 | status: 1 OK, 2 CRC mismatch, 3 reads differ, 4 no save memory found, 5 failed |
| 5 | save type |
| 6 | write result: 0 = this was a read only; `F1` written and checked OK, `F2` refused (CRC), `F3` erase failed, `F4` program failed, `F5` check after writing failed, `F6` not writable, `FF` no answer |
| 7 | chip class (info block byte 58) |
| 8 | save size (u32) |
| 12 | CRC32 calculated on the Pocket (u32) |
| 16 | CRC32 calculated on the GBA (u32) |
| 20 | write mode: CRC32 of the save written to the cartridge (u32) |
| 64 | copy of the info block |

`tools/extract-save.ps1` reads this, checks the CRC32 and writes the save with
its real size, ready to be used by the Pocket core or an emulator.

**Every attempt replaces the previous result.** Copy the `.sav` away after
each successful run.

## Writing a save (v0.5.0)

Press **R** in the menu. The save that is written is the one in the save
dumper's own file `Saves/gba/common/pocket-gba-save-dumper.sav`. It works like
a swap: the file's save goes onto the cartridge, and the cartridge's old save
ends up in the file.

### Preparing the file

`tools/prepare-write.ps1` turns a normal game save into that 128 KiB file:

| Save | File content |
|---|---|
| 64 KiB or less | the save at `0x00000`, `0xFF` up to `0x10000`, then the marker block below, then `0xFF` |
| 128 KiB | the save as it is (no room for a marker) |

Marker block at `0x10000`:

| Offset | Content |
|---|---|
| 0 | `"PGSW"` |
| 4 | format version (1) |
| 8 | save size (u32) |
| 12 | CRC32 of the save (u32) |

What the Pocket accepts as "the save to write":

| File | Size used | Check |
|---|---|---|
| `"PGSW"` marker | from the marker | CRC32 must match, size must match the cartridge |
| `"PGSD"` marker, status OK (the result of an earlier read or write) | from the meta block | size must match the cartridge |
| `"PGSD"`, other status (only an error log) | refused | |
| no marker, not empty (e.g. a 128 KiB save) | the cartridge's save size | shown as "size taken from the game" |
| all `0xFF` | refused ("the .sav file is empty") | |

### Steps

1. **Pocket:** show what is in the file (kind, size). Press A.
2. Multiboot and **read the cartridge's save** exactly like a backup (read
   twice on the GBA, CRC32 compared on the Pocket). This copy stays in the
   Pocket's RAM.
3. **Checks:** the backup CRC must match; the payload must be able to write
   the chip (info byte 59); the sizes must match; if the cartridge already
   has exactly this save, nothing is done.
4. **Confirmation screen:** game, save type, chip note, CRC32 of the save on
   the cartridge now and of the new save. **Hold SELECT and press A** to
   write; **B** cancels. Canceling, and every error up to here, leaves both
   the cartridge and the `.sav` file unchanged.
5. **Send the new save** to the GBA (below). The GBA keeps it in its RAM.
6. **Store the backup** in the Pocket's Flash, **before anything is
   written** (this replaces the new save in the file; the GBA has it now).
   If this fails, the write is not started.
7. **COMMIT:** the GBA compares the CRC32 of what it received with the CRC32
   the Pocket sent. Only if they match, it writes, then reads the whole save
   back and compares it byte by byte.
8. The result is stored in the meta block (byte 6, for saves of 64 KiB or
   less) and shown on both screens.

**Undo:** after the run the file holds the cartridge's old save (a `"PGSD"`
file, or for 128 KiB the plain save). Running the write again puts it back
on the cartridge. Copy the file away first if you want to keep it
(`tools/extract-save.ps1` shows the write result too).

### How the payload writes

- **SRAM:** plain byte writes.
- **EEPROM:** write request `1 0` + address (6 or 14 bits) + 64 data bits +
  `0` by DMA3, then wait until the chip reads `1` (ready), per 8-byte block.
- **Flash (not Atmel):** per 4 KiB sector: erase (`AA 55 80 AA 55` + `30` at
  the sector), wait until it reads `FF` and check the whole sector; then
  program every byte that is not `FF` (`AA 55 A0` + byte) and wait until it
  reads back. Up to 3 tries each, with the terminate command (`F0`) after a
  timeout (needed by Sanyo chips). 128 KiB: bank switch before each half.
- **Atmel:** `AA 55 A0` + 128 bytes per page, wait, compare the page.

Interrupts are off only during each command sequence, so the GBA keeps
answering the Pocket's status requests while it writes.

### Transfer, Pocket to GBA

| Master sends | Slave puts into `SIOMLT_SEND` |
|---|---|
| `0x9000 \| page` (4 KiB page, 0..31) | echo; next data goes to the start of that page |
| `0x4000 \| (tag << 8) \| byte`, tag = position in the page `& 0x3F` | echo, or `0x3EEE` if the tag is not the expected one |
| `0xE000 \| (k << 8) \| byte` (k = 0..3) | echo; byte k of the CRC32 of the new save |
| `0xE5A5` (COMMIT) | `0xE700 \| state` |
| `0xE700` (STATUS) | `0xE700 \| state`: 0..100 = percent written, `F0` idle, `F1`..`F6` result (see meta byte 6) |

The Pocket checks every echo (it arrives with the next transfer). A page with
a wrong echo is sent again from its start. One byte per transfer, so sending
128 KiB takes about as long as reading it.

### Fast write (payload v0.7.0)

Used by the Pocket Link Tool core
([pocket-link-tool-core](https://github.com/FelixRud1337/pocket-link-tool-core)).
The cable stays as it is (small plug in the Pocket). In Normal mode the
Pocket's SO reaches the GBA's SI (measured with `link-meter/`: Pocket -> GBA
works at 2 MHz in this direction; only the way back is missing), so the
Pocket can send the new save as the clock master:

| Master sends (Multi-Play) | Slave puts into `SIOMLT_SEND` |
|---|---|
| `0xFA5B` (fast write) | `0xFA5B` (or `0xB0B0` if a write was already committed) |
| `0x8800 \| page` (did page arrive?) | `0x8880 \| page` if all blocks of that 4 KiB page arrived, else `0x8800 \| page` |

1. After the answer to `0xFA5B` has gone out (with the next transfer), the
   payload switches to Normal mode, 32 bit, external clock, and listens
   (`fastReceive()` in `fast.iwram.c`). The Pocket waits 50 ms.
2. For every 1 KiB block: header `0xD47A0000 | block`, the data words (bytes
   in memory order, word sent most significant bit first), then the CRC32 of
   header + data. 5 us between words, 300 us between blocks (the payload
   starts a clean word in that pause). At the end `0xE11DE11D`.
3. The payload keeps every block whose CRC32 matches and goes back to
   Multi-Play (after the end word, or 100 ms after the last word, or 150 ms
   if nothing came at all). The Pocket waits 150 ms.
4. The Pocket asks `0x8800 | page` for every page and sends the missing
   pages the slow way (`0x9000`, `0x4000`, above). Then the CRC32 of the whole
   save (`0xE000`) and COMMIT as before: the payload checks the whole save
   again before it writes anything.

128 KiB take under a second this way instead of about a minute.

Payload v0.7.0 and v0.7.1 copied each block after its CRC32, which took about as
long as the pause, so every second block was lost and sent the slow way (seen on
hardware: `Fast: 004 of 008 KiB OK`). Since v0.7.2 the words go straight to
their place.

### Cartridge check (payload v0.9.0)

Used by the Pocket Link Tool core: is this cartridge an original or a copy?
It runs only when the master asks for it.

| Master sends | Slave puts into `SIOMLT_SEND` |
|---|---|
| `0xE800` | `0xE800 \| result`; 0 until the check is done, then bit 7 is set |

| Bit | Sign |
|---|---|
| 0 | The chip with the game answers to Flash commands, so it can be rewritten. Originals use a mask ROM, which ignores them. |
| 1 | The logo in the cartridge header is not the usual one (only its CRC32 is in the payload). |
| 2 | The save memory is not what the game expects: SRAM instead of Flash, a Flash chip of the wrong size, or no EEPROM. |
| 3 | No save memory found, an unknown Flash chip, or an EEPROM that looks empty. This is no sign of a copy. |

For bit 0 (`cartcheck.c`) the payload sends the ID command (`AA 55 90`, also
with the data lines D0 and D1 swapped, as many reproductions have them) and the
CFI query (`98`), looks whether the game data changes, and switches back with
`F0` / `FF`. Each has to work twice. Nothing is erased or programmed, and the
addresses of the clock registers (`0xC4`..`0xC8`) are never written.

For a missing EEPROM the payload reads 64 blocks with a request and once
without. An EEPROM holds its data line still without a request; anything else
shows the same pattern both times. If all of it is one single value (an empty
save, or no chip), bit 3 is set instead of bit 2. Payload v0.9.0 expected ones there, but the
chip of a genuine cartridge gave zeros, and its save began with zeros too: it
was called a copy by mistake (fixed in v0.9.1).

A copy with a mask ROM, or one that hides its Flash chip, is not found. So the
result is "no signs of a copy", never a proof that a cartridge is genuine.
`test/cartcheck/test.c` tests the check with models of the chips.

### Comparing two saves (payload v0.10.0)

Used by the Pocket Link Tool core: which save is further, the one on the
cartridge or the one on the Pocket? Nothing is written.

1. The payload reads the cartridge as always and remembers its players.
2. The master sends the other save like for a write (`0xFA5B` or `0x9000`,
   then its CRC32 with `0xE000`), but no COMMIT.
3. It asks for the comparison and reads the result as page `0x3F`:

| Master sends | Slave puts into `SIOMLT_SEND` |
|---|---|
| `0xE900 \| d`; d = 0 only look, 1 the save shall go onto the cartridge, 2 the cartridge's save shall go to the Pocket | `0xE900` until it is done, then `0xE980`, or `0xE9C0` if the CRC32 does not match |
| `0xA03F`, then `0x0000`..`0x007F` | the 128 bytes of the result, like the info block |

A COMMIT (`0xE5A5`) afterwards writes the save that was sent; it checks the
CRC32 again.

The result holds the kind of game, the number of a message and the texts for
the screen with their colours (`compare.h`). It is known how to read these:

- **Pokemon** Ruby, Sapphire, Emerald, FireRed, LeafGreen: the newest section 0
  (signature `0x08012025`, highest save counter) with the name and the play
  time ([Bulbapedia](https://bulbapedia.bulbagarden.net/wiki/Save_data_structure_(Generation_III))).
- **The Minish Cap** (game code `BZM.`): the three players with name and hearts
  ([decompilation](https://github.com/zeldaret/tmc)). The game writes every 8
  bytes backwards. A deleted player keeps its old data, so only the status
  word counts.

For other games only "same" or "different" is known. `test/compare/test.c`
tests it with made-up and with random saves.

### Screens of the payload (v0.8.0)

The GBA shows a title bar, one window and a line at the bottom
(`save-payload/source/ui.c`): the game with its save memory, the CRC32, what
is happening now with a progress bar, and what to do next. The screens are
drawn into the bitmap of video mode 3, with interrupts on, so the link keeps
answering. Font and cartridge picture (`ui_data.h`) are drawn by hand.

`make UI_TITLE="..." UI_TAG="..."` changes the two texts of the title bar,
for programs that send this payload under their own name.

The program got smaller (about 17 KB instead of 20 KB), because it no longer
needs the text engine of libtonc. The protocol is the same as in v0.7.2.

## Tests

- mGBA headless link test, all save types, a cartridge without save
  memory and a reproduction cartridge (FLASH1M string, SRAM chip):
  [test/mgba-link/README.md](../test/mgba-link/README.md)
  (`run-save-test.sh`).
- Writing, in mGBA (`run-write-test.sh`): SRAM, Flash 64 KiB, Flash 128 KiB,
  EEPROM 8 KiB, the reproduction cartridge, cancel, size mismatch and undo.
  All pass. EEPROM 512 B writing cannot
  be tested in mGBA (it does not tell 512 B from 8 KiB).
- Writing on real hardware (GBA SP, AGB-005, 2026-12-02): Rayman Raving
  Rabbids, EEPROM 512 B. Backup `326E684E` written over the newer save
  `2F042FB8`: 0 retries, write + check 460 ms, result `F1` (OK), the game
  showed the old save again, and the `.sav` held `2F042FB8` with write state
  `F1`. `prepare-write.ps1` made a byte-identical file to the test harness
  (after a fix: the size list for emulator clock data failed in Windows
  PowerShell).
- Writing on real hardware, 2026-12-03: NES Classic Zelda, EEPROM 8 KiB.
  Backup `64EBBCB6` (same as the CartTools dump) written over `D663A49D`
  (a new player file): result `F1`, the new player file was gone in the game.
- Writing on real hardware, 2026-12-03: Pokémon Emerald, Flash 128 KiB.
  Backup `AFB8B2FF` written over `FED7E82A` (saved a few steps later):
  both banks written (bank switch on real Flash), read back, result OK
  (whole run including the backup read: under 3 minutes), the game showed the old play time again, and the `.sav`
  held `FED7E82A`. SRAM and Flash 64 KiB writing: not yet on hardware.
- Real hardware (GBA SP, AGB-005): EEPROM 512 B (Rayman Raving Rabbids) and
  EEPROM 8 KiB (NES Classic Zelda, byte-identical to the CartTools dump),
  both 0 retries. Flash 128 KiB (Pokémon Emerald): CRC `AFB8B2FF`
  on GBA, Pocket and in the `.sav`; the Pocket core does give the ROM
  128 KiB Flash and accepts the sector erase. SRAM and Flash 64 KiB: not yet.
- Fast mode (v0.6.0) in mGBA: `run-save-test.sh` runs five save types with
  `FAST=1` (the harness plugs the cable in the other way round), all pass.
  On real hardware, 2026-12-04: Flash 128 KiB (Pokémon Emerald), CRC
  `AFB8B2FF`, `.sav` byte-identical to the Multi-Play backup.
- If the payload shows "No cartridge found", it now also shows what it reads
  at `0xA0` (title, code) and the header checksum, to tell a loose cartridge
  (open bus: counting numbers) from a detection problem. In the first real
  run the cartridge was not detected once; the next run with the same
  cartridge worked.
