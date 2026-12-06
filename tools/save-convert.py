#!/usr/bin/env python3
"""
save-convert.py - convert Game Boy Advance save files between formats.

Python 3.8 or newer, standard library only (no extra packages).

Commands:
  info           FILE            Show what the file looks like (size, save type,
                                 emulator clock trailer, Pokemon Gen 3 save slots).
  eeprom-swap    IN OUT          Reverse the byte order of every 8-byte block of an
                                 EEPROM save (512 B or 8 KiB). Converts between the
                                 "raw chip" order and the order most emulators use.
                                 Running it twice gives back the original.
  resize         IN OUT SIZE     Pad (with 0xFF) or cut a save to 512, 8k, 32k, 64k
                                 or 128k. Also removes mGBA's 16-byte clock trailer.
                                 Cutting is refused if the removed part holds data,
                                 unless --force is given.
  pokemon-to-64k IN OUT          Pokemon Ruby/Sapphire/Emerald/FireRed/LeafGreen:
                                 128 KiB save -> layout for a reproduction cartridge
                                 with a 64 KiB save chip (newest save slot in the
                                 first 56 KiB, sectors 12-13 repeated at 14-15).
                                 --pad-128k writes 128 KiB (the 64 KiB twice), for
                                 tools that always write 128 KiB.
  pokemon-to-128k IN OUT         The other way: 64 KiB reproduction cartridge dump
                                 -> normal 128 KiB save for the original cartridge,
                                 emulators and Pocket cores.

The input file is never changed. An existing output file is not overwritten
unless --overwrite is given. Files bigger than 1 MiB are refused.

See docs/SAVE-CONVERTER.md for background and examples.
"""

import argparse
import os
import struct
import sys
import tempfile
import zlib

VERSION = "0.1.0"

MAX_INPUT = 1024 * 1024          # no GBA save is bigger than 128 KiB (+ trailers)
RTC_TRAILER = 16                 # mGBA appends 16 bytes of clock state

SIZES = {
    "512": 0x200,
    "8k": 0x2000,
    "32k": 0x8000,
    "64k": 0x10000,
    "128k": 0x20000,
}
KNOWN = {
    0x200: "EEPROM 512 B",
    0x2000: "EEPROM 8 KiB",
    0x8000: "SRAM 32 KiB",
    0x10000: "Flash 64 KiB (or SRAM 64 KiB on a reproduction cartridge)",
    0x20000: "Flash 128 KiB",
}

# Pokemon Gen 3 save format (pret/pokeemerald src/save.c, include/save.h)
SECTOR = 0x1000
SECTOR_DATA = 0xF80              # bytes covered by the checksum
FOOTER_ID = 0xFF4                # u16 sector id (0..13 for a save slot)
FOOTER_CHK = 0xFF6               # u16 checksum
FOOTER_SIG = 0xFF8               # u32 signature
FOOTER_CNT = 0xFFC               # u32 save counter
SIGNATURE = 0x08012025
SECTORS_PER_SLOT = 14
FULL = 0x20000
HALF = 0x10000


class ConvertError(Exception):
    """A problem with the input; the message is shown to the user."""


# ---------------------------------------------------------------- file I/O

def read_input(path):
    """Read a regular file of at most MAX_INPUT bytes."""
    try:
        st = os.stat(path)
    except OSError as e:
        raise ConvertError("cannot open %s: %s" % (path, e.strerror))
    if not os.path.isfile(path):
        raise ConvertError("%s is not a regular file" % path)
    if st.st_size > MAX_INPUT:
        raise ConvertError("%s is %d bytes; a GBA save is at most 128 KiB "
                           "(refusing files over 1 MiB)" % (path, st.st_size))
    with open(path, "rb") as f:
        data = f.read(MAX_INPUT + 1)
    if len(data) > MAX_INPUT:
        raise ConvertError("%s grew while reading; refusing it" % path)
    if not data:
        raise ConvertError("%s is empty" % path)
    return data


def write_output(path, data, src_path, overwrite):
    """Write atomically (temporary file + rename) and never onto the input."""
    if os.path.exists(path):
        try:
            if os.path.samefile(path, src_path):
                raise ConvertError("output and input are the same file; "
                                   "choose a new output name")
        except OSError:
            pass
        if not overwrite:
            raise ConvertError("%s already exists (use --overwrite to replace it)"
                               % path)
        if not os.path.isfile(path):
            raise ConvertError("%s exists and is not a regular file" % path)
    folder = os.path.dirname(os.path.abspath(path))
    fd, tmp = tempfile.mkstemp(prefix=".save-convert-", suffix=".tmp", dir=folder)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def crc32(data):
    return "%08X" % (zlib.crc32(data) & 0xFFFFFFFF)


