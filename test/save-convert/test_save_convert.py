#!/usr/bin/env python3
"""Tests for tools/save-convert.py with made-up save data (no game files).

Run from the project root:  python3 -I test/save-convert/test_save_convert.py
"""
import importlib.util
import io
import os
import random
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stdout, redirect_stderr

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "..", "tools", "save-convert.py")
spec = importlib.util.spec_from_file_location("save_convert", TOOL)
sc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sc)

SECTOR = 0x1000


def make_sector(sid, counter, rng):
    data = bytearray(rng.getrandbits(8) for _ in range(sc.SECTOR_DATA))
    if sid == 0:
        data[0:7] = bytes([0xC5, 0xBB, 0xC7, 0xBF, 0xFF, 0, 0])   # "KAME"
    sec = bytearray(b"\x00" * SECTOR)
    sec[:sc.SECTOR_DATA] = data
    struct.pack_into("<HHII", sec, sc.FOOTER_ID, sid, sc.gen3_checksum(bytes(sec)),
                     sc.SIGNATURE, counter)
    return sec


def make_128k(counter_a, counter_b, rot_a=0, rot_b=5, seed=1):
    rng = random.Random(seed)
    out = bytearray(b"\xFF" * 0x20000)
    for slot, cnt, rot in ((0, counter_a, rot_a), (1, counter_b, rot_b)):
        if cnt is None:
            continue
        for sid in range(14):
            pos = slot * 14 + (sid + rot) % 14
            out[pos * SECTOR:(pos + 1) * SECTOR] = make_sector(sid, cnt, rng)
    return bytes(out)


