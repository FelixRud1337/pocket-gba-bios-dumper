#!/bin/sh
# Runs the mGBA link test in three variants. Before: `make` in the project
# root, `make -C test/mgba-link/receiver`, and ./build-harness.sh.
# Usage: run-test.sh <Cult-of-GBA bios.bin>
# Exit code 0 only if all variants pass.
set -e
cd "$(dirname "$0")"
ROOT=../..
CULT=${1:?usage: run-test.sh <Cult-of-GBA bios.bin>}
NM=arm-none-eabi-nm
[ -n "$DEVKITARM" ] && [ -x "$DEVKITARM/bin/arm-none-eabi-nm" ] && NM="$DEVKITARM/bin/arm-none-eabi-nm"
RCV_ST=$($NM receiver/receiver.elf | awk '$3=="st"{print $1}')
RCV_BOOTDELAY=$($NM receiver/receiver.elf | awk '$3=="bootDelay"{print $1}')
export RCV_ST RCV_BOOTDELAY
export PAYLOAD=$ROOT/payload/payload_mb.gba

fails=0
for delay in 0 600 3000; do
  out=work/out/gba-on-after-${delay}-frames
  mkdir -p "$out"
  if BOOT_DELAY=$delay work/linktest "$ROOT/host/pocket-gba-bios-dumper.gba" "$CULT" \
       receiver/receiver.gba "$out" > "$out/result.txt" 2>"$out/mgba.log"; then
    echo "PASS  GBA listens after $delay frames"
  else
    echo "FAIL  GBA listens after $delay frames (see $out/result.txt)"
    fails=$((fails + 1))
  fi
done
[ "$fails" -eq 0 ]
