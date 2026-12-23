/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Drives the 24C64's two lines the way a game's port code does and checks the acknowledges, the
// two-byte address, a page write wrapping in its 32 bytes, a random read in the top half, a sequential
// read, the address pins and a crafted state. Prints each failure and exits 1 if there was one.

#include <stdio.h>
#include <string.h>

#include "i2cmem64.h"

static struct I2cMem64 e;
static int failures;

static void lines(bool c, bool d) {
	i2cMem64Lines(&e, c, d);
}

static void start(void) {
	lines(false, true);
	lines(true, true);
	lines(true, false);
	lines(false, false);
}

static void stop(void) {
	lines(false, false);
	lines(true, false);
	lines(true, true);
}

static bool put(unsigned byte) {
	for (int i = 7; i >= 0; i--) {
		lines(false, byte >> i & 1);
		lines(true, byte >> i & 1);
		lines(false, byte >> i & 1);
	}
	lines(false, true);
	lines(true, true);
	bool const ack = !e.out;
	lines(false, true);
	return ack;
}

static unsigned get(bool ack) {
	unsigned byte = 0;
	for (int i = 0; i < 8; i++) {
		lines(false, true);
		lines(true, true);
		byte = byte << 1 | e.out;
		lines(false, true);
	}
	lines(false, !ack);
	lines(true, !ack);
	lines(false, !ack);
	lines(false, true);
	return byte;
}

static void check(bool ok, const char* what) {
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

int main(void) {
	i2cMem64Reset(&e, 8192);
	memset(e.data, 0xFF, sizeof e.data);

	// A page write at 0x1F3E: four bytes, the last two wrapping to the page's start at 0x1F20
	start();
	check(put(0xA0), "device byte (write) acknowledged");
	check(put(0x1F), "address high acknowledged");
	check(put(0x3E), "address low acknowledged");
	for (unsigned i = 0; i < 4; i++) {
		check(put(0x10 + i), "data acknowledged");
	}
	stop();
	check(e.data[0x1F3E] == 0x10 && e.data[0x1F3F] == 0x11, "page write's first bytes");
	check(e.data[0x1F20] == 0x12 && e.data[0x1F21] == 0x13, "page write wraps in 32 bytes");
	check(e.data[0x1F40] == 0xFF, "page write doesn't spill into the next page");

	// A random read of 0x1F3F, then a sequential read on from 0x1F20
	start();
	put(0xA0);
	put(0x1F);
	put(0x3F);
	start();
	check(put(0xA1), "device byte (read) acknowledged");
	check(get(false) == 0x11, "random read");
	stop();
	start();
	put(0xA0);
	put(0x1F);
	put(0x20);
	start();
	put(0xA1);
	check(get(true) == 0x12 && get(true) == 0x13 && get(false) == 0xFF, "sequential read");
	stop();

	// Address pins tied low: another device address goes unanswered
	start();
	check(!put(0xA2), "device 1 not acknowledged");
	stop();

	// A 24C32 drops the top address bit
	i2cMem64Reset(&e, 4096);
	start();
	put(0xA0);
	put(0x1F);
	put(0x00);
	put(0x5A);
	stop();
	check(e.data[0x0F00] == 0x5A, "24C32 wraps at 4 KB");

	// A crafted state brought into range
	e.size = 1234;
	e.phase = 99;
	e.bit = 77;
	i2cMem64Loaded(&e);
	check(e.size == 8192 && e.phase == 0 && e.bit == 0, "crafted state");

	if (failures) {
		return 1;
	}
	printf("i2c64test: all passed\n");
	return 0;
}
