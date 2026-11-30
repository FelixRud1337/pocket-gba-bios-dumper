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
