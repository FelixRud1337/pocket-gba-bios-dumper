// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// Test of the cartridge check with models of the game chips:
//   cc -Wall -Wextra -o /tmp/cartcheck test/cartcheck/test.c && /tmp/cartcheck
#include <stdint.h>
#include <stdio.h>

enum { MASK_ROM, AMD, AMD_SWAPPED, AMD_CFI_ONLY, INTEL, BAD_CONTACT, STUCK };
static int chip, mode, step, noise, danger;   // mode: 0 array, 1 ID, 2 CFI
static uint16_t rom[0x1000];

static uint16_t chipRead(uint32_t i) {
  if (chip == BAD_CONTACT && ++noise % 7 == 0)
    return (uint16_t)(rom[i] ^ 0x0100);
  if (mode == 1 && i < 2)
    return i ? 0x227E : 0x0001;
  if (mode == 2 && i >= 0x10 && i < 0x13)
    return (uint16_t)"QRY"[i - 0x10];
  return rom[i];
}

static void chipWrite(uint32_t i, uint16_t v) {
  if (i >= 0x62 && i <= 0x64)
    danger = 1;                          // GPIO registers (clock): never touched
  if (chip == MASK_ROM || chip == BAD_CONTACT)
    return;
  if (chip == INTEL) {
    if (v == 0x20 || v == 0x40 || v == 0x10 || v == 0xE8 || v == 0x60 || v == 0xD0)
      danger = 1;                        // erase, program, lock
    if (v == 0x90) mode = 1;
    if (v == 0x98) mode = 2;
    if (v == 0xFF) mode = 0;
    return;
  }
  if (chip == AMD_SWAPPED)
    v = (uint16_t)((v & ~3) | ((v & 1) << 1) | ((v >> 1) & 1));
  if (v == 0xF0 && chip != STUCK) { mode = 0; step = 0; return; }
  if (v == 0x98 && i == 0x55) { mode = 2; return; }
  if (step == 0 && i == 0x555 && v == 0xAA) step = 1;
  else if (step == 1 && i == 0x2AA && v == 0x55) step = 2;
  else if (step == 2) {
    if (v == 0x80 || v == 0xA0 || v == 0x20) danger = 1;
    if (i == 0x555 && v == 0x90 && chip != AMD_CFI_ONLY) mode = 1;
    step = 0;
  } else step = 0;
}

#define CART_READ(i) chipRead(i)
#define CART_WRITE(i, v) chipWrite(i, v)
#include "../../save-payload/source/cartcheck.c"

int main(void) {
  static const char* names[] = {"mask ROM", "AMD type", "AMD type, D0/D1 swapped", "CFI only", "Intel type",
                                "bad contact", "stuck chip"};
  static const int expect[] = {0, 1, 1, 1, 1, 0, 0};
  int bad = 0;
  for (chip = MASK_ROM; chip <= STUCK; chip++) {
    for (int i = 0; i < 0x1000; i++)
      rom[i] = (uint16_t)(i * 40503u + 77);
    mode = step = noise = danger = 0;
    int got = romIsRewritable();
    int ok = got == expect[chip] && !danger && (chip == STUCK || mode == 0);
    printf("%s  %s: %s\n", ok ? "PASS" : "FAIL", names[chip], got ? "can be rewritten" : "no answer");
    bad |= !ok;
  }
  chip = MASK_ROM;
  if (logoOk()) { printf("FAIL  wrong logo accepted\n"); bad = 1; }

  // EEPROM: what is read without a request, and the save in the chip
  static const struct { const char* name; uint8_t idle[8]; int save; int expect; } eeprom[] = {
    {"EEPROM, line low, save of zeros", {0}, 0, 1},
    {"EEPROM, line low, zeros at the start", {0}, 1, 0},      // a genuine cartridge, v0.9.0 was wrong
    {"EEPROM, line low, normal save", {0}, 2, 0},
    {"EEPROM, line high, empty save", {255, 255, 255, 255, 255, 255, 255, 255}, 3, 1},
    {"EEPROM, line high, normal save", {255, 255, 255, 255, 255, 255, 255, 255}, 2, 0},
    {"no EEPROM, address on the bus", {0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55}, 4, 2},
    {"no EEPROM, other data", {1, 2, 3, 4, 5, 6, 7, 8}, 4, 2},
  };
  for (unsigned n = 0; n < sizeof eeprom / sizeof *eeprom; n++) {
    uint8_t blocks[512];
    for (int i = 0; i < 512; i++)
      blocks[i] = eeprom[n].save == 0   ? 0
                  : eeprom[n].save == 1 ? (i < 64 ? 0 : (uint8_t)i)
                  : eeprom[n].save == 2 ? (uint8_t)(i * 7 + 3)
                  : eeprom[n].save == 3 ? 0xFF
                                        : eeprom[n].idle[i & 7];
    int got = eepromState(eeprom[n].idle, blocks, 64);
    printf("%s  %s: %s\n", got == eeprom[n].expect ? "PASS" : "FAIL", eeprom[n].name, got == 2 ? "missing" : got ? "unclear" : "found");
    bad |= got != eeprom[n].expect;
  }
  return bad;
}
