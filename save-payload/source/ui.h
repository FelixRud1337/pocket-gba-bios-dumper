// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// Screens of the save payload: title bar, one window, line at the bottom.
#pragma once
#include <tonc.h>

// Text colours
enum { INK, MUTED, RED, GREEN, WHITE, LILAC };

// Heights of the text lines in the window
enum { ROW_SAVE = 65, ROW_CHECK = 81, ROW_NOTE = 92, ROW_1 = 106, ROW_2 = 120 };
#define COL_1 18    // left edge of the text
#define COL_2 78    // second column

void uiInit(void);
// New empty screen with a text in the bottom line
void uiScreen(const char* foot);
void uiFoot(const char* s);
// Bottom line with a button: (A) s
void uiFootA(const char* s);
// Text on the screen, returns the x position behind it
int uiText(int x, int y, const char* s, int colour);
// Clears the rows y0..y1-1 of the window
void uiClear(int y0, int y1);
// The two lines at the bottom of the window
void uiLines(const char* a, int colourA, const char* b, int colourB);
void uiGame(const char* title, const char* type);
// How to turn the cable for the fast way
void uiTurn(void);
// Progress bar; y = its text line. Call uiBarStart first, uiBar as often as you like
void uiBarStart(int y, const char* label);
void uiBar(u32 percent);

// uifill.iwram.c
IWRAM_CODE void fillRow(u16* p, int n, u16 colour);
IWRAM_CODE void fillGlyph(u16* p, const u8* rows, u16 colour);
IWRAM_CODE void fillPattern(int y0, int y1, u16 a, u16 b);
