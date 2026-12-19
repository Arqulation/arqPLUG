/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// A 93C66 serial EEPROM in its 16-bit organisation, on four lines (Microwire): with chip select high,
// a start bit, a two-bit opcode and an eight-bit word address, each clocked in on a rising clock; a
// read then shifts out a dummy zero and the word, most significant bit first, and runs on through the
// memory; a write or an erase starts when chip select falls, and DO reads low until it is done.
// Writes are refused until an enable command, as they are at power-on.

enum { MWMEM_WORDS = 256 };

struct MwMem {
	uint8_t data[MWMEM_WORDS * 2]; // each word high byte first
	uint64_t busyUntil;
	uint32_t shift;
	uint16_t word;
	uint8_t phase, bits, address;
	uint8_t pending; // the write or erase chip select's fall starts
	bool cs, clk, out, enabled;
};

void mwMemReset(struct MwMem* e);
// The lines after a write of the chip's port, at a CPU cycle; a write or an erase takes busy cycles
void mwMemLines(struct MwMem* e, bool cs, bool clk, bool di, uint64_t now, uint64_t busy);
// What the EEPROM puts on DO
bool mwMemOut(const struct MwMem* e, uint64_t now);
// After a save state is put back: a crafted one's fields brought into range
void mwMemLoaded(struct MwMem* e);
