// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// Compares two saves of the same game: who plays, how far? See docs/SAVE-DUMPER.md.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Which games we can look into
enum { CMP_UNKNOWN = 0, CMP_POKEMON = 1, CMP_MINISH = 2 };

// The text for the Pocket: 128 bytes, read as page CMP_PAGE
//   0       kind (above)
//   1       message (below)
//   2..3    colour, number of the player in the message
//   16 + 16 * (3 * side + player)   side 0 cartridge, 1 Pocket:
//             +0 colour, +1 name (7), +8 colour, +9 play time or hearts (6)
#define CMP_TEXT_SIZE 128
#define CMP_CELL(side, player) (16 + 16 * (3 * (side) + (player)))

// Colours of a text, its first byte
#define CMP_INK   '0'
#define CMP_GREEN '1'
#define CMP_RED   '2'
#define CMP_GREY  '3'

// Messages. "The target" is the save that would be replaced.
enum {
  CMP_DIFFERENT = 0,
  CMP_SAME = 1,
  CMP_POCKET_LONGER = 2,
  CMP_CART_LONGER = 3,
  CMP_EACH_PLAYER = 4,
  CMP_WARN_LONGER = 5,       // the target was played longer
  CMP_WARN_ONLY = 6,         // a player is only on the target
  CMP_WARN_HEARTS = 7,       // a player has more hearts on the target
  CMP_WARN_EMPTY = 8,        // the target has a player, the new save has none
};

// What will happen with the saves (lowest bits of the command)
enum { CMP_JUST_LOOK = 0, CMP_TO_CART = 1, CMP_TO_POCKET = 2 };

typedef struct {
  uint8_t used;              // bit n: player n exists
  char name[3][7];           // padded with spaces
  uint16_t value[3];         // minutes played, or hearts
} CmpSide;

// Reads the players of a save (4-byte aligned). minish: The Minish Cap, else
// a Pokemon save is looked for.
void cmpRead(CmpSide* s, const uint8_t* save, uint32_t size, bool minish);

// side[0] cartridge, side[1] Pocket. text: CMP_TEXT_SIZE bytes
void cmpText(uint8_t* text, const CmpSide side[2], bool minish, bool same, int direction);
