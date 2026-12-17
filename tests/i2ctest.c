/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Drives the I2C EEPROM's two lines the way a game's port code does (data set while the clock is low,
// a start's clock brought low before the first bit) and checks the acknowledges, a page write, a random
// read, a sequential read, a 24C04's upper half and its address pins, and a 24C16's top page. Prints
// each failure and exits 1 if there was one.

#include <stdio.h>

#include "i2cmem.h"

static struct I2cMem e;
static bool scl = true, sda = true;
static int failures;

static void lines(bool c, bool d) {
	scl = c;
	sda = d;
	i2cMemLines(&e, scl, sda);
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

// A byte out, then the acknowledge clock with SDA let go: true if the EEPROM pulled it low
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

// A byte in, then the master's acknowledge (low) or not (high)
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
	return byte;
}

static void check(const char* what, unsigned got, unsigned want) {
	if (got != want) {
		printf("%s: got %x, want %x\n", what, got, want);
		failures++;
	}
}

int main(void) {
	for (unsigned i = 0; i < I2CMEM_MAX; i++) {
		e.data[i] = 0xFF;
	}
	i2cMemReset(&e, 512);

	start();
	check("device ack", put(0xA0), 1);
	check("address ack", put(0x1E), 1);
	check("data ack", put(0x11), 1);
	put(0x22);
	put(0x33);
	stop();
	check("written", e.data[0x1E], 0x11);
	check("written next", e.data[0x1F], 0x22);
	check("page wraps", e.data[0x10], 0x33);

	start();
	put(0xA0);
	put(0x1E);
	start();
	check("read device ack", put(0xA1), 1);
	check("random read", get(true), 0x11);
	check("sequential read", get(false), 0x22);
	stop();

	start();
	check("other chip ignored", put(0xB0), 0);
	stop();

	start();
	put(0xA2);
	put(0x05);
	put(0x44);
	stop();
	check("upper half", e.data[0x105], 0x44);
	start();
	put(0xA2);
	put(0x05);
	start();
	put(0xA3);
	check("upper half read", get(false), 0x44);
	stop();

	start();
	check("pins not matched", put(0xA4), 0);
	stop();
	i2cMemReset(&e, 2048);
	start();
	check("24C16's top page", put(0xAE), 1);
	put(0x07);
	put(0x55);
	stop();
	check("24C16 written", e.data[0x707], 0x55);

	if (failures == 0) {
		printf("i2ctest: OK\n");
	}
	return failures != 0;
}
