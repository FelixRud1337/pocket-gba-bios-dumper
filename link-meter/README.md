# Link meter (research)

Measures what the link port can do between the Analogue Pocket (openFPGA GBA
core) and a real GBA / GBA SP, with the original GBA link cable (AGB-005).
Goal: find a faster way to move a cartridge save than the save dumper's
current ~1 minute for 128 KiB, and compare GBA cores.

| Part | Runs on | Role |
|---|---|---|
| `host/` → `pocket-link-meter.gba` | Pocket | multiboots the payload, then measures (part 1) and answers (part 2) |
| `payload/` | GBA / GBA SP, no cartridge | answers (part 1), then measures (part 2) |
| `common/` | both | test sequence (`meter.c`) and the time-critical loops (`link.iwram.c`, ARM code in IWRAM) |

## What is measured

The device holding the **small (purple) plug** is the Multi-Play parent and
runs the tests ("controller"); the other one answers ("responder").

1. **Multi-Play (16 bit)** at 115200 bps with 0/10/50/100 µs pause between
   transfers, and at 57600/38400/9600 bps. Every value the parent sends is
   answered by the child (`value ^ 0x2AAA`), the answer arrives with the next
   transfer. Counted: correct, late (answer of the transfer before), none
   (`0xFFFF`), other, error flag. Speed = 2 bytes per transfer.
2. **Normal mode 32 bit** at 256 kHz and 2 MHz with 0/2/5/10/20/50 µs pause.
   The controller is the clock master and sends 2000 numbered words with a
   check value (`testWord()`), then an END word. The responder polls with
   interrupts off, re-arms right after every word and counts correct,
   corrupt and missing words. Speed = 4 bytes per word, controller → responder.
   It also records what came back on SI (the responder offers `~word`).
   With the AGB-005 cable the parent's SI is grounded, so nothing should come
   back: Normal mode over this cable is one-way.
3. **Part 2:** the cable is turned around (small plug into the GBA). Now the
   GBA measures and the Pocket answers: this is the direction a fast save
   dumper needs (GBA → Pocket). The Pocket logs what it received.

Mode and speed changes use Multi-Play commands at 115200 bps (see `meter.h`).
If a speed change fails, both sides fall back to 115200 bps (the responder
after 2 s without a transfer).

## Results

- Screen of the controller: three pages (A = next page, START = continue).
- The Pocket ROM writes a text log into its 32 KiB SRAM (`"PLMT"` at
  `0x4000`, text from `0x4100`, same place as the BIOS dumper), stored as
  `Saves/gba/common/pocket-link-meter.sav` when the core is quit. Read it with
  `tools/read-log.ps1 -SavPath ...`. The `.sav` contains only this log.

## Emulator test

`test/mgba-link/run-meter-test.sh` runs part 1 in mGBA (two linked GBAs,
real multiboot into the receiver stand-in). mGBA cannot turn the cable
around, so part 2 is not covered there. mGBA's link timing is not cycle
exact; the numbers it shows are not hardware results.

## Why Normal mode is interesting

Expected best case (2 MHz, 32 bit): about 200 KB/s, i.e. a 128 KiB save in
under a second, compared to about 5 KB/s with Multi-Play. The mincer-ray core
(v1.1.0) implements Normal mode (`gba_serial_normal.vhd`); an earlier test of
this project (GBC boot ROM experiment) saw no Normal-mode clock with the core
used at that time.
