# Save dumper

`pocket-gba-save-dumper.gba` backs up the **save of a GBA game cartridge**
that is inserted in a real GBA, over the link cable, with the Analogue Pocket
as host. It is a second ROM next to the BIOS dumper and uses the same
multiboot and Multi-Play link code.

It is **read only** towards the cartridge. It never writes save data to it.

| Part | Runs on | Role |
|---|---|---|
| **save-host** (`save-host/`) | Analogue Pocket, openFPGA GBA core | Link master. Multiboots the payload, pulls the save, writes it into its own 128 KiB Flash save, which the Pocket stores as `Saves/gba/common/pocket-gba-save-dumper.sav`. |
| **save-payload** (`save-payload/`) | Real GBA / GBA SP / Game Boy Micro **with the game cartridge inserted** | Link slave. Detects the save type, reads the save twice, serves it. |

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

What the payload sends to the cartridge:

- **SRAM, 64 KiB Flash:** nothing, only reads.
- **128 KiB Flash:** only the bank switch command, which the game itself uses
  all the time. No erase, no program command.
- **EEPROM:** only read requests (they start with the bits `1 1`; a write
  request starts with `1 0` and is never built).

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
| 8 | save size (u32) |
| 12 | CRC32 calculated on the Pocket (u32) |
| 16 | CRC32 calculated on the GBA (u32) |
| 64 | copy of the info block |

`tools/extract-save.ps1` reads this, checks the CRC32 and writes the save with
its real size, ready to be used by the Pocket core or an emulator.

**Every attempt replaces the previous result.** Copy the `.sav` away after
each successful run.

## Tests

- mGBA headless link test, all save types and a cartridge without save
  memory: [test/mgba-link/README.md](../test/mgba-link/README.md)
  (`run-save-test.sh`).
- Real hardware (GBA SP, AGB-005): EEPROM 512 B (Rayman Raving Rabbids) and
  EEPROM 8 KiB (NES Classic Zelda, byte-identical to the CartTools dump),
  both 0 retries. Flash 128 KiB (Pokémon Emerald, German): CRC `AFB8B2FF`
  on GBA, Pocket and in the `.sav`; the Pocket core does give the ROM
  128 KiB Flash and accepts the sector erase. SRAM and Flash 64 KiB: not yet.
- If the payload shows "No cartridge found", it now also shows what it reads
  at `0xA0` (title, code) and the header checksum, to tell a loose cartridge
  (open bus: counting numbers) from a detection problem. In the first real
  run the cartridge was not detected once; the next run with the same
  cartridge worked.
