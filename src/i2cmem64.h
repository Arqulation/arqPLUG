/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// A 24C32 or 24C64 serial EEPROM on two lines (I2C), the larger parts src/i2cmem.h leaves out: a start,
// the device byte (1010, its address pins, tied low, read or write), for a write a two-byte address,
// high byte first, and the bytes, each answered with an acknowledge. Writes stay in a 32-byte page;
// reads run on through the memory.

enum { I2CMEM64_MAX = 8192 };

struct I2cMem64 {
	uint8_t data[I2CMEM64_MAX];
	uint16_t size; // 4096 or 8192 bytes
	uint16_t address;
	uint8_t phase, bit, shift;
	bool scl, sda;
	bool out;      // what the EEPROM puts on SDA: false pulls it low
	bool acked;
	bool started;
};

void i2cMem64Reset(struct I2cMem64* e, unsigned size);
void i2cMem64Lines(struct I2cMem64* e, bool scl, bool sda);
void i2cMem64Loaded(struct I2cMem64* e);
