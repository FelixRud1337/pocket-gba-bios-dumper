// SPDX-License-Identifier: MIT
// Copyright (c) 2026 FelixRud1337
// Cartridge check: looks for signs of a copy (reproduction). See docs/SAVE-DUMPER.md.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// true if the chip with the game answers to the commands of a Flash chip.
// The chip of an original game is a mask ROM and ignores them. Only "who are
// you" commands are sent; nothing is erased or programmed.
// Interrupts must be off, the code must not run from the cartridge.
bool romIsRewritable(void);

// true if the logo in the cartridge header is the usual one
bool logoOk(void);
