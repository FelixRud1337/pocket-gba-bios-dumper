#!/bin/sh
# Runs the save dumper link test: one run per save type, plus a cartridge
# without save memory. Each "cartridge" is a receiver ROM that carries the ID
# string of a save library (receiver_saveN.gba), its emulated save memory is
# filled with random test data, and the test passes when the host's .sav
# holds exactly that data.
# Build first (from the project root):
#   make
#   for v in 1 2 3 4; do make -C test/mgba-link/receiver TARGET=receiver_save$v BUILD=build_save$v SAVE_TAG_ID=$v; done
#   make -C test/mgba-link/receiver
#   test/mgba-link/build-harness.sh
# Usage: run-save-test.sh [bios.bin]   (no argument: mGBA's built-in BIOS)
set -e
cd "$(dirname "$0")"
ROOT=../..
BIOS=${1:-}
HOST=$ROOT/save-host/pocket-gba-save-dumper.gba
# Symbol addresses for the fast mode runs (or set UI / SKIP yourself)
NM=${NM:-arm-none-eabi-nm}
UI=${UI:-$($NM "$ROOT"/save-host/pocket-gba-save-dumper.elf 2>/dev/null | awk '$3 == "uiStage" { print $1 }')}
SKIP=${SKIP:-$($NM "$ROOT"/save-payload/save_payload_mb.elf 2>/dev/null | awk '$3 == "fastSkipPlugCheck" { print $1 }')}
if [ -z "$UI" ] || [ -z "$SKIP" ]; then
  echo "uiStage / fastSkipPlugCheck not found (build first; needs arm-none-eabi-nm, or set UI and SKIP)"
  exit 2
fi

mkdir -p work/saves
python3 - <<'PY'
import random
r = random.Random(42)
for name, size in [("sram", 0x8000), ("flash64", 0x10000), ("flash128", 0x20000),
                   ("eeprom8k", 0x2000), ("eeprom512", 0x200)]:
    with open("work/saves/%s.sav" % name, "wb") as f:
        f.write(bytes(r.randrange(256) for _ in range(size)))
PY

fails=0
run() {   # name, mGBA save type, receiver ROM, expected host status [, save file] ; FAST=0/1
  out=work/out/save-$1${FAST:+-fast$FAST}
  mkdir -p "$out"
  if SAVE_MODE=1 HOST_UI=$UI SLAVE_SKIP=$SKIP FAST=${FAST:-0} SLAVE_SAVE_TYPE=$2 SLAVE_SAVE=work/saves/${5:-$1}.sav EXPECT_STATUS=$4 \
       MAX_SECONDS=900 work/linktest "$HOST" "$BIOS" "$3" "$out" > "$out/result.txt" 2> "$out/mgba.log"; then
    echo "PASS  $1 ${FAST:+(fast=$FAST)}"
  else
    echo "FAIL  $1 ${FAST:+(fast=$FAST)} (see $out/result.txt)"
    fails=$((fails + 1))
  fi
}
run sram      1 receiver/receiver_save1.gba 1
run flash64   2 receiver/receiver_save2.gba 1
run flash128  3 receiver/receiver_save3.gba 1
run eeprom8k  4 receiver/receiver_save4.gba 1
run eeprom512 5 receiver/receiver_save4.gba 1
run no-save   1 receiver/receiver.gba       4 sram
# Reproduction cartridge: FLASH1M ID string, but SRAM. Reading must not
# change the SRAM (v0.4.x sent the bank switch command into it).
run repro     1 receiver/receiver_save3.gba 1 sram
# Fast mode (v0.6.0): the GBA sends in Normal mode (the harness re-plugs the cable the other way round)
FAST=1
run sram      1 receiver/receiver_save1.gba 1
run flash64   2 receiver/receiver_save2.gba 1
run flash128  3 receiver/receiver_save3.gba 1
run eeprom8k  4 receiver/receiver_save4.gba 1
run eeprom512 5 receiver/receiver_save4.gba 1
FAST=
[ "$fails" -eq 0 ]
