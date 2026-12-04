#!/bin/sh
# Runs the link meter (link-meter/) in mGBA: the host multiboots the payload
# into the receiver stand-in, then measures Multi-Play and Normal mode.
# mGBA cannot turn the cable around, so the test ends at part 2.
# Build first (from the project root):
#   make link-meter
#   make -C test/mgba-link/receiver
#   test/mgba-link/build-harness.sh
# Usage: run-meter-test.sh [bios.bin]   (no argument: mGBA's built-in BIOS)
set -e
cd "$(dirname "$0")"
ROOT=../..
out=work/out/meter
mkdir -p "$out"
if METER_MODE=1 MAX_SECONDS=120 PAYLOAD=$ROOT/link-meter/payload/link_meter_payload_mb.gba \
     work/linktest "$ROOT/link-meter/host/pocket-link-meter.gba" "${1:-}" receiver/receiver.gba "$out" \
     > "$out/result.txt" 2> "$out/mgba.log"; then
  echo "PASS  link meter (log in $out/result.txt)"
else
  echo "FAIL  link meter (see $out/result.txt)"
  exit 1
fi
