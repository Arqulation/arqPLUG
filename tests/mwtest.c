/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Drives the 93C66's four lines the way a game's port code does (DI set while the clock is low) and
// checks that a write is refused before an enable, a write and its busy time, a read with its dummy
// zero, a sequential read, an erase and erase all. Prints each failure and exits 1 if there was one.

#include <stdio.h>
#include <string.h>

#include "mwmem.h"

enum { BUSY = 100 };

static struct MwMem e;
static uint64_t now;
static int failures;

static void lines(bool cs, bool clk, bool di) {
	mwMemLines(&e, cs, clk, di, now++, BUSY);
}

// Chip select raised, then bits clocked in from the top
static void send(unsigned bits, int count) {
	lines(true, false, false);
	for (int i = count - 1; i >= 0; i--) {
		lines(true, false, bits >> i & 1);
		lines(true, true, bits >> i & 1);
	}
	lines(true, false, false);
}

static void deselect(void) {
	lines(false, false, false);
}

static void wait(void) {
	lines(true, false, false);
	while (!mwMemOut(&e, now)) {
		now++;
	}
	deselect();
}

static void command(unsigned op, unsigned address) {
	send(1u << 10 | op << 8 | address, 11);
}

static void write(unsigned address, uint16_t word) {
	send((1u << 10 | 1u << 8 | address) << 16 | word, 27);
	deselect();
}

static unsigned clockOut(void) {
	lines(true, true, false);
	bool const bit = mwMemOut(&e, now);
	lines(true, false, false);
	return bit;
}

static uint16_t read(unsigned address, int words, uint16_t* more) {
	command(2, address);
	if (mwMemOut(&e, now)) {
		printf("no dummy zero before a read\n");
		failures++;
	}
	uint16_t first = 0;
	for (int w = 0; w < words; w++) {
		unsigned v = 0;
		for (int i = 0; i < 16; i++) {
			v = v << 1 | clockOut();
		}
		if (w == 0) {
			first = (uint16_t) v;
		} else {
			more[w - 1] = (uint16_t) v;
		}
	}
	deselect();
	return first;
}

static void expect(const char* what, unsigned got, unsigned want) {
	if (got != want) {
		printf("%s: %04x, not %04x\n", what, got, want);
		failures++;
	}
}

int main(void) {
	memset(e.data, 0xFF, sizeof e.data);
	mwMemReset(&e);
	uint16_t more[2];
	write(5, 0x1234);
	expect("write before an enable", read(5, 1, more), 0xFFFF);
	command(0, 0xC0);
	deselect();
	write(5, 0x1234);
	lines(true, false, false);
	expect("busy after a write", mwMemOut(&e, now), 0);
	deselect();
	wait();
	expect("word written", read(5, 1, more), 0x1234);
	write(6, 0xBEEF);
	wait();
	write(7, 0x0042);
	wait();
	expect("sequential read, first", read(5, 3, more), 0x1234);
	expect("sequential read, second", more[0], 0xBEEF);
	expect("sequential read, third", more[1], 0x0042);
	command(3, 6);
	deselect();
	wait();
	expect("word erased", read(6, 1, more), 0xFFFF);
	expect("neighbour kept", read(7, 1, more), 0x0042);
	command(0, 0x80);
	deselect();
	wait();
	expect("erase all", read(5, 1, more), 0xFFFF);
	command(0, 0x00);
	deselect();
	write(9, 0x5555);
	wait();
	expect("write after a disable", read(9, 1, more), 0xFFFF);
	return failures != 0;
}
