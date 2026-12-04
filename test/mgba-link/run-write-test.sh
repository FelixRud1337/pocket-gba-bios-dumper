#!/bin/sh
# Runs the save WRITE link test: the host's .sav holds a new save, the
# emulated cartridge an old one. After the run the cartridge must hold the
# new save and the host's .sav the old one (the backup). Also checks that
# nothing changes when the user cancels or when the sizes do not match, and
# that writing the backup again restores the old save ("undo").
# Build first: see run-save-test.sh, then
#   test/mgba-link/run-write-test.sh
set -e
cd "$(dirname "$0")"
ROOT=../..
HOST=$ROOT/save-host/pocket-gba-save-dumper.gba
UI=${UI:-$(arm-none-eabi-nm "$ROOT"/save-host/pocket-gba-save-dumper.elf 2>/dev/null | awk '$3 == "uiStage" { print $1 }')}
if [ -z "$UI" ]; then
  echo "uiStage not found (build the save host first; needs arm-none-eabi-nm)"
  exit 2
fi

W=work/write
mkdir -p "$W"
python3 - "$W" <<'PY'
import random, struct, sys, zlib
w = sys.argv[1]
r = random.Random(7)
def rnd(n): return bytes(r.randrange(256) for _ in range(n))
def prepared(data):
    # Same format as tools/prepare-write.ps1
    out = bytearray(b"\xff" * 0x20000)
    out[:len(data)] = data
    out[0x10000:0x10010] = b"PGSW" + bytes([1, 0, 0, 0]) + struct.pack("<II", len(data), zlib.crc32(data))
    return bytes(out)
for name, size in [("sram", 0x8000), ("flash64", 0x10000), ("flash128", 0x20000),
                   ("eeprom8k", 0x2000)]:
    old, new = rnd(size), rnd(size)
    open("%s/%s-old.sav" % (w, name), "wb").write(old)
    open("%s/%s-new.sav" % (w, name), "wb").write(new)
    host = new if size == 0x20000 else prepared(new)
    open("%s/%s-host.sav" % (w, name), "wb").write(host)
PY

fails=0
run() {   # name, mGBA save type, receiver ROM, cart before, host .sav, expect cart, expect host, expect UI, WS, confirm
  out=work/out/write-$1
  mkdir -p "$out"
  if env WRITE_MODE=1 HOST_UI=$UI CONFIRM=${10:-A} SLAVE_SAVE_TYPE=$2 SLAVE_SAVE=$4 HOST_SAV=$5 \
       EXPECT_CART=$6 EXPECT_HOST=$7 EXPECT_UI=$8 ${9:+EXPECT_WS=$9} \
       MAX_SECONDS=900 work/linktest "$HOST" "" "$3" "$out" > "$out/result.txt" 2> "$out/mgba.log"; then
    echo "PASS  $1"
  else
    echo "FAIL  $1 (see $out/result.txt)"
    fails=$((fails + 1))
  fi
}
# (EEPROM 512 B is not tested here: mGBA does not tell it from 8 KiB, the
# payload sees an 8 KiB chip. The read test has the same limit.)
for t in "sram 1 1" "flash64 2 2" "eeprom8k 4 4"; do
  set -- $t
  run "$1" "$2" receiver/receiver_save$3.gba $W/$1-old.sav $W/$1-host.sav $W/$1-new.sav $W/$1-old.sav 2 F1
done
run flash128 3 receiver/receiver_save3.gba $W/flash128-old.sav $W/flash128-host.sav $W/flash128-new.sav $W/flash128-old.sav 2
# Reproduction cartridge: FLASH1M ID string in the ROM, but SRAM on the board
run repro 1 receiver/receiver_save3.gba $W/sram-old.sav $W/sram-host.sav $W/sram-new.sav $W/sram-old.sav 2 F1
# Canceled with B: cartridge and .sav unchanged
run cancel 1 receiver/receiver_save1.gba $W/sram-old.sav $W/sram-host.sav $W/sram-old.sav $W/sram-host.sav 3 "" B
# 32 KiB file, 64 KiB Flash cartridge: refused, nothing changed
run mismatch 2 receiver/receiver_save2.gba $W/flash64-old.sav $W/sram-host.sav $W/flash64-old.sav $W/sram-host.sav 3
# Undo: write the backup of the flash64 run back (cartridge holds the new save now)
if [ -f work/out/write-flash64/host.sav ]; then
  run undo 2 receiver/receiver_save2.gba $W/flash64-new.sav work/out/write-flash64/host.sav $W/flash64-old.sav $W/flash64-new.sav 2 F1
fi
[ "$fails" -eq 0 ]
