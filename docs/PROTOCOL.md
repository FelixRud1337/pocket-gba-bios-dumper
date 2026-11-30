# How it works

Two programs are involved:

| Part | Runs on | Role |
|---|---|---|
| **host** (`host/`) | Analogue Pocket, openFPGA GBA core with the free Cult-of-GBA BIOS | Link master. Sends the payload by multiboot, then pulls the BIOS over the cable and writes it to cartridge SRAM (which the Pocket stores as a `.sav` file). |
| **payload** (`payload/`) | Real GBA / GBA SP / Game Boy Micro, booted with **no cartridge** (the DS has no link port) | Link slave. Reads its own BIOS with the `MidiKey2Freq` trick, then serves it byte by byte. |

```
 Pocket (host, master)          GBA link cable (AGB-005)          GBA (payload, slave)
 small purple plug  <-------------------------------------------> large grey plug
```

## 1. Multiboot

The host uses `LinkCableMultiboot::Async` from
[gba-link-connection](https://github.com/afska/gba-link-connection) in
`MULTI_PLAY` mode. The Async variant implements the whole multiboot protocol
(handshake, encryption, CRC) in software.

The synchronous variant would call BIOS function `SWI 0x25 (MultiBoot)`.
In the Cult-of-GBA BIOS that function is a stub (`swi_DoNothing`), so the
synchronous path cannot work on the Pocket with the free BIOS. The stub also
leaves `r0` unchanged, so it may even report success incorrectly. **Always use
the Async variant here.**

The receiving GBA runs its own original BIOS, which accepts the multiboot
image and starts the payload from EWRAM.

The Async variant starts the next 16-bit transfer from the serial interrupt.
If one serial interrupt is lost, the transfer chain stops, the library restarts
the multiboot after one second, and the GBA (still in the middle of receiving)
will most likely not recover. So the host and the payload use libtonc's
`isr_master_nest` as interrupt dispatcher, with the serial interrupt first.
libtonc's default `isr_master` acknowledges every pending interrupt but calls
only one handler, so a serial interrupt that arrives together with VBlank is
lost. The mGBA link test showed exactly this (see
[test/mgba-link/README.md](../test/mgba-link/README.md)).

## 2. Reading the BIOS (payload)

The GBA BIOS can only be read by code that runs inside the BIOS. BIOS function
`SWI 0x1F (MidiKey2Freq)` reads a 32-bit word at `WaveData + 4` and scales it.
With `mk = 168, fp = 0` the result is that word divided by 2. Doubling it loses
only the lowest bit. So each word is read four times with offsets of
-4, -3, -2 and -1, and the top byte of each result is kept. This is the method
from Dark Fader's *GBA BIOS Dumper*, as used in FIX94's
[gba-link-cable-dumper](https://github.com/FIX94/gba-link-cable-dumper) (MIT).

The payload stores the 16384 bytes plus their CRC32 (little endian) in a
16388-byte buffer.

## 3. Transfer (Multi-Play, 115200 bps, 16-bit words)

The master starts every transfer. The slave answers in its serial IRQ by
writing `SIOMLT_SEND`. That value goes out with the **next** transfer.

| Master sends | Slave puts into `SIOMLT_SEND` |
|---|---|
| `0xC0DE` (HELLO) | `0xB105` (READY) |
| `i` with `0 <= i < 16388` (REQUEST byte `i`) | `((i & 0x7F) << 8) \| buffer[i]` |
| `0xD09E` (DONE) | `0xD09E` |

To read byte `i`, the master sends `i`, waits briefly, and sends `i` again.
The second response carries the answer. The tag in the high byte must equal
`i & 0x7F`. If it doesn't (a stale value or slave IRQ latency), the master
retries. A data reply always has a high byte of `0x7F` or less, so it can never
be `0xFFFF` (the "disconnected" value) or look like READY.

Bytes `16384..16387` are the CRC32 calculated by the payload. The master
calculates its own CRC32 over the 16384 received bytes and compares the two.

## 4. Storing the result (host)

The host ROM contains the tag `SRAM_V113`, so the core gives it 32 KiB of
battery SRAM (`0x0E000000`, 8-bit bus).

| SRAM offset | Content |
|---|---|
| `0x0000-0x3FFF` | BIOS (16384 bytes) |
| `0x4000` | magic `"PGBD"` |
| `0x4004` | CRC32 (little endian) |
| `0x4008` | status: `1` = CRC OK, `2` = CRC mismatch |
| `0x4100-0x7FEF` | diagnostic log (ASCII text, zero-terminated) |
| `0x7FF0-0x7FF7` | SRAM self-test pattern |

The Pocket writes SRAM to `Saves/gba/common/<rom name>.sav` when the core is
quit. `tools/verify-dump.ps1` takes the first 16384 bytes, checks the size and
MD5, and writes `gba_bios.bin`.

Known good MD5 of the GBA BIOS: `a860e8c0b6d573d191e4ec7db1b1e4f6`.

## 5. Log

On boot the host runs an SRAM self-test (writes and reads back a pattern at
`0x7FF0`). If it passes, the log area is cleared and every step is logged with
a millisecond timestamp:

- boot, payload size
- multiboot: state changes (`LinkCableMultiboot::Async::State`), player count,
  progress, final result. While no GBA answers, the library starts a new
  detection round about once per second; only the first 3 rounds are logged,
  then one line every 30 rounds, so the log does not fill up while waiting.
- transfer: HELLO replies, unexpected replies (first 20), progress every
  4096 bytes, total retries, the byte it got stuck at
- CRC values, SRAM verify result, all errors

The log only reaches the SD card when the core is quit. The Pocket menu works
even if the ROM hangs. Starting the ROM again clears the old log.
Read it with `tools/read-log.ps1`.
