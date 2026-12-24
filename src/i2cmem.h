/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// A 24C01-24C16 serial EEPROM on two lines a chip drives by hand (I2C): a start, the device byte
// (1010, the top address bits or address pins tied low, read or write), for a write the address and
// the bytes, each byte answered with an acknowledge. Writes stay in a 16-byte page; reads run on
// through the memory.
// Many boards keep their scores in one.

enum { I2CMEM_MAX = 2048 };

struct I2cMem {
	uint8_t data[I2CMEM_MAX];
	uint16_t size; // 128 to 2048 bytes
	uint16_t address;
	uint8_t phase, bit, shift;
	bool scl, sda;   // the lines as the chip drives them
	bool out;        // what the EEPROM puts on SDA: false pulls it low
	bool acked;      // a read's last byte was acknowledged
	bool started;    // a start's own falling clock is still to come, and isn't a bit
};

void i2cMemReset(struct I2cMem* e, unsigned size);
// The lines after a write of the chip's port
void i2cMemLines(struct I2cMem* e, bool scl, bool sda);
// The same for another chip whose registers sit behind one address byte: only its own device byte is
// answered (its write one, even), and writes run on through all of it
void i2cChipLines(struct I2cMem* e, uint8_t device, bool scl, bool sda);
// And for one that has no address byte: each device byte it answers has 16 bytes of data of its own, at
// i2cUnitPage: what is written lands in the first half, what is read comes from the second, whose last byte is
// set for the ones that are answered. The memory is I2CMEM_MAX bytes.
static inline unsigned i2cUnitPage(uint8_t device) {
	return (unsigned) (device >> 1) * 16;
}
void i2cUnitLines(struct I2cMem* e, bool scl, bool sda);
// After a save state is put back: a crafted one's fields brought into range
void i2cMemLoaded(struct I2cMem* e);
