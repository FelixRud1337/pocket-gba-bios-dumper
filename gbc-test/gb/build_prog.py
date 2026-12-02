#!/usr/bin/env python3
"""Assembles the small Game Boy (SM83) program of the GBC boot ROM test and
writes it as a C header (../common/gbc_prog.h).

The program is tiny, so instead of needing a Game Boy assembler (RGBDS) in the
build, it is written here with a minimal assembler: each instruction is the
list of its bytes, and labels are resolved in two passes. The generated
header is committed, so the normal build needs only devkitARM. Run this
script again after changing the program:

    python3 gbc-test/gb/build_prog.py

What the program does (it runs on the GBA SP after the switch to GBC mode,
see docs/GBC-BOOT-TEST.md):
 1. save the CPU registers it found (they show whether the boot ROM ran),
 2. switch the LCD off, so the CPU can always read VRAM (the program itself
    lives in VRAM), and switch sound on (a beep per frame = sign of life),
 3. send a frame over the serial port, forever:
      "GBCT", variant, registers (10), 0x0000-0x08FF, 0xFF00-0xFF7F, sum16.
    The Game Boy is the serial MASTER (internal clock, 8192 Hz) and pauses
    about 1 ms between bytes; the Pocket listens as slave. (v0.1.3 had the
    Pocket as master, but on real hardware its clock never reached the GBA
    SP: the program beeped once and waited forever for the first byte.)

Instruction encodings are from the public Pan Docs CPU instruction table.
"""
import os
import sys

ORIGIN = 0x8000
HRAM_REGS = 0xFF80          # A F B C D E H L SPlo SPhi
FRAME_MAGIC = b"GBCT"
DUMP_START, DUMP_LEN = 0x0000, 0x0900
IO_START, IO_LEN = 0xFF00, 0x0080
DELAY_LOOPS = 0             # 0 = 256 loops, ~1 ms pause between bytes (Pocket re-arms)


def lo(v): return v & 0xFF
def hi(v): return (v >> 8) & 0xFF


class Asm:
    def __init__(self, origin):
        self.origin = origin
        self.items = []      # (kind, payload)

    def label(self, name): self.items.append(("label", name))
    def db(self, *b): self.items.append(("bytes", list(b)))
    def jr(self, opcode, target): self.items.append(("jr", (opcode, target)))
    def abs16(self, opcode, target): self.items.append(("abs16", (opcode, target)))

    def assemble(self):
        labels, pc = {}, self.origin
        for kind, p in self.items:
            if kind == "label":
                labels[p] = pc
            elif kind == "bytes":
                pc += len(p)
            elif kind == "jr":
                pc += 2
            else:
                pc += 3
        out, pc = [], self.origin
        for kind, p in self.items:
            if kind == "bytes":
                out += p
                pc += len(p)
            elif kind == "jr":
                op, t = p
                rel = labels[t] - (pc + 2)
                assert -128 <= rel <= 127, f"jr to {t} out of range"
                out += [op, rel & 0xFF]
                pc += 2
            elif kind == "abs16":
                op, t = p
                addr = labels[t] if isinstance(t, str) else t
                out += [op, lo(addr), hi(addr)]
                pc += 3
        return bytes(out), labels


