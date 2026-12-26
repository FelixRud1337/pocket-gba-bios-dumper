// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// The slow parts of drawing a screen (ui.c) as ARM code in IWRAM, so a new
// screen is there within a few frames. No DMA: it would hold up the
// interrupt that answers the Pocket.
#include "ui.h"

void fillRow(u16* p, int n, u16 colour) {
  if (((u32)p & 2) && n > 0) {
    *p++ = colour;
    n--;
  }
  u32 two = colour | ((u32)colour << 16);
  for (; n >= 2; n -= 2, p += 2)
    *(vu32*)p = two;
  if (n > 0)
    *p = colour;
}

// One character: 8 rows of 5 pixels in bits 7..3
void fillGlyph(u16* p, const u8* rows, u16 colour) {
  for (int r = 0; r < 8; r++, p += SCREEN_WIDTH)
    for (u32 bits = rows[r] & 0xF8, c = 0; bits; bits = (bits << 1) & 0xFF, c++)
      if (bits & 0x80)
        p[c] = colour;
}

// Diamonds of 16 pixels behind the window
void fillPattern(int y0, int y1, u16 a, u16 b) {
  u16* p = &vid_mem[y0 * SCREEN_WIDTH];
  for (int y = y0; y < y1; y++)
    for (int x = 0; x < SCREEN_WIDTH; x++)
      *p++ = (((x + y) ^ (x - y)) & 16) ? b : a;
}