def strip_rtc_trailer(data, notes):
    """mGBA writes the save plus 16 bytes of real-time clock state."""
    if len(data) - RTC_TRAILER in KNOWN:
        notes.append("removed a %d-byte clock trailer (mGBA format); the clock "
                     "time is not converted" % RTC_TRAILER)
        return data[:-RTC_TRAILER]
    return data


# ------------------------------------------------------- Pokemon Gen 3 slots

def gen3_checksum(sector_bytes):
    words = struct.unpack_from("<%dI" % (SECTOR_DATA // 4), sector_bytes, 0)
    s = sum(words) & 0xFFFFFFFF
    return ((s >> 16) + s) & 0xFFFF


def gen3_sector(data, index):
    """Footer of the 4 KiB sector at position index, or None if not valid."""
    off = index * SECTOR
    if off + SECTOR > len(data):
        return None
    sid, chk, sig, cnt = struct.unpack_from("<HHII", data, off + FOOTER_ID)
    if sig != SIGNATURE or sid >= SECTORS_PER_SLOT:
        return None
    if gen3_checksum(data[off:off + SECTOR]) != chk:
        return None
    return {"pos": index, "id": sid, "counter": cnt}


def gen3_slot(data, first):
    """Status of the save slot at sectors first..first+13 of a 128 KiB save."""
    sectors = [gen3_sector(data, first + i) for i in range(SECTORS_PER_SLOT)]
    valid = [s for s in sectors if s]
    ids = {s["id"] for s in valid}
    counters = {s["counter"] for s in valid}
    complete = len(ids) == SECTORS_PER_SLOT and len(counters) == 1
    return {
        "first": first,
        "valid": len(valid),
        "complete": complete,
        "counter": max(counters) if counters else None,
        "sectors": valid,
    }


def gen3_sets(data, positions):
    """All valid sectors at the given positions, grouped by save counter."""
    groups = {}
    for p in positions:
        s = gen3_sector(data, p)
        if s:
            groups.setdefault(s["counter"], {})
            # if an id appears twice with the same counter, keep the first one
            groups[s["counter"]].setdefault(s["id"], s)
    return groups


def newest_complete(groups):
    best = None
    for cnt, by_id in groups.items():
        if len(by_id) == SECTORS_PER_SLOT and (best is None or cnt > best):
            best = cnt
    return best


def is_gen3(data):
    return any(gen3_sector(data, i) for i in range(min(len(data), FULL) // SECTOR))


def trainer_name_raw(data, sector_pos):
    """First 7 bytes of save block 2 (player name, game character set)."""
    off = sector_pos * SECTOR
    return data[off:off + 7]


def decode_name(raw):
    """Gen 3 character set: only letters and digits, enough for a check."""
    out = []
    for b in raw:
        if b == 0xFF:
            break
        if 0xBB <= b <= 0xD4:
            out.append(chr(ord("A") + b - 0xBB))
        elif 0xD5 <= b <= 0xEE:
            out.append(chr(ord("a") + b - 0xD5))
        elif 0xA1 <= b <= 0xAA:
            out.append(chr(ord("0") + b - 0xA1))
        else:
            out.append("?")
    return "".join(out)


def play_time(data, sector_pos):
    off = sector_pos * SECTOR
    hours, minutes, seconds = struct.unpack_from("<HBB", data, off + 0x0E)
    return "%d:%02d:%02d" % (hours, minutes, seconds)


def describe_set(data, by_id):
    s0 = by_id[0]["pos"]
    return "player %s, play time %s" % (decode_name(trainer_name_raw(data, s0)),
                                        play_time(data, s0))


# --------------------------------------------------------------- commands

def cmd_info(args):
    data = read_input(args.file)
    notes = []
    print("File:  %s" % args.file)
    print("Size:  %d bytes (0x%X), CRC32 %s" % (len(data), len(data), crc32(data)))
    body = strip_rtc_trailer(data, notes)
    for n in notes:
        print("Note:  " + n)
    print("Type:  %s" % KNOWN.get(len(body), "unknown size (not a plain GBA save?)"))
    if len(body) not in KNOWN:
        return 0
    if all(b == 0xFF for b in body) or all(b == 0x00 for b in body):
        print("       the file is empty (all bytes are the same)")
        return 0
    if len(body) == FULL and body[:HALF] == body[HALF:]:
        print("       both 64 KiB halves are identical: probably a 64 KiB chip "
              "read as 128 KiB")
    if not is_gen3(body):
        return 0
    print("Pokemon Gen 3 save found.")
    if len(body) == FULL and body[:HALF] != body[HALF:]:
        for name, first in (("A", 0), ("B", SECTORS_PER_SLOT)):
            st = gen3_slot(body, first)
            line = "  slot %s (sectors %2d-%2d): %2d/14 valid sectors" % (
                name, first, first + 13, st["valid"])
            if st["complete"]:
                by_id = {s["id"]: s for s in st["sectors"]}
                line += ", save counter %d, %s" % (st["counter"],
                                                   describe_set(body, by_id))
            elif st["valid"]:
                line += ", INCOMPLETE"
            print(line)
        groups = gen3_sets(body, range(2 * SECTORS_PER_SLOT))
        best = newest_complete(groups)
        if best is not None:
            print("  newest complete save: counter %d (slot %s)" %
                  (best, "A" if best % 2 == 0 else "B"))
        else:
            print("  no complete save slot")
    else:
        groups = gen3_sets(body, range(min(len(body), HALF) // SECTOR))
        print("  64 KiB layout (reproduction cartridge): sectors grouped by save "
              "counter:")
        for cnt in sorted(groups, reverse=True):
            print("    counter %d: %d/14 sectors%s" % (
                cnt, len(groups[cnt]),
                (", " + describe_set(body, groups[cnt]))
                if len(groups[cnt]) == SECTORS_PER_SLOT else ""))
        best = newest_complete(groups)
        if best is None:
            print("  no complete save in the 64 KiB area")
    return 0


def cmd_eeprom_swap(args):
    data = read_input(args.input)
    notes = []
    data = strip_rtc_trailer(data, notes)
    if len(data) not in (0x200, 0x2000):
        raise ConvertError("an EEPROM save is 512 or 8192 bytes, this file is %d "
                           "bytes (SRAM and Flash saves need no byte swap)" % len(data))
    out = bytearray(len(data))
    for i in range(0, len(data), 8):
        out[i:i + 8] = data[i:i + 8][::-1]
    write_output(args.output, bytes(out), args.input, args.overwrite)
    report(args.output, out, notes)
    return 0


def cmd_resize(args):
    data = read_input(args.input)
    notes = []
    data = strip_rtc_trailer(data, notes)
    target = SIZES[args.size]
    if len(data) < target:
        if len(data) == FULL // 2 and target == FULL and is_gen3(data):
            notes.append("this looks like a 64 KiB Pokemon reproduction save; "
                         "pokemon-to-128k is probably what you want")
        out = data + b"\xFF" * (target - len(data))
    else:
        cut = data[target:]
        if cut and not (all(b == 0xFF for b in cut) or all(b == 0 for b in cut)):
            if not args.force:
                raise ConvertError(
                    "the last %d bytes hold data; cutting them would lose it "
                    "(use --force if you are sure)" % len(cut))
            notes.append("cut %d bytes that held data (--force)" % len(cut))
        if len(data) == FULL and target == HALF and is_gen3(data):
            notes.append("this is a Pokemon Gen 3 save; pokemon-to-64k keeps the "
                         "newest save, plain cutting may not")
        out = data[:target]
    write_output(args.output, out, args.input, args.overwrite)
    report(args.output, out, notes)
    return 0


def cmd_pokemon_to_64k(args):
    data = read_input(args.input)
    notes = []
    data = strip_rtc_trailer(data, notes)
    if len(data) == FULL and data[:HALF] != data[HALF:]:
        groups = gen3_sets(data, range(2 * SECTORS_PER_SLOT))
    elif len(data) in (FULL, HALF):
        raise ConvertError("this file is already in the 64 KiB layout (or both "
                           "halves are identical)")
    else:
        raise ConvertError("expected a 128 KiB Pokemon save, got %d bytes" % len(data))
    best = newest_complete(groups)
    if best is None:
        raise ConvertError("no complete save slot found (14 sectors with a valid "
                           "signature and checksum); is this a Pokemon Gen 3 save?")
    by_id = groups[best]
    out = bytearray(b"\xFF" * HALF)
    for sid, s in by_id.items():
        src = s["pos"] * SECTOR
        dst = (s["pos"] % SECTORS_PER_SLOT) * SECTOR
        out[dst:dst + SECTOR] = data[src:src + SECTOR]
    # A 64 KiB chip ignores the bank switch, so the game's second slot
    # (sectors 14-27) reads sectors 14, 15, 0, 1, ... 11. Copying sectors 12
    # and 13 to 14 and 15 makes that view a complete copy of the same save:
    # the game finds two good slots and shows no "save file is corrupted".
    out[14 * SECTOR:16 * SECTOR] = out[12 * SECTOR:14 * SECTOR]
    notes.append("kept the newest save (counter %d, %s)" % (best, describe_set(data, by_id)))
    notes.append("not kept (no room in 64 KiB): the older backup save, Hall of "
                 "Fame, Trainer Hill / Battle Recorder data")
    check_repro_layout(out, best)
    if args.pad_128k:
        out = out + out     # what a 64 KiB chip looks like when read as 128 KiB
    write_output(args.output, bytes(out), args.input, args.overwrite)
    report(args.output, out, notes)
    return 0


def cmd_pokemon_to_128k(args):
    data = read_input(args.input)
    notes = []
    data = strip_rtc_trailer(data, notes)
    if len(data) == FULL and data[:HALF] == data[HALF:]:
        notes.append("both halves of the input are identical; using the first")
        data = data[:HALF]
    if len(data) != HALF:
        raise ConvertError("expected a 64 KiB reproduction cartridge save, got %d "
                           "bytes" % len(data))
    groups = gen3_sets(data, range(HALF // SECTOR))
    best = newest_complete(groups)
    if best is None:
        raise ConvertError("no complete save found in the 64 KiB file (14 sectors "
                           "with the same counter); is this a Pokemon Gen 3 save?")
    by_id = groups[best]
    out = bytearray(b"\xFF" * FULL)
    slot = (best % 2) * SECTORS_PER_SLOT    # the game reads this slot for the counter
    for sid, s in by_id.items():
        src = s["pos"] * SECTOR
        dst = (slot + sid) * SECTOR
        out[dst:dst + SECTOR] = data[src:src + SECTOR]
    notes.append("kept the newest save (counter %d, %s)" % (best, describe_set(data, by_id)))
    check_gen3_output(out, best)
    write_output(args.output, bytes(out), args.input, args.overwrite)
    report(args.output, out, notes)
    return 0


def check_repro_layout(out, counter):
    """Self-check: both slot views of a bank-less 64 KiB chip hold the save."""
    data = bytes(out)
    for positions in (range(0, 14), [14, 15] + list(range(0, 12))):
        sectors = [gen3_sector(data, p) for p in positions]
        if not all(sectors) or {s["id"] for s in sectors} != set(range(14)) \
                or {s["counter"] for s in sectors} != {counter}:
            raise ConvertError("internal check failed; nothing was written")


def check_gen3_output(out, counter):
    """Self-check before writing: the slot the game reads must be complete."""
    slot = (counter % 2) * SECTORS_PER_SLOT
    st = gen3_slot(bytes(out), slot)
    if not (st["complete"] and st["counter"] == counter):
        raise ConvertError("internal check failed; nothing was written")


def report(path, data, notes):
    for n in notes:
        print("Note: " + n)
    print("Wrote %s (%d bytes, CRC32 %s)" % (path, len(data), crc32(bytes(data))))


def main(argv=None):
    p = argparse.ArgumentParser(
        prog="save-convert.py",
        description="Convert Game Boy Advance save files (version %s)." % VERSION)
    p.add_argument("--version", action="version", version=VERSION)
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("info", help="show what a save file looks like")
    s.add_argument("file")
    s.set_defaults(func=cmd_info)

    for name, func, helptext in (
            ("eeprom-swap", cmd_eeprom_swap, "reverse each 8-byte block (EEPROM)"),
            ("pokemon-to-64k", cmd_pokemon_to_64k, "128 KiB Pokemon save -> 64 KiB repro"),
            ("pokemon-to-128k", cmd_pokemon_to_128k, "64 KiB repro Pokemon save -> 128 KiB")):
        s = sub.add_parser(name, help=helptext)
        s.add_argument("input")
        s.add_argument("output")
        s.add_argument("--overwrite", action="store_true",
                       help="replace the output file if it exists")
        if name == "pokemon-to-64k":
            s.add_argument("--pad-128k", action="store_true",
                           help="write 128 KiB (the 64 KiB result twice)")
        s.set_defaults(func=func)

    s = sub.add_parser("resize", help="pad or cut to a standard size")
    s.add_argument("input")
    s.add_argument("output")
    s.add_argument("size", choices=sorted(SIZES, key=SIZES.get))
    s.add_argument("--force", action="store_true",
                   help="cut even if the removed part holds data")
    s.add_argument("--overwrite", action="store_true",
                   help="replace the output file if it exists")
    s.set_defaults(func=cmd_resize)

    args = p.parse_args(argv)
    try:
        return args.func(args)
    except ConvertError as e:
        print("Error: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
