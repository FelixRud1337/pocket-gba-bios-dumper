// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// Test of the comparison of two saves, with made-up saves:
//   cc -Wall -Wextra -fsanitize=address,undefined -o /tmp/compare test/compare/test.c && /tmp/compare
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../save-payload/source/compare.c"

static uint8_t a[0x20000], b[0x20000];
static int bad = 0, runs = 0;

static void put32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

// one of the 32 sections; name in ASCII (capital letters)
static void section(uint8_t* save, int at, int id, uint32_t count, const char* name, int h, int m) {
  uint8_t* p = save + at * 0x1000;
  memset(p, 0, 0x1000);
  memset(p, 0xFF, 8);
  for (int i = 0; name[i]; i++) p[i] = (uint8_t)(name[i] - 'A' + 0xBB);
  p[0x0E] = (uint8_t)h; p[0x0F] = (uint8_t)(h >> 8); p[0x10] = (uint8_t)m;
  p[0xFF4] = (uint8_t)id;
  put32(p + 0xFF8, 0x08012025);
  put32(p + 0xFFC, count);
}

static void mc(uint8_t* save, uint32_t at, const void* d, int n) {
  for (int i = 0; i < n; i++) save[(at + i) ^ 7] = ((const uint8_t*)d)[i];
}

static void player(uint8_t* save, int n, const char* status, const char* name, int hearts) {
  uint8_t h = (uint8_t)(hearts * 8);
  mc(save, 0x34 + 16 * n, status, 4);
  mc(save, 0x80 + 0x500 * n + 0x80, name, 6);
  mc(save, 0x80 + 0x500 * n + 0xAB, &h, 1);
}

static void check(const char* what, uint32_t size, bool minish, int dir, int kind, int message, int who,
                  const char* c0, const char* c1) {
  CmpSide s[2];
  uint8_t t[CMP_TEXT_SIZE];
  cmpRead(&s[0], a, size, minish);
  cmpRead(&s[1], b, size, minish);
  cmpText(t, s, minish, !memcmp(a, b, size), dir);
  int n = who > 0 ? who - 1 : 0;
  bool ok = t[0] == kind && t[1] == message && t[3] == '1' + n;
  if (c0) ok = ok && !memcmp(&t[CMP_CELL(0, n)], c0, strlen(c0)) && !memcmp(&t[CMP_CELL(1, n)], c1, strlen(c1));
  runs++;
  if (ok) return;
  bad++;
  printf("FAIL %s: kind %d message %d player %c\n  '%.16s'\n  '%.16s'\n", what, t[0], t[1], t[3],
         &t[CMP_CELL(0, n)], &t[CMP_CELL(1, n)]);
}

int main(void) {
  const uint32_t big = 0x20000, small = 0x2000;
  memset(a, 0xFF, big);
  memset(b, 0xFF, big);
  check("empty saves", big, false, 1, CMP_UNKNOWN, CMP_SAME, 0, NULL, NULL);
  section(a, 3, 0, 7, "OLD", 99, 1);
  section(a, 17, 0, 8, "LUKE", 18, 8);             // the newer one
  section(a, 18, 1, 9, "WRONG", 50, 0);            // not section 0
  check("new save is empty", big, false, 1, CMP_POKEMON, CMP_WARN_EMPTY, 0, "0LUKE   118:08 ", "3empty");
  check("target is empty", big, false, 2, CMP_POKEMON, CMP_DIFFERENT, 0, "0LUKE   118:08 ", "3empty");
  section(b, 0, 0, 9, "LUKE", 20, 41);
  check("look", big, false, 0, CMP_POKEMON, CMP_POCKET_LONGER, 0, "0LUKE   018:08 ", "0LUKE   120:41 ");
  check("to the cartridge", big, false, 1, CMP_POKEMON, CMP_POCKET_LONGER, 0, "0LUKE   018:08 ", "0LUKE   120:41 ");
  check("warning", big, false, 2, CMP_POKEMON, CMP_WARN_LONGER, 0, "0LUKE   218:08 ", "0LUKE   120:41 ");
  section(b, 0, 0, 9, "LUKE", 0, 38);
  check("warning 2", big, false, 1, CMP_POKEMON, CMP_WARN_LONGER, 0, "0LUKE   118:08 ", "0LUKE   20:38 ");
  section(b, 0, 0, 9, "LUKE", 18, 8);
  check("same time", big, false, 1, CMP_POKEMON, CMP_DIFFERENT, 0, "0LUKE   018:08 ", "0LUKE   018:08 ");
  section(b, 0, 0, 9, "ABCDEFG", 65535, 255);
  check("silly values", big, false, 0, CMP_POKEMON, CMP_POCKET_LONGER, 0, "0LUKE   ", "0ABCDEFG1999:59");
  check("half a save", 0x8000, false, 0, CMP_POKEMON, CMP_POCKET_LONGER, 0, NULL, NULL);
  check("tiny save", 0x200, false, 0, CMP_UNKNOWN, CMP_DIFFERENT, 0, NULL, NULL);
  memcpy(b, a, big);
  check("same", big, false, 1, CMP_POKEMON, CMP_SAME, 0, "0LUKE   018:08 ", "0LUKE   018:08 ");

  memset(a, 0, big);
  memset(b, 0, big);
  player(a, 0, "3ZCM", "LUKE\0\0", 3);
  player(b, 0, "3ZCM", "LUKE\0\0", 15);
  player(a, 1, "3ZCM", "ZELDA\0", 7);
  player(b, 1, "DelF", "ZELDA\0", 7);              // deleted: the old data is still there
  player(b, 2, "INIT", "NOBODY", 3);
  check("minish 1", small, true, 0, CMP_MINISH, CMP_EACH_PLAYER, 0, "0LUKE   0\x7F" "3", "0LUKE   115");
  check("minish: only there", small, true, 1, CMP_MINISH, CMP_WARN_ONLY, 2, "0ZELDA  1\x7F" "7", "3empty");
  check("minish: hearts", small, true, 2, CMP_MINISH, CMP_WARN_HEARTS, 1, "0LUKE   0\x7F" "3", "0LUKE   115");
  player(a, 1, "DelF", "ZELDA\0", 7);
  check("minish: fine", small, true, 1, CMP_MINISH, CMP_EACH_PLAYER, 0, NULL, NULL);
  check("minish: too small", 0x200, true, 1, CMP_MINISH, CMP_EACH_PLAYER, 0, "3empty", "3empty");

  // rubbish must never crash, and every character must be printable
  srand(1);
  for (int r = 0; r < 300; r++) {
    for (uint32_t i = 0; i < big; i++) { a[i] = (uint8_t)rand(); b[i] = (uint8_t)rand(); }
    section(a, r % 32, 0, (uint32_t)rand(), "", rand(), rand());
    for (int i = 0; i < 14; i++) a[(r % 32) * 0x1000 + i] = (uint8_t)rand();
    for (int n = 0; n < 3; n++) mc(b, 0x34 + 16 * n, "3ZCM", 4);
    CmpSide s[2];
    uint8_t t[CMP_TEXT_SIZE];
    for (int m = 0; m < 2; m++) {
      cmpRead(&s[0], a, big, m);
      cmpRead(&s[1], b, big, m);
      cmpText(t, s, m, false, r % 3);
      for (int i = 2; i < CMP_TEXT_SIZE; i++)
        if (t[i] < 0x20 || t[i] > 0x7F) { bad++; printf("FAIL rubbish %d: %02X at %d\n", r, t[i], i); }
    }
    runs++;
  }
  printf("%s compare: %d cases\n", bad ? "FAIL" : "PASS", runs);
  return bad != 0;
}
