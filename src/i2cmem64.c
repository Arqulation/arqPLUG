/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "i2cmem64.h"

// READY is a read's device byte being acknowledged, before the first byte goes out
enum { IDLE, DEVICE, ADDRESS_HIGH, ADDRESS_LOW, WRITE, READY, READ };

void i2cMem64Reset(struct I2cMem64* e, unsigned size) {
	e->size = (uint16_t) size;
	e->address = 0;
	e->phase = IDLE;
	e->bit = e->shift = 0;
	e->scl = e->sda = e->out = true;
	e->acked = e->started = false;
}

static void received(struct I2cMem64* e) {
	switch (e->phase) {
	case DEVICE:
		// The address pins are tied low, so the device byte is 1010000 and the direction
		if ((e->shift & 0xFE) != 0xA0) {
			e->phase = IDLE;
			return;
		}
		e->phase = (e->shift & 1) ? READY : ADDRESS_HIGH;
		break;
	case ADDRESS_HIGH:
		e->address = (uint16_t) ((e->shift << 8 | (e->address & 0xFF)) & (e->size - 1));
		e->phase = ADDRESS_LOW;
		break;
	case ADDRESS_LOW:
		e->address = (uint16_t) (((e->address & 0xFF00) | e->shift) & (e->size - 1));
		e->phase = WRITE;
		break;
	case WRITE:
		e->data[e->address] = e->shift;
		e->address = (uint16_t) ((e->address & ~31u) | ((e->address + 1) & 31u));
		break;
	}
	e->out = false;
}

void i2cMem64Lines(struct I2cMem64* e, bool scl, bool sda) {
	bool const rise = scl && !e->scl, fall = !scl && e->scl;
	if (scl && e->scl && sda != e->sda) {
		// SDA changing while SCL is high: a start (falling) or a stop (rising)
		e->phase = sda ? IDLE : DEVICE;
		e->bit = e->shift = 0;
		e->out = true;
		e->started = !sda;
	} else if (fall && e->started) {
		e->started = false;
	} else if (rise && e->phase != IDLE) {
		if (e->phase == READ) {
			if (e->bit == 8) {
				e->acked = !sda;
			}
		} else if (e->bit < 8) {
			e->shift = (uint8_t) (e->shift << 1 | sda);
		}
	} else if (fall && e->phase != IDLE) {
		e->bit++;
		if (e->phase == READ) {
			if (e->bit < 8) {
				e->out = e->data[e->address] >> (7 - e->bit) & 1;
			} else if (e->bit == 8) {
				e->out = true;
				e->address = (uint16_t) ((e->address + 1) & (e->size - 1));
			} else {
				e->bit = 0;
				if (e->acked) {
					e->out = e->data[e->address] >> 7 & 1;
				} else {
					e->phase = IDLE;
				}
			}
		} else if (e->bit == 8) {
			received(e);
		} else if (e->bit == 9) {
			e->bit = 0;
			e->shift = 0;
			e->out = true;
			if (e->phase == READY) {
				e->phase = READ;
				e->out = e->data[e->address] >> 7 & 1;
			}
		}
	}
	e->scl = scl;
	e->sda = sda;
}

void i2cMem64Loaded(struct I2cMem64* e) {
	if (e->size != 4096 && e->size != 8192) {
		e->size = 8192;
	}
	e->address &= (uint16_t) (e->size - 1);
	if (e->phase > READ) {
		e->phase = IDLE;
	}
	if (e->bit > 9) {
		e->bit = 0;
	}
	e->scl = e->scl != 0;
	e->sda = e->sda != 0;
	e->out = e->out != 0;
	e->acked = e->acked != 0;
	e->started = e->started != 0;
}
