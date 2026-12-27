// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// Screens of the save payload, drawn straight into the bitmap of video mode 3.
// Small on purpose: the whole program is sent over the cable and has to fit
// into the block RAM of the Pocket Link Tool core.
// Nothing here switches interrupts off, so the link keeps answering while a
// screen is being drawn.
#include "ui.h"
#include "ui_data.h"

// `make UI_TITLE="..." UI_TAG="..."` changes the title bar
#ifndef UI_TITLE
#define UI_TITLE "Save Dumper"
#endif
#ifndef UI_TAG
#define UI_TAG "v0.10.0"
#endif

#define C(rgb) ((u16)((((rgb) >> 19) & 31) | (((rgb) >> 11) & 31) << 5 | (((rgb) >> 3) & 31) << 10))

#define BG_A     C(0x8888D0)
#define BG_B     C(0x9898D8)
#define BAR      C(0x383890)
#define BAR_HI   C(0x6868C0)
#define BAR_TOP  C(0x5050A8)
#define BAR_LO   C(0x202060)
#define W_SHADOW C(0x5858A0)
#define W_EDGE   C(0x303080)
#define W_LIGHT  C(0xA8B0F0)
#define PAPER    C(0xF8F8F8)
#define TRACK    C(0xD8D8E8)
#define FILL     C(0x40B048)
#define PLUG_BIG   C(0xC0C0C8)
#define PLUG_SMALL C(0x7848B0)

// Text colour and its shadow
static const u16 inks[][2] = {
  {C(0x404048), C(0xC8C8D8)},   // INK
  {C(0x6868A0), C(0xD8D8E8)},   // MUTED
  {C(0xD83020), C(0xF0C8C0)},   // RED
  {C(0x208030), C(0xC0E8C0)},   // GREEN
  {C(0xF8F8F8), C(0x181850)},   // WHITE
  {C(0xA8A8E8), C(0x181850)},   // LILAC
};

static void rect(int x, int y, int w, int h, u16 colour) {
  for (; h > 0; h--, y++)
    fillRow(&vid_mem[y * SCREEN_WIDTH + x], w, colour);
}

// Rectangle with round corners, radius 1 to 4
static void roundRect(int x, int y, int w, int h, int radius, u16 colour) {
  static const u8 cut[5][4] = {{0}, {1}, {2, 1}, {3, 2, 1}, {4, 2, 1, 1}};
  for (int i = 0; i < h; i++) {
    int k = i < h - 1 - i ? i : h - 1 - i;
    int c = k < 4 ? cut[radius][k] : 0;
    rect(x + c, y + i, w - 2 * c, 1, colour);
  }
}

static const u8* glyph(char c) {
  return font[(c < FONT_FIRST || c > FONT_LAST ? '?' : c) - FONT_FIRST];
}

static int width(const char* s) {
  int w = -1;
  while (*s)
    w += (glyph(*s++)[0] & 7) + 1;
  return w;
}

static int drawText(int x, int y, const char* s, u16 colour) {
  for (; *s; s++) {
    const u8* g = glyph(*s);
    int w = g[0] & 7;
    if (x + w >= SCREEN_WIDTH)
      break;
    fillGlyph(&vid_mem[y * SCREEN_WIDTH + x], g, colour);
    x += w + 1;
  }
  return x;
}

int uiText(int x, int y, const char* s, int colour) {
  drawText(x + 1, y, s, inks[colour][1]);
  drawText(x, y + 1, s, inks[colour][1]);
  drawText(x + 1, y + 1, s, inks[colour][1]);
  return drawText(x, y, s, inks[colour][0]);
}

void uiInit(void) {
  rect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, BAR);
  REG_DISPCNT = DCNT_MODE3 | DCNT_BG2;
}

void uiFoot(const char* s) {
  rect(0, 148, SCREEN_WIDTH, 12, BAR);
  uiText(120 - width(s) / 2, 150, s, WHITE);
}

void uiFootA(const char* s) {
  uiFoot("");
  roundRect(8, 149, 11, 9, 3, PAPER);
  drawText(11, 150, "A", BAR);
  uiText(22, 150, s, WHITE);
}