def slot_payload(data, positions):
    """Sector id -> sector bytes without the counter field."""
    res = {}
    for p in positions:
        s = sc.gen3_sector(data, p)
        if s:
            b = bytearray(data[p * SECTOR:(p + 1) * SECTOR])
            b[sc.FOOTER_CNT:sc.FOOTER_CNT + 4] = b"\0\0\0\0"
            res.setdefault(s["counter"], {})[s["id"]] = bytes(b)
    return res


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def path(self, name):
        return os.path.join(self.d, name)

    def put(self, name, data):
        with open(self.path(name), "wb") as f:
            f.write(data)
        return self.path(name)

    def get(self, name):
        with open(self.path(name), "rb") as f:
            return f.read()

    def run_tool(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = sc.main(list(argv))
        return rc, out.getvalue(), err.getvalue()


class Pokemon(Base):
    def check_repro_views(self, data, counter):
        for positions in (range(14), [14, 15] + list(range(12))):
            ids = set()
            for p in positions:
                s = sc.gen3_sector(data, p)
                self.assertIsNotNone(s)
                self.assertEqual(s["counter"], counter)
                ids.add(s["id"])
            self.assertEqual(ids, set(range(14)))

    def test_to_64k_newest_in_slot_a(self):
        src = make_128k(10, 9)
        self.put("in.sav", src)
        rc, out, err = self.run_tool("pokemon-to-64k", self.path("in.sav"), self.path("o.sav"))
        self.assertEqual(rc, 0, err)
        o = self.get("o.sav")
        self.assertEqual(len(o), 0x10000)
        self.check_repro_views(o, 10)
        self.assertEqual(slot_payload(o, range(14))[10], slot_payload(src, range(14))[10])

    def test_to_64k_newest_in_slot_b(self):
        src = make_128k(10, 11, rot_b=9)
        self.put("in.sav", src)
        rc, out, err = self.run_tool("pokemon-to-64k", self.path("in.sav"), self.path("o.sav"))
        self.assertEqual(rc, 0, err)
        o = self.get("o.sav")
        self.check_repro_views(o, 11)
        self.assertEqual(slot_payload(o, range(14))[11], slot_payload(src, range(14, 28))[11])

    def test_to_64k_pad(self):
        self.put("in.sav", make_128k(4, 3))
        rc, _, err = self.run_tool("pokemon-to-64k", self.path("in.sav"), self.path("o.sav"), "--pad-128k")
        self.assertEqual(rc, 0, err)
        o = self.get("o.sav")
        self.assertEqual(len(o), 0x20000)
        self.assertEqual(o[:0x10000], o[0x10000:])

    def test_roundtrip(self):
        src = make_128k(20, 21)
        self.put("in.sav", src)
        self.assertEqual(self.run_tool("pokemon-to-64k", self.path("in.sav"), self.path("a.sav"))[0], 0)
        self.assertEqual(self.run_tool("pokemon-to-128k", self.path("a.sav"), self.path("b.sav"))[0], 0)
        b = self.get("b.sav")
        self.assertEqual(len(b), 0x20000)
        # counter 21 is odd: the game reads slot B for it
        st = sc.gen3_slot(b, 14)
        self.assertTrue(st["complete"])
        self.assertEqual(st["counter"], 21)
        self.assertEqual(slot_payload(b, range(14, 28))[21], slot_payload(src, range(14, 28))[21])

    def test_to_128k_after_aliased_game_save(self):
        # 64 KiB chip after the game saved counter 31 into "slot B" = 14,15,0..11
        rng = random.Random(3)
        chip = bytearray(b"\xFF" * 0x10000)
        for sid in range(14):
            pos = sid
            chip[pos * SECTOR:(pos + 1) * SECTOR] = make_sector(sid, 30, rng)
        phys = [14, 15] + list(range(12))
        for sid in range(14):
            p = phys[(sid + 3) % 14]
            chip[p * SECTOR:(p + 1) * SECTOR] = make_sector(sid, 31, rng)
        self.put("chip.sav", bytes(chip) + b"\x01" * 16)    # with mGBA clock trailer
        rc, out, err = self.run_tool("pokemon-to-128k", self.path("chip.sav"), self.path("b.sav"))
        self.assertEqual(rc, 0, err)
        self.assertIn("clock trailer", out)
        st = sc.gen3_slot(self.get("b.sav"), 14)
        self.assertTrue(st["complete"])
        self.assertEqual(st["counter"], 31)

    def test_incomplete_refused(self):
        src = bytearray(make_128k(5, None))
        src[3 * SECTOR + 10] ^= 0xFF          # break one checksum
        self.put("in.sav", bytes(src))
        rc, _, err = self.run_tool("pokemon-to-64k", self.path("in.sav"), self.path("o.sav"))
        self.assertEqual(rc, 1)
        self.assertIn("no complete save slot", err)
        self.assertFalse(os.path.exists(self.path("o.sav")))

    def test_not_pokemon_refused(self):
        self.put("in.sav", bytes(random.Random(5).getrandbits(8) for _ in range(0x20000)))
        rc, _, err = self.run_tool("pokemon-to-64k", self.path("in.sav"), self.path("o.sav"))
        self.assertEqual(rc, 1)

    def test_info_runs(self):
        self.put("in.sav", make_128k(7, 6))
        rc, out, _ = self.run_tool("info", self.path("in.sav"))
        self.assertEqual(rc, 0)
        self.assertIn("counter 7", out)
        self.assertIn("KAME", out)


class Generic(Base):
    def test_eeprom_swap_twice_is_identity(self):
        src = bytes(random.Random(7).getrandbits(8) for _ in range(0x2000))
        self.put("e.sav", src)
        self.assertEqual(self.run_tool("eeprom-swap", self.path("e.sav"), self.path("s.sav"))[0], 0)
        s = self.get("s.sav")
        self.assertEqual(s[0:8], src[0:8][::-1])
        self.assertEqual(self.run_tool("eeprom-swap", self.path("s.sav"), self.path("t.sav"))[0], 0)
        self.assertEqual(self.get("t.sav"), src)

    def test_eeprom_swap_wrong_size(self):
        self.put("e.sav", b"\0" * 0x8000)
        self.assertEqual(self.run_tool("eeprom-swap", self.path("e.sav"), self.path("s.sav"))[0], 1)

    def test_resize_pad_and_cut(self):
        self.put("a.sav", b"\x12" * 0x200)
        self.assertEqual(self.run_tool("resize", self.path("a.sav"), self.path("b.sav"), "8k")[0], 0)
        b = self.get("b.sav")
        self.assertEqual(b[:0x200], b"\x12" * 0x200)
        self.assertEqual(b[0x200:], b"\xFF" * (0x2000 - 0x200))
        self.assertEqual(self.run_tool("resize", self.path("b.sav"), self.path("c.sav"), "512")[0], 0)
        self.assertEqual(self.get("c.sav"), b"\x12" * 0x200)

    def test_resize_cut_with_data_refused(self):
        self.put("a.sav", b"\x12" * 0x2000)
        rc, _, err = self.run_tool("resize", self.path("a.sav"), self.path("b.sav"), "512")
        self.assertEqual(rc, 1)
        self.assertEqual(self.run_tool("resize", self.path("a.sav"), self.path("b.sav"), "512", "--force")[0], 0)

    def test_rtc_trailer_removed(self):
        self.put("a.sav", b"\x00" * 0x20000 + b"\x55" * 16)
        rc, out, _ = self.run_tool("resize", self.path("a.sav"), self.path("b.sav"), "128k")
        self.assertEqual(rc, 0)
        self.assertEqual(len(self.get("b.sav")), 0x20000)


class Safety(Base):
    def test_too_big_refused(self):
        self.put("big.sav", b"\0" * (sc.MAX_INPUT + 1))
        rc, _, err = self.run_tool("info", self.path("big.sav"))
        self.assertEqual(rc, 1)
        self.assertIn("refusing", err)

    def test_empty_refused(self):
        self.put("e.sav", b"")
        self.assertEqual(self.run_tool("info", self.path("e.sav"))[0], 1)

    def test_directory_refused(self):
        os.mkdir(self.path("dir"))
        self.assertEqual(self.run_tool("info", self.path("dir"))[0], 1)

    def test_missing_file(self):
        self.assertEqual(self.run_tool("info", self.path("nope.sav"))[0], 1)

    def test_no_overwrite_without_flag(self):
        self.put("in.sav", b"\0" * 0x200)
        self.put("out.sav", b"keep")
        rc, _, err = self.run_tool("eeprom-swap", self.path("in.sav"), self.path("out.sav"))
        self.assertEqual(rc, 1)
        self.assertEqual(self.get("out.sav"), b"keep")

    def test_never_writes_onto_input(self):
        self.put("in.sav", b"\x01" * 0x200)
        rc, _, err = self.run_tool("eeprom-swap", self.path("in.sav"), self.path("in.sav"), "--overwrite")
        self.assertEqual(rc, 1)
        self.assertEqual(self.get("in.sav"), b"\x01" * 0x200)

    def test_no_temp_files_left(self):
        self.put("in.sav", b"\x01" * 0x200)
        self.run_tool("eeprom-swap", self.path("in.sav"), self.path("o.sav"))
        self.assertEqual(sorted(os.listdir(self.d)), ["in.sav", "o.sav"])


if __name__ == "__main__":
    unittest.main(verbosity=1)
