/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Boards whose ROM the CPU doesn't read as it was dumped: data lines crossed, inverted through a gate
// or wired through another one's level, and address lines crossed. docs/notes/scrambles.md has each.
enum PlugScramble {
	PLUG_SCRAMBLE_NONE,
	PLUG_SCRAMBLE_1,
	PLUG_SCRAMBLE_2,
	PLUG_SCRAMBLE_3,
	PLUG_SCRAMBLE_4,
	PLUG_SCRAMBLE_5,
	PLUG_SCRAMBLE_6,
	PLUG_SCRAMBLE_7,
	PLUG_SCRAMBLE_8,
	PLUG_SCRAMBLE_9,
	PLUG_SCRAMBLE_10,
	PLUG_SCRAMBLE_11,
	PLUG_SCRAMBLES
};

// Turns a ROM of host-order words, as dumped, into the words the CPU reads. False, and nothing changed,
// if its address lines are crossed and it isn't a power of two words or memory runs out.
bool plugUnscramble(uint16_t* words, uint32_t count, enum PlugScramble scramble);
