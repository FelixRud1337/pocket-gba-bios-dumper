#!/usr/bin/env python3
"""Assembles the small Game Boy (SM83) program of the GBC boot ROM test and
writes it as a C header (../common/gbc_prog.h).

The program is small, so instead of needing a Game Boy assembler (RGBDS) in
the build, it is written here with a minimal assembler: each instruction is
the list of its bytes, and labels are resolved in two passes. The generated
header is committed, so the normal build needs only devkitARM. Run this
script again after changing the program:

    python3 gbc-test/gb/build_prog.py

What the program does (it runs on the GBA SP after the switch to GBC mode,
see docs/GBC-BOOT-TEST.md):
 1. save the CPU registers it found (they show whether the boot ROM ran),
 2. switch the LCD off (the program itself lives in VRAM), switch sound on
    and beep once (sign of life),
 3. count the non-zero bytes in GB memory 0x0000-0x08FF (the boot ROM area)
    and add them up (16-bit sum),
 4. show everything as hexadecimal numbers ON THE GBA SP SCREEN, then wait
    in a 2-byte loop in HRAM (the CPU cannot run code from VRAM while the
    LCD is on).

Screen layout (one character = one hex digit):
  row 0   NNNN SSSS            non-zero count, sum of 0x0000-0x08FF
  row 1   AAFFBBCCDDEEHHLLSPSP start registers A F B C D E H L SP
  row 2   K1 B5 OP SV VV       FF4D, FF50, FF6C, FF70, test bits
  rows 3-17                    bytes 0x0000-0x0077, 8 per row

Earlier versions sent the data over the link cable to the Pocket. On real
hardware the Pocket's GBA core neither gave nor took the clock of the
Normal (8-bit) serial mode, so the result is now shown on screen.

Instruction encodings are from the public Pan Docs CPU instruction table.
"""
import os
import sys

ORIGIN = 0x8000
HRAM_REGS = 0xFF80          # A F B C D E H L SPlo SPhi
HRAM_COUNT = 0xFF8A         # non-zero count lo, hi
HRAM_SUM = 0xFF8C           # sum lo, hi
HRAM_IDLE = 0xFF90          # 2-byte idle loop "jr -2"
FONT_VRAM = 0x8800          # tiles $80-$8F in $8800 addressing mode
MAP = 0x9800

# 8x8 font for 0-9 A-F, '#' = ink. Written from scratch.
FONT = [
    [" ### ", "#   #", "#  ##", "# # #", "##  #", "#   #", " ### "],
    ["  #  ", " ##  ", "  #  ", "  #  ", "  #  ", "  #  ", " ### "],
    [" ### ", "#   #", "    #", "   # ", "  #  ", " #   ", "#####"],
    [" ### ", "#   #", "    #", "  ## ", "    #", "#   #", " ### "],
    ["   # ", "  ## ", " # # ", "#  # ", "#####", "   # ", "   # "],
    ["#####", "#    ", "#### ", "    #", "    #", "#   #", " ### "],
    [" ### ", "#    ", "#### ", "#   #", "#   #", "#   #", " ### "],
    ["#####", "    #", "   # ", "  #  ", " #   ", " #   ", " #   "],
    [" ### ", "#   #", "#   #", " ### ", "#   #", "#   #", " ### "],
    [" ### ", "#   #", "#   #", " ####", "    #", "    #", " ### "],
    [" ### ", "#   #", "#   #", "#####", "#   #", "#   #", "#   #"],
    ["#### ", "#   #", "#   #", "#### ", "#   #", "#   #", "#### "],
    [" ### ", "#   #", "#    ", "#    ", "#    ", "#   #", " ### "],
    ["#### ", "#   #", "#   #", "#   #", "#   #", "#   #", "#### "],
    ["#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#####"],
    ["#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#    "],
]