void uiScreen(const char* foot) {
  rect(0, 0, SCREEN_WIDTH, 20, BAR);
  rect(0, 1, SCREEN_WIDTH, 1, BAR_TOP);
  rect(0, 18, SCREEN_WIDTH, 1, BAR_HI);
  rect(0, 19, SCREEN_WIDTH, 1, BAR_LO);
  uiText(8, 6, UI_TITLE, WHITE);
  uiText(232 - width(UI_TAG), 6, UI_TAG, LILAC);
  fillPattern(20, 146, BG_A, BG_B);
  rect(0, 146, SCREEN_WIDTH, 1, BAR_HI);
  rect(0, 147, SCREEN_WIDTH, 1, BAR);
  uiFoot(foot);
  roundRect(10, 29, 224, 112, 4, W_SHADOW);
  roundRect(8, 27, 224, 112, 4, W_EDGE);
  roundRect(9, 28, 222, 110, 4, W_LIGHT);
  roundRect(11, 30, 218, 106, 3, PAPER);
}

void uiClear(int y0, int y1) {
  rect(14, y0, 212, y1 - y0, PAPER);
}

void uiLines(const char* a, int colourA, const char* b, int colourB) {
  uiClear(ROW_1 - 4, 134);
  uiText(COL_1, ROW_1, a, colourA);
  uiText(COL_1, ROW_2, b, colourB);
}

void uiGame(const char* title, const char* type) {
  static const u16 pal[4] = {C(0x101018), C(0x707078), C(0x48A848), C(0xA8A8B0)};
  for (int y = 0; y < 15; y++)
    for (int x = 0; x < 20; x++)
      vid_mem[(38 + y) * SCREEN_WIDTH + 18 + x] = pal[(cartArt[y][x >> 2] >> (6 - 2 * (x & 3))) & 3];
  uiText(47, 37, title, INK);
  rect(47, 49, 170, 9, PAPER);
  uiText(47, 49, type, MUTED);
}

// A plug in its real colour, then the rest of the line
static void plug(int y, const char* name, u16 colour, int ink, const char* rest) {
  int w = width(name) + 8;
  roundRect(30, y - 2, w, 11, 3, colour);
  drawText(34, y, name, inks[ink][0]);
  uiText(34 + w, y, rest, INK);
}

void uiTurn(void) {
  uiText(COL_1, 38, "Fast way: turn the cable", INK);
  uiText(COL_1, 57, "1", RED);
  uiText(30, 57, "Pull out both plugs.", INK);
  uiText(COL_1, 72, "2", RED);
  plug(72, "Small plug", PLUG_SMALL, WHITE, "into this GBA,");
  plug(87, "Big plug", PLUG_BIG, INK, "into the Pocket.");
  uiText(COL_1, 102, "3", RED);
  uiText(30, 102, "Press A on this GBA.", INK);
  uiText(COL_1, ROW_2, "Both stay switched on.", MUTED);
}

static int barY;
static u32 barShown;

void uiBarStart(int y, const char* label) {
  barY = y;
  barShown = 0xFFFFFFFF;
  uiClear(y - 2, y + 24);
  uiText(COL_1, y, label, INK);
  roundRect(COL_1, y + 13, 204, 9, 2, W_EDGE);
  uiBar(0);
}

void uiBar(u32 percent) {
  if (percent > 100)
    percent = 100;
  if (percent == barShown)
    return;
  barShown = percent;
  char t[5];
  char* p = t;
  if (percent == 100)
    *p++ = '1';
  if (percent >= 10)
    *p++ = (char)('0' + (percent / 10) % 10);
  *p++ = (char)('0' + percent % 10);
  *p++ = '%';
  *p = '\0';
  rect(196, barY, 27, 9, PAPER);
  uiText(222 - width(t), barY, t, INK);
  rect(20, barY + 15, 200, 5, TRACK);
  rect(20, barY + 15, 2 * percent, 5, FILL);
}
