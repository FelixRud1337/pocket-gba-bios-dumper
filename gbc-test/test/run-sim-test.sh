#!/bin/sh
# PC test of the GBC boot ROM test: runs the Game Boy program in a minimal
# SM83 interpreter and checks what it writes to the screen. Needs python3.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
fail=0
for scenario in empty visible lcd_on; do
  for seed in 1 2 3 4; do
    python3 -I "$here/sm83_sim.py" "$here/../common/gbc_prog.h" "$seed" "$scenario" || fail=1
  done
done
if [ "$fail" = 0 ]; then echo "ALL PASSED"; else echo "FAILED"; exit 1; fi
