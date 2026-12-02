#!/usr/bin/env python3
"""PC test for the Game Boy program of the GBC boot ROM test.

No emulator models the GBA's built-in GBC mode, so this script checks the
program on its own: a minimal SM83 interpreter (only the instructions the
program uses) runs it the way it starts on the GBA SP (CPU at 0x0000, empty
cartridge area of zeros = a slide of NOPs into VRAM at 0x8000) until it
reaches its idle loop in HRAM. Then it reads the hex digits back from the
tile map and compares them with the expected values (count, sum, registers,
I/O, memory dump).

usage: sm83_sim.py <gbc_prog.h> <seed> <scenario>
  scenario "empty": cartridge area reads 0x00 (expected on the GBA SP)
  scenario "visible": 0x0000-0x08FF holds a test pattern (= boot ROM visible);
                      the CPU starts directly at 0x8000 here
  scenario "lcd_on": like "empty", but the LCD starts switched on (the
                     program may restart until the LCD is off, so the
                     registers are not checked)
"""
import random
import re
import sys

GB_HZ = 1048576          # machine cycles per second (normal speed)


def load_prog(path):
    text = open(path).read()
    body = text.split("{", 1)[1].split("}", 1)[0]
    data = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-F]{2})", body))
    vofs = int(re.search(r"GBC_PROG_VARIANT_OFFSET (\d+)", text).group(1))
    return bytearray(data), vofs