def program():
    a = Asm(ORIGIN)
    a.label("start")
    a.db(0xF3)                                  # di
    # 1. save registers exactly as found (no instruction here changes flags)
    a.db(0xE0, lo(HRAM_REGS + 0))               # ldh [$80],a
    for i, op in enumerate([0x78, 0x79, 0x7A, 0x7B, 0x7C, 0x7D]):  # ld a,b..l
        a.db(op, 0xE0, lo(HRAM_REGS + 2 + i))   # ldh [$82+i],a
    a.db(0x08, lo(HRAM_REGS + 8), hi(HRAM_REGS + 8))  # ld [$FF88],sp
    a.db(0x31, 0xFE, 0xFF)                      # ld sp,$FFFE
    a.db(0xF5)                                  # push af (F is still the original)
    a.db(0xE1)                                  # pop hl  -> l = F
    a.db(0x7D)                                  # ld a,l
    a.db(0xE0, lo(HRAM_REGS + 1))               # ldh [$81],a
    a.db(0xAF)                                  # xor a
    a.db(0xE0, 0xFF)                            # ldh [IE],a   no interrupts
    # 2. LCD off (only during VBlank, as the hardware requires)
    a.db(0xF0, 0x40)                            # ldh a,[LCDC]
    a.db(0x87)                                  # add a,a  -> carry = bit 7
    a.jr(0x30, "lcd_off")                       # jr nc,lcd_off
    a.label("wait_vblank")
    a.db(0xF0, 0x44)                            # ldh a,[LY]
    a.db(0xFE, 144)                             # cp 144
    a.jr(0x38, "wait_vblank")                   # jr c,wait_vblank
    a.db(0xAF)                                  # xor a
    a.db(0xE0, 0x40)                            # ldh [LCDC],a
    a.label("lcd_off")
    # sound on: a short beep at the start of every frame shows on real
    # hardware that the program runs (one beep = it runs but no serial clock
    # arrives; a beep about every 5 seconds = frames are being sent)
    a.db(0x3E, 0x80, 0xE0, 0x26)                # NR52 = $80  sound on
    a.db(0x3E, 0x77, 0xE0, 0x24)                # NR50 = $77  full volume
    a.db(0x3E, 0x11, 0xE0, 0x25)                # NR51 = $11  channel 1 left+right
    a.db(0x3E, 0x80, 0xE0, 0x11)                # NR11 = $80  duty 50 %
    # 3. send frames forever
    a.label("frame")
    a.abs16(0xCD, "beep")                       # call beep
    for ch in FRAME_MAGIC:
        a.db(0x3E, ch)                          # ld a,ch
        a.abs16(0xCD, "send")                   # call send
    a.db(0x11, 0x00, 0x00)                      # ld de,0  (checksum starts after magic)
    a.abs16(0xFA, "variant")                    # ld a,[variant]
    a.abs16(0xCD, "send")
    for start, length in [(HRAM_REGS, 10), (DUMP_START, DUMP_LEN), (IO_START, IO_LEN)]:
        a.db(0x21, lo(start), hi(start))        # ld hl,start
        a.db(0x01, lo(length), hi(length))      # ld bc,length
        a.abs16(0xCD, "send_block")
    a.db(0xD5)                                  # push de
    a.db(0x7B)                                  # ld a,e
    a.abs16(0xCD, "send")
    a.db(0xD1)                                  # pop de
    a.db(0x7A)                                  # ld a,d
    a.abs16(0xCD, "send")
    a.jr(0x18, "frame")                         # jr frame

    # send_block: send BC bytes from HL
    a.label("send_block")
    a.db(0x2A)                                  # ld a,[hl+]
    a.abs16(0xCD, "send")
    a.db(0x0B)                                  # dec bc
    a.db(0x78)                                  # ld a,b
    a.db(0xB1)                                  # or c
    a.jr(0x20, "send_block")                    # jr nz,send_block
    a.db(0xC9)                                  # ret

    # send: A = byte. Adds it to the checksum DE, pauses about 1 ms (so the
    # Pocket has time to get ready for the next byte), then sends the byte
    # with the internal clock and waits until it is out.
    a.label("send")
    a.db(0xE0, 0x01)                            # ldh [SB],a
    a.db(0x83)                                  # add a,e
    a.db(0x5F)                                  # ld e,a
    a.jr(0x30, "no_carry")                      # jr nc,no_carry
    a.db(0x14)                                  # inc d
    a.label("no_carry")
    a.db(0x3E, DELAY_LOOPS)                     # ld a,DELAY_LOOPS
    a.label("delay")
    a.db(0x3D)                                  # dec a
    a.jr(0x20, "delay")                         # jr nz,delay
    a.db(0x3E, 0x81)                            # ld a,$81  start, internal clock
    a.db(0xE0, 0x02)                            # ldh [SC],a
    a.label("wait_serial")
    a.db(0xF0, 0x02)                            # ldh a,[SC]
    a.db(0x87)                                  # add a,a -> carry = bit 7
    a.jr(0x38, "wait_serial")                   # jr c,wait_serial
    a.db(0xC9)                                  # ret

    # beep: channel 1, 512 Hz, fades out in about half a second
    a.label("beep")
    a.db(0x3E, 0xF3, 0xE0, 0x12)                # NR12 = $F3  volume 15, fade
    a.db(0xAF, 0xE0, 0x13)                      # NR13 = $00
    a.db(0x3E, 0x87, 0xE0, 0x14)                # NR14 = $87  trigger, freq $700
    a.db(0xC9)                                  # ret

    a.label("variant")
    a.db(0xFF)                                  # patched by the GBA payload
    return a.assemble()


def main():
    code, labels = program()
    variant_ofs = labels["variant"] - ORIGIN
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "..", "common", "gbc_prog.h")
    lines = [
        "// GENERATED by gbc-test/gb/build_prog.py - do not edit by hand.",
        "// Game Boy (SM83) program of the GBC boot ROM test, origin 0x8000.",
        "#pragma once",
        "",
        f"#define GBC_PROG_SIZE {len(code)}",
        f"#define GBC_PROG_VARIANT_OFFSET {variant_ofs}",
        "",
        "static const unsigned char gbc_prog[GBC_PROG_SIZE] = {",
    ]
    for i in range(0, len(code), 12):
        lines.append("  " + ", ".join(f"0x{b:02X}" for b in code[i:i + 12]) + ",")
    lines += ["};", ""]
    with open(out, "w", newline="\n") as f:
        f.write("\n".join(lines))
    print(f"{len(code)} bytes, variant at +{variant_ofs}, written to {os.path.normpath(out)}")


if __name__ == "__main__":
    sys.exit(main())