def font_bytes():
    out = []
    for glyph in FONT:
        rows = [0] + [int("".join("1" if c == "#" else "0" for c in r), 2) << 2 for r in glyph]
        out += rows        # 8 rows: blank top row + 7 glyph rows
    return out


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
    # sound on and one beep: channel 1, 512 Hz, fades out in ~0.5 s
    a.db(0x3E, 0x80, 0xE0, 0x26)                # NR52 = $80  sound on
    a.db(0x3E, 0x77, 0xE0, 0x24)                # NR50 = $77  full volume
    a.db(0x3E, 0x11, 0xE0, 0x25)                # NR51 = $11  channel 1 left+right
    a.db(0x3E, 0x80, 0xE0, 0x11)                # NR11 = $80  duty 50 %
    a.db(0x3E, 0xF3, 0xE0, 0x12)                # NR12 = $F3  volume 15, fade
    a.db(0xAF, 0xE0, 0x13)                      # NR13 = $00
    a.db(0x3E, 0x87, 0xE0, 0x14)                # NR14 = $87  trigger

    # 3. count non-zero bytes and sum over $0000-$08FF
    a.db(0xAF)                                  # xor a
    a.db(0xE0, lo(HRAM_COUNT), 0xE0, lo(HRAM_COUNT + 1))
    a.db(0x21, 0x00, 0x00)                      # ld hl,$0000
    a.db(0x11, 0x00, 0x00)                      # ld de,$0000  sum
    a.label("count_loop")
    a.db(0x2A)                                  # ld a,[hl+]
    a.db(0x4F)                                  # ld c,a
    a.db(0x83)                                  # add a,e
    a.db(0x5F)                                  # ld e,a
    a.jr(0x30, "no_carry")                      # jr nc,no_carry
    a.db(0x14)                                  # inc d
    a.label("no_carry")
    a.db(0x79)                                  # ld a,c
    a.db(0xA7)                                  # and a
    a.jr(0x28, "count_next")                    # jr z,count_next
    a.db(0xF0, lo(HRAM_COUNT), 0x3C, 0xE0, lo(HRAM_COUNT))   # count lo += 1
    a.jr(0x20, "count_next")                    # jr nz,count_next
    a.db(0xF0, lo(HRAM_COUNT + 1), 0x3C, 0xE0, lo(HRAM_COUNT + 1))
    a.label("count_next")
    a.db(0x7C)                                  # ld a,h
    a.db(0xFE, 0x09)                            # cp $09
    a.jr(0x20, "count_loop")                    # jr nz,count_loop
    a.db(0x7B, 0xE0, lo(HRAM_SUM))              # ld a,e / ldh [sum],a
    a.db(0x7A, 0xE0, lo(HRAM_SUM + 1))          # ld a,d / ldh [sum+1],a

    # font: 16 tiles at $8800, each row byte twice (2 bits per pixel = colour 3)
    a.abs16(0x21, "font")                       # ld hl,font
    a.db(0x11, lo(FONT_VRAM), hi(FONT_VRAM))    # ld de,$8800
    a.db(0x06, 128)                             # ld b,128
    a.label("font_loop")
    a.db(0x2A, 0x12, 0x13, 0x12, 0x13)          # ld a,[hl+] / ld [de],a / inc de (x2)
    a.db(0x05)                                  # dec b
    a.jr(0x20, "font_loop")

    # 4. text. The map is 0 (= blank tile at $9000) everywhere else.
    a.db(0x11, lo(MAP), hi(MAP))                # row 0: count, sum
    a.db(0xF0, lo(HRAM_COUNT + 1)); a.abs16(0xCD, "print_byte")
    a.db(0xF0, lo(HRAM_COUNT)); a.abs16(0xCD, "print_byte")
    a.db(0x13)                                  # inc de (space)
    a.db(0xF0, lo(HRAM_SUM + 1)); a.abs16(0xCD, "print_byte")
    a.db(0xF0, lo(HRAM_SUM)); a.abs16(0xCD, "print_byte")
    a.db(0x11, lo(MAP + 32), hi(MAP + 32))      # row 1: registers
    a.db(0x21, lo(HRAM_REGS), hi(HRAM_REGS), 0x06, 8)
    a.abs16(0xCD, "print_block")
    a.db(0xF0, lo(HRAM_REGS + 9)); a.abs16(0xCD, "print_byte")
    a.db(0xF0, lo(HRAM_REGS + 8)); a.abs16(0xCD, "print_byte")
    a.db(0x11, lo(MAP + 64), hi(MAP + 64))      # row 2: I/O + test bits
    for reg in (0x4D, 0x50, 0x6C, 0x70):
        a.db(0xF0, reg); a.abs16(0xCD, "print_byte"); a.db(0x13)
    a.abs16(0xFA, "variant"); a.abs16(0xCD, "print_byte")
    a.db(0x21, 0x00, 0x00)                      # rows 3-17: bytes $0000-$0077
    a.db(0x11, lo(MAP + 96), hi(MAP + 96))
    a.label("dump_loop")
    a.db(0x06, 8)                               # ld b,8
    a.abs16(0xCD, "print_block")
    a.db(0x7B, 0xC6, 16, 0x5F)                  # ld a,e / add a,16 / ld e,a
    a.jr(0x30, "dump_nc")
    a.db(0x14)                                  # inc d
    a.label("dump_nc")
    a.db(0x7D, 0xFE, 0x78)                      # ld a,l / cp $78
    a.jr(0x20, "dump_loop")

    # palette 0: colour 0 white, colours 1-3 black
    a.db(0x3E, 0x80, 0xE0, 0x68)                # BCPS = $80 (index 0, auto increment)
    a.db(0x3E, 0xFF, 0xE0, 0x69, 0x3E, 0x7F, 0xE0, 0x69)
    a.db(0xAF)
    for _ in range(6):
        a.db(0xE0, 0x69)
    a.db(0xE0, 0x42, 0xE0, 0x43)                # SCY = SCX = 0
    # idle loop in HRAM, then LCD on ($8800 tiles, map $9800, BG on) and jump
    a.db(0x3E, 0x18, 0xE0, lo(HRAM_IDLE))       # jr
    a.db(0x3E, 0xFE, 0xE0, lo(HRAM_IDLE + 1))   # -2
    a.db(0x3E, 0x81, 0xE0, 0x40)                # LCDC = $81
    a.db(0xC3, lo(HRAM_IDLE), hi(HRAM_IDLE))    # jp $FF90

    # print_byte: A as two hex digits (tiles $80-$8F) at [DE], DE += 2
    a.label("print_byte")
    a.db(0x4F)                                  # ld c,a
    a.db(0xCB, 0x37)                            # swap a
    a.db(0xE6, 0x0F, 0xF6, 0x80)                # and $0F / or $80
    a.db(0x12, 0x13)                            # ld [de],a / inc de
    a.db(0x79)                                  # ld a,c
    a.db(0xE6, 0x0F, 0xF6, 0x80)
    a.db(0x12, 0x13)
    a.db(0xC9)                                  # ret
    # print_block: B bytes from HL
    a.label("print_block")
    a.db(0x2A)                                  # ld a,[hl+]
    a.abs16(0xCD, "print_byte")
    a.db(0x05)                                  # dec b
    a.jr(0x20, "print_block")
    a.db(0xC9)

    a.label("variant")
    a.db(0xFF)                                  # patched by the GBA payload
    a.label("font")
    a.db(*font_bytes())
    code, labels = a.assemble()
    assert len(code) < FONT_VRAM - ORIGIN, "program would overlap the font"
    return code, labels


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
