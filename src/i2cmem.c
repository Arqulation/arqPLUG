/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "i2cmem.h"

// READY is a read's device byte being acknowledged, before the first byte goes out
enum { IDLE, DEVICE, ADDRESS, WRITE, READY, READ };
// The device given for a unit without address bytes: odd, so no chip's own
enum { UNIT = 1 };

void i2cMemReset(struct I2cMem* e, unsigned size) {
	e->size = (uint16_t) size;
	e->address = 0;
	e->phase = IDLE;
	e->bit = e->shift = 0;
	e->scl = e->sda = e->out = true;
	e->acked = e->started = false;
}

static void received(struct I2cMem* e, uint8_t device) {
	switch (e->phase) {
	case DEVICE: {
		if (device == UNIT) {
			unsigned const page = i2cUnitPage(e->shift);
			if (!e->data[page + 15]) {
				e->phase = IDLE;
				return;
			}
			e->phase = (e->shift & 1) ? READY : WRITE;
			e->address = (uint16_t) (page + (e->shift & 1) * 8u);
			break;
		}
		if (device) {
			if ((e->shift & 0xFE) != device) {
				e->phase = IDLE;
				return;
			}
			e->phase = (e->shift & 1) ? READY : ADDRESS;
			break;
		}
		// The device byte's three middle bits are the address's top bits as far as the chip's size needs
		// them (none to three), and the chip's address pins, tied low, beyond that
		unsigned const pages = e->size > 256 ? e->size / 256u - 1 : 0, select = e->shift >> 1 & 7u;
		if ((e->shift & 0xF0) != 0xA0 || (select & ~pages)) {
			e->phase = IDLE;
			return;
		}
		// The block bits reach the address only ahead of an address byte: a read goes on from where the
		// counter is, whatever block its command names
		if (!(e->shift & 1)) {
			e->address = (uint16_t) (((select << 8) | (e->address & 0xFF)) & (e->size - 1));
		}
		e->phase = (e->shift & 1) ? READY : ADDRESS;
		break;
	}
	case ADDRESS:
		e->address = (uint16_t) (((e->address & 0x700) | e->shift) & (e->size - 1));
		e->phase = WRITE;
		break;
	case WRITE:
		e->data[e->address] = e->shift;
		e->address = device == UNIT ? (uint16_t) ((e->address & ~7u) | ((e->address + 1) & 7u))
		             : device ? (uint16_t) ((e->address + 1) & (e->size - 1))
		                      : (uint16_t) ((e->address & ~15u) | ((e->address + 1) & 15u));
		break;
	}
	e->out = false;
}

void i2cChipLines(struct I2cMem* e, uint8_t device, bool scl, bool sda) {
	bool const rise = scl && !e->scl, fall = !scl && e->scl;
	if (scl && e->scl && sda != e->sda) {
		// SDA changing while SCL is high: a start (falling) or a stop (rising), unless the chip itself holds the
		// line low
		if (!e->out) {
			e->sda = sda;
			return;
		}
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
			received(e, device);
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

void i2cMemLines(struct I2cMem* e, bool scl, bool sda) {
	i2cChipLines(e, 0, scl, sda);
}

void i2cUnitLines(struct I2cMem* e, bool scl, bool sda) {
	i2cChipLines(e, UNIT, scl, sda);
}

void i2cMemLoaded(struct I2cMem* e) {
	if (e->size < 128 || e->size > I2CMEM_MAX || (e->size & (e->size - 1))) {
		e->size = 512;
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
