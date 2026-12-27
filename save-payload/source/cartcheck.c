// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// See cartcheck.h. The two macros are replaced by a chip model in
// test/cartcheck/test.c.
#include "cartcheck.h"

#ifndef CART_READ
#define CART_READ(i)     (((volatile uint16_t*)0x08000000)[i])
#define CART_WRITE(i, v) (((volatile uint16_t*)0x08000000)[i] = (v))
#endif

// Halfwords that change in the ID mode (0, 1) or the CFI mode (0x10..0x12)
static const uint8_t places[] = {0, 1, 0x10, 0x11, 0x12};
#define PLACES 5

static void snapshot(uint16_t* out) {
  for (int i = 0; i < PLACES; i++)
    out[i] = CART_READ(places[i]);
}

static bool same(const uint16_t* a, const uint16_t* b) {
  for (int i = 0; i < PLACES; i++)
    if (a[i] != b[i])
      return false;
  return true;
}

// Back to normal reading: 0xF0 for AMD type chips, 0xFF for Intel type chips
static void reset(void) {
  CART_WRITE(0, 0xF0);
  CART_WRITE(0, 0xFF);
  CART_WRITE(0, 0xF0);
  for (int i = 0; i < 64; i++)
    (void)CART_READ(0);
}

// kind 0: ID mode, 1: the same with data lines D0 and D1 swapped (common on
// reproductions), 2: CFI query. Intel type chips react to the 0x90 or 0x98.
static bool answers(int kind) {
  uint16_t before[PLACES], during[PLACES], after[PLACES];
  snapshot(before);
  if (kind < 2) {
    CART_WRITE(0x555, kind ? 0xA9 : 0xAA);
    CART_WRITE(0x2AA, kind ? 0x56 : 0x55);
    CART_WRITE(0x555, 0x90);
  } else {
    CART_WRITE(0x55, 0x98);
  }
  snapshot(during);
  reset();
  snapshot(after);
  // The game must be readable again afterwards. If it is not, the contacts
  // are bad (or a chip is stuck): that is no proof of anything.
  return !same(before, during) && same(before, after);
}

bool romIsRewritable(void) {
  for (int kind = 0; kind < 3; kind++)
    if (answers(kind) && answers(kind))   // twice: no false alarm by a bad contact
      return true;
  return false;
}

// An EEPROM needs a request to show a block. Without one it holds its data line
// still: all ones or all zeros (seen on real chips and in emulators). Anything
// else in its place (SRAM, the game itself, nothing) shows the same pattern
// with and without a request. If everything is one single value, it can be a
// real chip with an empty save as well as no chip: unclear.
int eepromState(const uint8_t* idle, const uint8_t* blocks, int count) {
  for (int i = 0; i < count * 8; i++)
    if (blocks[i] != idle[i & 7])
      return EEPROM_FOUND;
  for (int i = 0; i < 8; i++)
    if (idle[i] != idle[0] || (idle[0] != 0x00 && idle[0] != 0xFF))
      return EEPROM_ABSENT;
  return EEPROM_UNCLEAR;
}

// The logo itself is not in this program, only its CRC32. The bits that games
// may use (debug flags at 0x9C, key number at 0x9E) do not count.
bool logoOk(void) {
  uint32_t crc = 0xFFFFFFFF;
  for (uint32_t a = 0x04; a < 0xA0; a++) {
    uint8_t v = (uint8_t)(CART_READ(a >> 1) >> ((a & 1) * 8));
    if (a == 0x9C)
      v &= 0x7B;
    if (a == 0x9E)
      v &= 0xFC;
    crc ^= v;
    for (int k = 0; k < 8; k++)
      crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
  }
  return ~crc == 0xD0BEB55E;
}
