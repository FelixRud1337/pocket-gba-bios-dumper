// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// Compares two saves of the same game. The saves may be damaged or belong to
// another game: every value is checked or limited before it is used.
//
// Where the values are:
//   Pokemon (Ruby, Sapphire, Emerald, FireRed, LeafGreen): sections of 4 KiB,
//     each ends with its number (0xFF4), a signature (0xFF8) and a counter
//     (0xFFC); the highest counter is the newest save. Section 0 starts with
//     the name and the play time.
//     https://bulbapedia.bulbagarden.net/wiki/Save_data_structure_(Generation_III)
//   The Minish Cap: three players; the game writes every 8 bytes backwards.
//     https://github.com/zeldaret/tmc (include/save.h)
#include "compare.h"

#define SECTION     0x1000u
#define SECTION_SIG 0x08012025u

static uint32_t get32(const uint8_t* p) {
  return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

// Character of a Pokemon game -> ASCII
static char pokemonChar(uint8_t c) {
  static const char umlaut[] = "AOUaou";
  if (c >= 0xBB && c <= 0xD4)
    return (char)('A' + c - 0xBB);
  if (c >= 0xD5 && c <= 0xEE)
    return (char)('a' + c - 0xD5);
  if (c >= 0xA1 && c <= 0xAA)
    return (char)('0' + c - 0xA1);
  if (c >= 0xF1 && c <= 0xF6)
    return umlaut[c - 0xF1];
  if (c == 0x00)
    return ' ';
  if (c == 0xAB)
    return '!';
  if (c == 0xAD)
    return '.';
  if (c == 0xAE)
    return '-';
  return '?';
}

static void readPokemon(CmpSide* s, const uint8_t* save, uint32_t size) {
  const uint8_t* best = 0;
  uint32_t newest = 0;
  for (uint32_t at = 0; at + SECTION <= size; at += SECTION) {
    const uint8_t* p = save + at;
    uint32_t count = get32(p + 0xFFC);
    if (get32(p + 0xFF8) != SECTION_SIG || p[0xFF4] != 0 || p[0xFF5] != 0)
      continue;
    if (!best || count > newest) {
      best = p;
      newest = count;
    }
  }
  if (!best)
    return;
  s->used = 1;
  for (int i = 0; i < 7 && best[i] != 0xFF; i++)
    s->name[0][i] = pokemonChar(best[i]);
  uint32_t hours = best[0x0E] | best[0x0F] << 8;
  uint32_t minutes = best[0x10];
  s->value[0] = (uint16_t)((hours > 999 ? 999 : hours) * 60 + (minutes > 59 ? 59 : minutes));
}

// Byte `at` as the game sees it
static uint8_t minishByte(const uint8_t* save, uint32_t at) {
  return save[at ^ 7];
}

static void readMinish(CmpSide* s, const uint8_t* save, uint32_t size) {
  static const char valid[] = "3ZCM";   // a deleted player has "DelF", an unused one "INIT"
  if (size < 0x2000)
    return;
  for (uint32_t n = 0; n < 3; n++) {
    uint32_t slot = 0x80 + n * 0x500;
    bool ok = true;
    for (uint32_t i = 0; i < 4; i++)
      if (minishByte(save, 0x34 + n * 0x10 + i) != (uint8_t)valid[i])
        ok = false;
    if (!ok)
      continue;
    s->used |= (uint8_t)(1 << n);
    for (uint32_t i = 0; i < 6; i++) {
      uint8_t c = minishByte(save, slot + 0x80 + i);
      if (c == 0)
        break;
      s->name[n][i] = c >= 0x20 && c <= 0x7E ? (char)c : '?';
    }
    uint32_t hearts = minishByte(save, slot + 0xAB) / 8;
    s->value[n] = (uint16_t)hearts;   // at most 31
  }
}

void cmpRead(CmpSide* s, const uint8_t* save, uint32_t size, bool minish) {
  s->used = 0;
  for (int n = 0; n < 3; n++) {
    s->value[n] = 0;
    for (int i = 0; i < 7; i++)
      s->name[n][i] = ' ';
  }
  if (minish)
    readMinish(s, save, size);
  else
    readPokemon(s, save, size);
}

// value as text, 6 characters: "123:45 " from the left, or hearts, 2 digits
static void putValue(uint8_t* t, uint32_t v, bool hearts) {
  if (hearts) {
    if (v >= 10)
      t[0] = (uint8_t)('0' + v / 10);
    else
      t[0] = 0x7F;   // as wide as a digit
    t[1] = (uint8_t)('0' + v % 10);
    return;
  }
  uint32_t h = v / 60, m = v % 60;
  if (h >= 100)
    *t++ = (uint8_t)('0' + h / 100);
  if (h >= 10)
    *t++ = (uint8_t)('0' + h / 10 % 10);
  *t++ = (uint8_t)('0' + h % 10);
  *t++ = ':';
  *t++ = (uint8_t)('0' + m / 10);
  *t = (uint8_t)('0' + m % 10);
}

void cmpText(uint8_t* text, const CmpSide side[2], bool minish, bool same, int direction) {
  int target = direction == CMP_TO_CART ? 0 : direction == CMP_TO_POCKET ? 1 : -1;
  int kind = minish ? CMP_MINISH : (side[0].used | side[1].used) ? CMP_POKEMON : CMP_UNKNOWN;
  int message = same ? CMP_SAME : minish ? CMP_EACH_PLAYER : CMP_DIFFERENT;
  int player = 0;

  for (int i = 0; i < CMP_TEXT_SIZE; i++)
    text[i] = ' ';

  // the first warning counts; a missing player is worse than fewer hearts
  int only = -1, more = -1;
  for (int n = 2; n >= 0; n--) {
    bool has[2] = {(side[0].used >> n) & 1, (side[1].used >> n) & 1};
    int better = has[0] && (!has[1] || side[0].value[n] > side[1].value[n])   ? 0
                 : has[1] && (!has[0] || side[1].value[n] > side[0].value[n]) ? 1
                                                                              : -1;
    if (target >= 0 && better == target) {
      if (!has[1 - target])
        only = n;
      else
        more = n;
    }
    if (kind == CMP_POKEMON && n == 0 && has[0] && has[1] && better >= 0)
      message = better ? CMP_POCKET_LONGER : CMP_CART_LONGER;
    for (int s = 0; s < 2; s++) {
      uint8_t* cell = &text[CMP_CELL(s, n)];
      cell[0] = CMP_INK;
      cell[8] = CMP_INK;
      if (!has[s]) {
        static const char empty[] = "empty";
        cell[0] = CMP_GREY;
        for (int i = 0; i < 5; i++)
          cell[1 + i] = (uint8_t)empty[i];
        continue;
      }
      for (int i = 0; i < 7; i++)
        cell[1 + i] = (uint8_t)side[s].name[n][i];
      putValue(&cell[9], side[s].value[n], minish);
      if (better == s)
        cell[8] = CMP_GREEN;
      else if (better >= 0 && better == target && !minish)
        cell[8] = CMP_RED;
    }
  }
  if (only >= 0) {
    player = only;
    message = minish ? CMP_WARN_ONLY : CMP_WARN_EMPTY;
  } else if (more >= 0) {
    player = more;
    message = minish ? CMP_WARN_HEARTS : CMP_WARN_LONGER;
  }
  text[0] = (uint8_t)kind;
  text[1] = (uint8_t)message;
  text[2] = CMP_RED;
  text[3] = (uint8_t)('1' + player);
}
