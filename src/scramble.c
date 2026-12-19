/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "scramble.h"

#include <stdlib.h>
#include <string.h>

// A board's wiring between its ROM and the CPU. Each word from `from` on is XORed with xorFirst, has
// each flip XORed in where its `when` bits are set (in order, each seeing the word as the last left it),
// takes each bit from where bits says (bit 15 first) and is XORed with xorLast. The word at a CPU
// address is the dump's at the address whose bits come from the CPU address's bits as `address` says
// (the highest first), for addressBits of them.
struct Scramble {
	uint32_t from;
	uint16_t xorFirst;
	struct {
		uint16_t when, flip;
	} flips[4];
	uint8_t bits[16];
	uint16_t xorLast;
	uint8_t addressBits;
	uint8_t address[25];
};

#define SAME_BITS { 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0 }

static const struct Scramble scrambles[PLUG_SCRAMBLES] = {
	[PLUG_SCRAMBLE_NONE] = { .bits = SAME_BITS },
	// Lexibook's from 2008 on; the first 16 KiB as dumped
	[PLUG_SCRAMBLE_1] = { .from = 0x4000, .xorFirst = 0x8A1D,
	                      .flips = { { 0x0020, 0x0100 }, { 0x0040, 0x1000 }, { 0x4000, 0x0001 }, { 0x0080, 0x0004 } },
	                      .bits = { 7, 12, 9, 14, 4, 6, 0, 10, 15, 1, 3, 2, 5, 13, 8, 11 } },
	[PLUG_SCRAMBLE_2] = { .bits = { 15, 13, 14, 12, 7, 6, 5, 4, 11, 10, 9, 8, 3, 1, 2, 0 }, .xorLast = 0xFAFA },
	[PLUG_SCRAMBLE_3] = { .bits = { 11, 3, 10, 2, 9, 1, 8, 0, 4, 12, 5, 13, 6, 14, 7, 15 } },
	[PLUG_SCRAMBLE_4] = { .bits = SAME_BITS, .addressBits = 25,
	                      .address = { 17, 19, 15, 16, 23, 24, 18, 22, 21, 20, 4, 5, 6, 7, 12, 14, 13, 8, 9, 11, 10, 0,
	                                   1, 2, 3 } },
	[PLUG_SCRAMBLE_5] = { .bits = { 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 0, 1, 2, 3 }, .addressBits = 22,
	                      .address = { 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 9, 10, 11, 8, 7, 6, 5, 4, 3, 2, 1, 0 } },
	[PLUG_SCRAMBLE_6] = { .bits = { 15, 13, 14, 12, 7, 6, 5, 4, 11, 10, 9, 8, 3, 1, 2, 0 }, .xorLast = 0xA5A5 },
	[PLUG_SCRAMBLE_7] = { .bits = { 11, 10, 3, 2, 4, 12, 5, 13, 9, 1, 8, 0, 6, 7, 14, 15 }, .xorLast = 0xA5A5 },
	[PLUG_SCRAMBLE_8] = { .xorFirst = 0x4EC4,
	                      .flips = { { 0x2000, 0x0002 }, { 0x8000, 0x0040 }, { 0x0008, 0x4000 }, { 0x0100, 0x0020 } },
	                      .bits = { 15, 5, 11, 3, 7, 8, 14, 4, 9, 0, 2, 6, 13, 12, 1, 10 } },
	[PLUG_SCRAMBLE_9] = { .bits = SAME_BITS, .addressBits = 25,
	                      .address = { 24, 23, 22, 21, 16, 20, 18, 17, 15, 14, 13, 12, 11, 10, 9, 8, 19, 7, 6, 5, 4, 3, 2,
	                                   1, 0 } },
	[PLUG_SCRAMBLE_10] = { .bits = SAME_BITS, .addressBits = 24,
	                       .address = { 23, 22, 21, 19, 8, 18, 17, 20, 16, 15, 14, 13, 12, 11, 10, 9, 7, 6, 5, 4, 3, 2, 1, 0 } },
	[PLUG_SCRAMBLE_11] = { .xorFirst = 0x3B90, .bits = { 3, 1, 11, 9, 6, 14, 0, 2, 8, 7, 13, 15, 4, 5, 12, 10 } },
};

static uint16_t unscrambleWord(const struct Scramble* s, uint16_t w) {
	w ^= s->xorFirst;
	for (unsigned i = 0; i < 4; i++) {
		if (w & s->flips[i].when) {
			w ^= s->flips[i].flip;
		}
	}
	uint16_t out = 0;
	for (unsigned i = 0; i < 16; i++) {
		out |= (uint16_t) ((w >> s->bits[i] & 1) << (15 - i));
	}
	return out ^ s->xorLast;
}

bool plugUnscramble(uint16_t* words, uint32_t count, enum PlugScramble scramble) {
	if (scramble <= PLUG_SCRAMBLE_NONE || scramble >= PLUG_SCRAMBLES) {
		return true;
	}
	const struct Scramble* const s = &scrambles[scramble];
	if (s->addressBits) {
		if (count & (count - 1)) {
			return false;
		}
		uint16_t* const dumped = malloc((size_t) count * sizeof *dumped);
		if (!dumped) {
			return false;
		}
		memcpy(dumped, words, (size_t) count * sizeof *dumped);
		unsigned const n = s->addressBits;
		for (uint32_t a = 0; a < count; a++) {
			uint32_t from = a & ~((UINT32_C(1) << n) - 1);
			for (unsigned i = 0; i < n; i++) {
				from |= (a >> s->address[i] & 1) << (n - 1 - i);
			}
			words[a] = dumped[from & (count - 1)];
		}
		free(dumped);
	}
	for (uint32_t a = s->from; a < count; a++) {
		words[a] = unscrambleWord(s, words[a]);
	}
	return true;
}
