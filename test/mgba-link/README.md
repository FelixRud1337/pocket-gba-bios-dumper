# mGBA link test

A dry run of the whole dumper in the emulator, **including the multiboot**,
before testing with a real cable. Two emulated GBAs are linked with mGBA's
lockstep link cable and run headless (no window), so it also works on a
server or in CI.

| Player | ROM | BIOS | Role |
|---|---|---|---|
| 1 (master) | `host/pocket-gba-bios-dumper.gba`, button **A** pressed (normal mode) | Cult-of-GBA, like on the Pocket | the Pocket |
| 2 (slave) | `receiver/receiver.gba` | mGBA's built-in HLE BIOS | the real GBA without a cartridge |

## Why a "receiver" ROM?

A real GBA without a cartridge receives a multiboot program with code that
lives inside its BIOS. mGBA can only run that code with Nintendo's BIOS file,
which this project does not use (it is what we want to dump). The free
Cult-of-GBA BIOS has no multiboot code.

So `receiver/` is a stand-in: a small ROM that plays the slave side of the
multiboot protocol as described in GBATEK ("BIOS Multi Boot (Single Game
Pak)"), written independently of the master library: handshake, header,
palette and client data, handshake data, length, decryption, CRC. If the CRC
matches, it checks the header checksum, writes the boot mode byte (`0xC4 = 3`)
and jumps to `0x020000C0`, like the BIOS. From there the real payload runs:
it reads the BIOS of the emulated GBA (mGBA's HLE BIOS) and sends it to the
host, which checks the CRC and writes it to SRAM.

## What it shows, and what not

Shows:

- The host's multiboot (Async, software only, Cult BIOS) is accepted by a
  slave that follows GBATEK, and the payload arrives byte for byte.
- The payload starts from EWRAM and the BIOS transfer and CRC check work.
- The host waits correctly when the GBA is switched on later.

Does **not** show:

- That a real GBA BIOS accepts the transfer (the receiver is our reading of
  GBATEK, and the master library's author tested the library on hardware).
- Real cable timing. mGBA's link emulation is not cycle exact: even a slave
  that answers 1 ms late still passed.
- That the `MidiKey2Freq` trick works on real hardware (the emulated GBA has
  mGBA's HLE BIOS, which is not protected).

## Bugs this test found (fixed in v0.3.1)

1. **Lost serial interrupt.** libtonc's default dispatcher `isr_master`
   acknowledges every pending interrupt but calls only one handler. When the
   end of a serial transfer and VBlank came together, the serial interrupt was
   lost, the multiboot stopped, restarted after 1 second, and the GBA (already
   receiving) read the restart commands as program data. Whether it happens
   depended on small timing changes: v0.3.0 passed by luck, the same code with
   only a changed log line failed 60 of 60 runs. Fix: `isr_master_nest`, serial
   interrupt first (host and payload). After the fix: 60 of 60 runs passed.
2. **Log full while waiting.** While no GBA answered, every detection round
   (about one per second) wrote two log lines. After about a minute the log
   was full and the important lines (result, CRC) were missing. Fix: only the
   first 3 rounds, then one line every 30 rounds.

## Run it (Linux)

Needs devkitARM (for the ROMs), git, cmake, gcc and the dev packages of
libpng, zlib, liblzma and freetype.

```sh
make                                  # project root: host + payload
make -C test/mgba-link/receiver       # receiver ROM
test/mgba-link/build-harness.sh       # builds libmgba (pinned) + linktest
test/mgba-link/run-test.sh /path/to/cult-of-gba/bios.bin
```

`bios.bin` is the free [Cult-of-GBA BIOS](https://github.com/Cult-of-GBA/BIOS)
(the same file the Pocket uses as `gba_bios.bin` for now). Never use or commit
a Nintendo BIOS here.

`run-test.sh` runs three variants: the GBA listens immediately, after 10
seconds and after 50 seconds. Output goes to `test/mgba-link/work/out/`:
`result.txt` (host log and PASS/FAIL), screenshots of both screens, and
`host.sav` (the SRAM of the host).

`linktest` options (environment variables): `PRESS_A` (frame), `BOOT_DELAY`
(frames until the GBA listens), `MAX_SECONDS`, `PAYLOAD` (compare the received
image), `RCV_ST` and `RCV_BOOTDELAY` (symbol addresses from `receiver.elf`).

## Save dumper test

`run-save-test.sh` runs the **save dumper** (`save-host/pocket-gba-save-dumper.gba`)
against the save payload, once per save type, plus a cartridge without save
memory:

| Run | "Cartridge" (player 2) | Emulated save memory | Expected |
|---|---|---|---|
| sram | `receiver_save1.gba` (`SRAM_V113`) | SRAM 32 KiB, random data | host `.sav` = that data |
| flash64 | `receiver_save2.gba` (`FLASH512_V131`) | Flash 64 KiB | same |
| flash128 | `receiver_save3.gba` (`FLASH1M_V103`) | Flash 128 KiB (two banks) | same |
| eeprom8k | `receiver_save4.gba` (`EEPROM_V124`) | EEPROM 8 KiB | same |
| eeprom512 | `receiver_save4.gba` | EEPROM 512 B | same |
| no-save | `receiver.gba` (no ID string) | none | host reports status 4 |

The receiver ROM is the inserted cartridge: after the multiboot the payload
reads the receiver's header and ID string and the save memory that the
harness gave it (`SLAVE_SAVE_TYPE`, `SLAVE_SAVE`). The host gets mGBA's
128 KiB Flash, like the Pocket core gives it for the `FLASH1M_V103` tag.

```sh
make
for v in 1 2 3 4; do
  make -C test/mgba-link/receiver TARGET=receiver_save$v BUILD=build_save$v SAVE_TAG_ID=$v
done
make -C test/mgba-link/receiver
test/mgba-link/build-harness.sh
test/mgba-link/run-save-test.sh            # optional argument: a BIOS for the host
```

Without an argument the host runs with mGBA's built-in BIOS instead of the
Cult-of-GBA BIOS (`linktest` accepts `""` as BIOS path). That is enough here:
the save dumper uses the same software multiboot as the BIOS dumper.

Result on 2026-12-01 (mGBA commit 134f589): all 6 runs PASS, 0 retries.
64 KiB took about 34 s of emulated time with one transfer per byte, so a
128 KiB save should take roughly 1 to 3 minutes on hardware (mGBA's link
timing is not exact).

What it does **not** show: that a real GBA BIOS starts the multiboot with a
cartridge inserted and START + SELECT held, real EEPROM / Flash chip timing,
and the EEPROM size test on a real 512-byte chip.

## Save writer test

`run-write-test.sh` runs the **write mode** of the save dumper (button R).
The host's 128 KiB Flash starts with a new save (made like
`tools/prepare-write.ps1` does), the emulated cartridge with an old one. The
harness presses R, A, and on the confirmation screen SELECT + A (or B). It
finds the screens through the host's `uiStage` variable (address from
`arm-none-eabi-nm`).

| Run | Cartridge | Expected |
|---|---|---|
| sram, flash64, eeprom8k | SRAM 32 KiB / Flash 64 KiB (Panasonic ID) / EEPROM 8 KiB | cartridge = new save, host `.sav` = old save, write state `F1` |
| flash128 | Flash 128 KiB (Sanyo ID), plain 128 KiB file without marker | same |
| repro | `FLASH1M_V103` string, but SRAM | detected as SRAM, written with plain writes |
| cancel | B instead of SELECT + A | both unchanged |
| mismatch | 32 KiB file, 64 KiB Flash cartridge | refused, both unchanged |
| undo | the host `.sav` of the flash64 run, written back | cartridge = old save again |

```sh
test/mgba-link/run-write-test.sh
```

Result on 2026-12-02 (mGBA commit 134f589): all 8 runs PASS, 0 retries.
Not covered: EEPROM 512 B (mGBA treats it as 8 KiB), Atmel / Macronix /
SST chip IDs (mGBA only emulates the Panasonic and Sanyo IDs), and real chip
timing.

`run-save-test.sh` also has a `repro` run since v0.5.0: reading a
reproduction cartridge must give back exactly the SRAM content.
