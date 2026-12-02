#!/bin/sh
# PC test of the GBC boot ROM test: simulates the Game Boy program with a
# Pocket clocking the serial port and checks the received frames.
# Needs python3 and a C compiler (gcc/cc). Run from anywhere.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
work="$here/work"
mkdir -p "$work"
cc -O2 -Wall -o "$work/test_frame" "$here/test_frame.c"
fail=0
for scenario in empty visible lcd_on; do
  for seed in 1 2 3 4 5 6 7 8; do
    python3 -I "$here/sm83_sim.py" "$here/../common/gbc_prog.h" \
      "$work/stream.bin" "$seed" "$scenario"
    "$work/test_frame" "$work/stream.bin" "$work/stream.bin.expect" "$scenario" || fail=1
  done
done
if [ "$fail" = 0 ]; then echo "ALL PASSED"; else echo "FAILED"; exit 1; fi
