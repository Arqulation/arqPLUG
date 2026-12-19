/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "mwmem.h"

#include <string.h>

// DONE is a command taken in whole, with nothing more to clock until chip select falls
enum { IDLE, COMMAND, DATA, READ, DONE };
enum { NONE, WRITE, ERASE, ERASE_ALL, WRITE_ALL };

void mwMemReset(struct MwMem* e) {
	e->busyUntil = 0;
	e->shift = 0;
	e->word = 0;
	e->phase = IDLE;
	e->bits = e->address = 0;
	e->pending = NONE;
	e->cs = e->clk = e->enabled = false;
	e->out = true;
}

static void put(struct MwMem* e, unsigned address, uint16_t word) {
	e->data[address * 2] = (uint8_t) (word >> 8);
	e->data[address * 2 + 1] = (uint8_t) word;
}

static uint16_t get(const struct MwMem* e, unsigned address) {
	return (uint16_t) (e->data[address * 2] << 8 | e->data[address * 2 + 1]);
}

static void command(struct MwMem* e) {
	unsigned const op = e->shift >> 8 & 3, address = e->shift & 0xFF;
	e->phase = DONE;
	e->address = (uint8_t) address;
	e->bits = 0;
	e->word = 0;
	switch (op) {
	case 2:
		e->word = get(e, address);
		e->phase = READ;
		e->out = false;
		break;
	case 1:
		e->pending = WRITE;
		e->phase = DATA;
		break;
	case 3:
		e->pending = ERASE;
		break;
	default:
		switch (address >> 6) {
		case 0: e->enabled = false; break;
		case 1: e->pending = WRITE_ALL; e->phase = DATA; break;
		case 2: e->pending = ERASE_ALL; break;
		case 3: e->enabled = true; break;
		}
	}
}

static void program(struct MwMem* e) {
	switch (e->pending) {
	case WRITE: put(e, e->address, e->word); break;
	case ERASE: put(e, e->address, 0xFFFF); break;
	case ERASE_ALL: memset(e->data, 0xFF, sizeof e->data); break;
	case WRITE_ALL:
		for (unsigned i = 0; i < MWMEM_WORDS; i++) {
			put(e, i, e->word);
		}
		break;
	}
}

void mwMemLines(struct MwMem* e, bool cs, bool clk, bool di, uint64_t now, uint64_t busy) {
	bool const rise = cs && clk && !e->clk;
	if (!cs && e->cs) {
		// A command missing its data bits does nothing
		if (e->pending && e->enabled && e->phase == DONE) {
			program(e);
			e->busyUntil = now + busy;
		}
		e->pending = NONE;
		e->phase = IDLE;
		e->out = true;
	} else if (cs && !e->cs) {
		e->phase = IDLE;
		e->pending = NONE;
	}
	e->cs = cs;
	e->clk = clk;
	if (!rise) {
		return;
	}
	switch (e->phase) {
	case IDLE:
		// Zeros before the start bit don't count, and a chip still programming takes no command
		if (di && now >= e->busyUntil) {
			e->phase = COMMAND;
			e->shift = 0;
			e->bits = 0;
		}
		break;
	case COMMAND:
		e->shift = e->shift << 1 | di;
		if (++e->bits == 10) {
			command(e);
		}
		break;
	case DATA:
		e->word = (uint16_t) (e->word << 1 | di);
		if (++e->bits == 16) {
			e->phase = DONE;
		}
		break;
	case READ:
		e->out = e->word >> (15 - e->bits) & 1;
		if (++e->bits == 16) {
			e->address++;
			e->word = get(e, e->address);
			e->bits = 0;
		}
		break;
	}
}

bool mwMemOut(const struct MwMem* e, uint64_t now) {
	if (!e->cs) {
		return true;
	}
	// Chip select raised after a write or an erase shows whether it is done
	return e->phase == IDLE ? now >= e->busyUntil : e->out;
}

void mwMemLoaded(struct MwMem* e) {
	if (e->phase > DONE) {
		e->phase = IDLE;
	}
	if (e->pending > WRITE_ALL) {
		e->pending = NONE;
	}
	if (e->bits > 15) {
		e->bits = 0;
	}
}
