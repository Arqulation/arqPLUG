/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Drives the I2C EEPROM's two lines the way a game's port code does (data set while the clock is low,
// a start's clock brought low before the first bit) and checks the acknowledges, a page write, a random
// read, a sequential read, a 24C04's upper half and its address pins, a 24C16's top page, and a 24C08
// random read whose read command names another block than its write. Then another chip by its own device
// byte, and a unit without address bytes. Prints each failure and exits 1 if there was one.

#include <stdio.h>
#include <string.h>

#include "i2cmem.h"

static struct I2cMem e;
static bool scl = true, sda = true;
enum { UNIT = 1 };
static uint8_t busDevice; // 0 for an EEPROM, UNIT for a unit without address bytes
static int failures;

static void lines(bool c, bool d) {
	scl = c;
	sda = d;
	if (busDevice == UNIT) {
		i2cUnitLines(&e, scl, sda);
	} else if (busDevice) {
		i2cChipLines(&e, busDevice, scl, sda);
	} else {
		i2cMemLines(&e, scl, sda);
	}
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

	// A 24C08 random read whose read command names block 0: it goes on from the written address, 0x3B0
	i2cMemReset(&e, 1024);
	start();
	put(0xA6);
	put(0xB0);
	put(0x66);
	stop();
	check("24C08 written", e.data[0x3B0], 0x66);
	start();
	put(0xA6);
	put(0xB0);
	start();
	check("read device ack", put(0xA1), 1);
	check("read keeps the block", get(false), 0x66);
	stop();
	start();
	check("read with pins not matched", put(0xA9), 0);
	stop();

	// Another chip's registers, by its own device byte
	i2cMemReset(&e, 256);
	scl = sda = true;
	busDevice = 0x42;
	start();
	check("chip ack", put(0x42), 1);
	put(0x12);
	put(0x14);
	put(0x15);
	stop();
	start();
	put(0x42);
	put(0x12);
	stop();
	start();
	check("chip read ack", put(0x43), 1);
	check("chip register", get(true), 0x14);
	check("chip next register", get(false), 0x15);
	stop();
	start();
	check("EEPROM's byte ignored", put(0xA0), 0);
	stop();

	// SDA moving on the console's side while the chip acknowledges isn't a start or a stop
	start();
	for (int i = 7; i >= 0; i--) {
		lines(false, 0x42 >> i & 1);
		lines(true, 0x42 >> i & 1);
	}
	lines(false, true);
	lines(true, true);
	check("held low", e.out, 0);
	lines(true, false);
	lines(true, true);
	lines(false, true);
	put(0x12);
	put(0x77);
	stop();
	check("written past the glitch", e.data[0x12], 0x77);

	// A unit without address bytes: each device byte has its own data to read, and only the marked ones answer
	i2cMemReset(&e, I2CMEM_MAX);
	memset(e.data, 0, sizeof e.data);
	e.data[i2cUnitPage(0x36) + 8] = 0x21;
	e.data[i2cUnitPage(0x36) + 9] = 0x43;
	e.data[i2cUnitPage(0x36) + 15] = 1;
	scl = sda = true;
	busDevice = UNIT;
	start();
	check("unit ack", put(0x36), 1);
	put(0x55);
	put(0x66);
	stop();
	check("unit's first byte written", e.data[i2cUnitPage(0x36)], 0x55);
	check("unit's second byte written", e.data[i2cUnitPage(0x36) + 1], 0x66);
	start();
	check("unit read ack", put(0x37), 1);
	check("unit's first byte", get(true), 0x21);
	check("unit's second byte", get(false), 0x43);
	stop();
	start();
	check("unmarked device byte", put(0x38), 0);
	stop();

	if (failures == 0) {
		printf("i2ctest: OK\n");
	}
	return failures != 0;
}