class GB:
    def __init__(self, rom, prog, regs, sp, lcdc):
        self.mem = bytearray(0x10000)
        self.mem[0:len(rom)] = rom
        self.mem[0x8000:0x8000 + len(prog)] = prog
        self.mem[0xFF40] = lcdc
        self.a, self.f, self.b, self.c, self.d, self.e, self.h, self.l = regs
        self.sp, self.pc, self.cycles = sp, 0, 0

    # --- memory with the few registers that matter ---
    def rd(self, addr):
        addr &= 0xFFFF
        if addr == 0xFF44:
            return (self.cycles // 114) % 154 if self.mem[0xFF40] & 0x80 else 0
        if 0x8000 <= addr < 0xA000 and self.mem[0xFF40] & 0x80:
            # LCD on: VRAM is readable only outside mode 3; keep it simple
            ly = (self.cycles // 114) % 154
            if ly < 144 and 20 <= self.cycles % 114 < 63:
                return 0xFF
        return self.mem[addr]

    def wr(self, addr, v):
        addr &= 0xFFFF
        if addr < 0x8000:
            return
        self.mem[addr] = v & 0xFF

    def fetch(self):
        v = self.rd(self.pc)
        self.pc = (self.pc + 1) & 0xFFFF
        return v

    def fetch16(self):
        lo = self.fetch()
        return lo | (self.fetch() << 8)

    def flags(self, z, n, h, c):
        self.f = (z << 7) | (n << 6) | (h << 5) | (c << 4)

    def push(self, v):
        self.sp = (self.sp - 1) & 0xFFFF; self.wr(self.sp, v >> 8)
        self.sp = (self.sp - 1) & 0xFFFF; self.wr(self.sp, v & 0xFF)

    def pop(self):
        lo = self.rd(self.sp); self.sp = (self.sp + 1) & 0xFFFF
        hi = self.rd(self.sp); self.sp = (self.sp + 1) & 0xFFFF
        return lo | (hi << 8)

    def add(self, v):
        r = self.a + v
        self.flags(int(r & 0xFF == 0), 0, int((self.a & 0xF) + (v & 0xF) > 0xF), int(r > 0xFF))
        self.a = r & 0xFF

    def step(self):
        op = self.fetch()
        regs = "bcdehl"
        cy = 1
        if op == 0x00: pass
        elif op == 0xF3: pass                               # di
        elif op == 0xE0: self.wr(0xFF00 + self.fetch(), self.a); cy = 3
        elif op == 0xF0: self.a = self.rd(0xFF00 + self.fetch()); cy = 3
        elif 0x78 <= op <= 0x7D: self.a = getattr(self, regs[op - 0x78])
        elif op == 0x5F: self.e = self.a
        elif op == 0x4F: self.c = self.a
        elif op == 0x06: self.b = self.fetch(); cy = 2
        elif op == 0xA7: self.flags(int(self.a == 0), 0, 1, 0)
        elif op == 0x3C:
            r = (self.a + 1) & 0xFF
            self.f = (int(r == 0) << 7) | (int(self.a & 0xF == 0xF) << 5) | (self.f & 0x10); self.a = r
        elif op == 0x05:
            r = (self.b - 1) & 0xFF
            self.f = (int(r == 0) << 7) | 0x40 | (int(self.b & 0xF == 0) << 5) | (self.f & 0x10); self.b = r
        elif op == 0x12: self.wr((self.d << 8) | self.e, self.a); cy = 2
        elif op == 0x13:
            de = ((self.d << 8) | self.e) + 1 & 0xFFFF; self.d, self.e = de >> 8, de & 0xFF; cy = 2
        elif op == 0xCB:
            op2 = self.fetch(); cy = 2
            if op2 != 0x37: raise RuntimeError(f"unhandled CB {op2:02X}")
            self.a = ((self.a << 4) | (self.a >> 4)) & 0xFF; self.flags(int(self.a == 0), 0, 0, 0)
        elif op == 0xE6: self.a &= self.fetch(); self.flags(int(self.a == 0), 0, 1, 0); cy = 2
        elif op == 0xF6: self.a |= self.fetch(); self.flags(int(self.a == 0), 0, 0, 0); cy = 2
        elif op == 0xC6: self.add(self.fetch()); cy = 2
        elif op == 0xC3: self.pc = self.fetch16(); cy = 4
        elif op == 0x08:
            addr = self.fetch16(); self.wr(addr, self.sp & 0xFF); self.wr(addr + 1, self.sp >> 8); cy = 5
        elif op == 0x31: self.sp = self.fetch16(); cy = 3
        elif op == 0x11: v = self.fetch16(); self.d, self.e = v >> 8, v & 0xFF; cy = 3
        elif op == 0x21: v = self.fetch16(); self.h, self.l = v >> 8, v & 0xFF; cy = 3
        elif op == 0x01: v = self.fetch16(); self.b, self.c = v >> 8, v & 0xFF; cy = 3
        elif op == 0xF5: self.push((self.a << 8) | self.f); cy = 4
        elif op == 0xD5: self.push((self.d << 8) | self.e); cy = 4
        elif op == 0xE1: v = self.pop(); self.h, self.l = v >> 8, v & 0xFF; cy = 3
        elif op == 0xD1: v = self.pop(); self.d, self.e = v >> 8, v & 0xFF; cy = 3
        elif op == 0xAF: self.a = 0; self.flags(1, 0, 0, 0)
        elif op == 0x87: self.add(self.a)
        elif op == 0x83: self.add(self.e)
        elif op == 0xB1: self.a |= self.c; self.flags(int(self.a == 0), 0, 0, 0)
        elif op == 0xFE:
            v = self.fetch(); cy = 2
            self.flags(int(self.a == v), 1, int((self.a & 0xF) < (v & 0xF)), int(self.a < v))
        elif op == 0x3E: self.a = self.fetch(); cy = 2
        elif op == 0xFA: self.a = self.rd(self.fetch16()); cy = 4
        elif op == 0x2A:
            hl = (self.h << 8) | self.l; self.a = self.rd(hl); hl = (hl + 1) & 0xFFFF
            self.h, self.l = hl >> 8, hl & 0xFF; cy = 2
        elif op == 0x0B:
            bc = ((self.b << 8) | self.c) - 1 & 0xFFFF; self.b, self.c = bc >> 8, bc & 0xFF; cy = 2
        elif op == 0x3D:
            r = (self.a - 1) & 0xFF
            self.f = (int(r == 0) << 7) | 0x40 | (int(self.a & 0xF == 0) << 5) | (self.f & 0x10); self.a = r
        elif op == 0x14:
            r = (self.d + 1) & 0xFF
            self.f = (int(r == 0) << 7) | (int(self.d & 0xF == 0xF) << 5) | (self.f & 0x10); self.d = r
        elif op in (0x18, 0x20, 0x28, 0x30, 0x38):
            rel = self.fetch(); rel = rel - 256 if rel > 127 else rel
            cond = {0x18: True, 0x20: not self.f & 0x80, 0x28: bool(self.f & 0x80), 0x30: not self.f & 0x10,
                    0x38: bool(self.f & 0x10)}[op]
            cy = 2
            if cond: self.pc = (self.pc + rel) & 0xFFFF; cy = 3
        elif op == 0xCD:
            t = self.fetch16(); self.push(self.pc); self.pc = t; cy = 6
        elif op == 0xC9: self.pc = self.pop(); cy = 4
        elif op == 0xFF: self.push(self.pc); self.pc = 0x38; cy = 4     # rst 38
        else:
            raise RuntimeError(f"unhandled opcode {op:02X} at {self.pc - 1:04X}")
        self.cycles += cy


def decode_screen(mem):
    """Reads the hex digits back from the tile map (tiles $80-$8F)."""
    rows = []
    for r in range(18):
        line = ""
        for c in range(20):
            t = mem[0x9800 + r * 32 + c]
            line += "0123456789ABCDEF"[t - 0x80] if 0x80 <= t <= 0x8F else " "
        rows.append(line.rstrip())
    return rows


def main():
    prog_path, seed, scenario = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    rnd = random.Random(seed)
    prog, vofs = load_prog(prog_path)
    variant = rnd.randrange(8)
    prog[vofs] = variant
    rom = bytearray(0x8000)
    if scenario == "visible":
        for i in range(0x900):
            rom[i] = (i * 7 + 0x31) & 0xFF if i % 5 else 0
    regs = [rnd.randrange(256) for _ in range(8)]
    regs[1] &= 0xF0
    sp = rnd.randrange(0xFF90, 0xFFF0)
    gb = GB(rom, prog, regs, sp, 0x91 if scenario == "lcd_on" else 0x00)
    if scenario == "visible":
        gb.pc = 0x8000   # pattern is data to read, not code to slide through
    while gb.pc != 0xFF90:
        gb.step()
        if gb.cycles > 10 * GB_HZ:
            raise RuntimeError("program did not reach the idle loop")
    screen = decode_screen(gb.mem)

    data = rom[:0x900]
    nz = sum(1 for b in data if b)
    total = sum(data) & 0xFFFF
    a, f, b, c, d, e, h, l = regs
    want = [f"{nz:04X} {total:04X}"]
    if scenario != "lcd_on":   # may restart before the LCD is off
        want.append("".join(f"{x:02X}" for x in (a, f, b, c, d, e, h, l)) + f"{sp:04X}")
    else:
        want.append(None)
    io = gb.mem
    want.append(" ".join(f"{io[0xFF00 + r]:02X}" for r in (0x4D, 0x50, 0x6C, 0x70)) + f" {variant:02X}")
    for r in range(15):
        want.append("".join(f"{x:02X}" for x in data[r * 8:r * 8 + 8]))
    ok = all(w is None or w == g for w, g in zip(want, screen)) and gb.mem[0xFF40] == 0x81
    print(f"seed {seed} {scenario}: count {nz:04X} sum {total:04X} -> {'OK' if ok else 'WRONG'}")
    if not ok:
        for w, g in zip(want, screen):
            print(f"  want {w!r:24} got {g!r}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
