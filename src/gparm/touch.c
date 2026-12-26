/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// A touch panel's controller at 0x90 on two pins of port B that the program works by hand, the clock 5 and the data 6.
// The register's number follows the address in a read too, with no second start. Writing register 2 takes a reading,
// register 16 is 0 once it's done, and 17 gives it: twelve bits in two bytes each of X, Y, two of the pressure (Z1 and
// Z2, X * (Z2 - Z1) / Z1 being the panel's resistance there) and two more that change with a second finger. Port C's pin
// 10 is low while it's touched, and so is the second interrupt pin, which goes low for each reading too: the programs
// take the first of those, at their start, as the sign that the chip is there

#include "gparm.h"
#include "../plug.h"

static void measure(const struct GpArm* m, uint8_t to[12]) {
	uint16_t const z1 = 200, x = m->touched[0], z2 = (uint16_t) (z1 + z1 * 1600 / (x < 100 ? 100 : x));
	uint16_t const v[6] = { x, m->touched[1], z1, z2, 3008, 1988 };
	for (int i = 0; i < 6; i++) {
		to[2 * i] = (uint8_t) (v[i] >> 4);
		to[2 * i + 1] = (uint8_t) (v[i] << 4);
	}
}

// The interrupt pin goes low
static void fall(struct GpArm* m) {
	uint32_t* const r = gpArmReg(m, 0xD0100020);
	if (!(*r & 0x20)) *r |= 0x80;
	gpArmPinIrqUpdate(m);
}

// Once a frame
void gpArmTouchFrame(struct GpArm* m) {
	bool const down = m->buttons & PLUG_A;
	if (down && !m->s.touch.down) fall(m);
	m->s.touch.down = down;
}

static uint8_t next(struct GpArm* m) {
	struct GpArmTouch* const s = &m->s.touch;
	return s->reg == 17 && s->at < 12 ? s->data[s->at++] : 0;
}

// Eight bits are in or out: the ninth is the acknowledge
static void byteIn(struct GpArm* m) {
	struct GpArmTouch* const s = &m->s.touch;
	switch (s->phase) {
	case 0:
		s->address = s->shift;
		s->phase = 1;
		s->active = (s->address & 0xFE) == 0x90;
		break;
	case 1:
		s->reg = s->shift;
		s->at = 0;
		s->phase = s->address & 1 ? 3 : 2;
		break;
	default:
		if (s->reg == 2 && !s->at) {
			measure(m, s->data);
			if (!s->down) fall(m);
		}
		s->at++;
		break;
	}
}

void gpArmTouchLines(struct GpArm* m, bool clock, bool data) {
	struct GpArmTouch* const s = &m->s.touch;
	bool const was = s->clock, level = s->level;
	s->clock = clock;
	s->level = data;
	if (clock && was) {
		if (data == level) return;
		s->active = !data;   // a start, or a stop
		s->phase = s->bits = 0;
		s->low = false;
		return;
	}
	if (clock == was || !s->active) return;
	if (clock) {
		if (s->bits < 8 && s->phase < 3) s->shift = (uint8_t) (s->shift << 1 | data);
		s->bits++;
		return;
	}
	if (s->bits == 8) {
		s->low = s->phase < 3;
		if (s->phase < 3) byteIn(m);
		s->low = s->low && s->active;
		return;
	}
	if (s->bits == 9) {
		s->bits = 0;
		if (s->phase == 3) s->shift = next(m);
	}
	s->low = s->phase == 3 && !(s->shift >> (7 - s->bits) & 1);
}

// What port B or C reads, v being the rest of it
uint32_t gpArmTouchRead(const struct GpArm* m, unsigned port, uint32_t v) {
	if (port == 1) v = m->s.touch.low ? v & ~0x40u : v | 0x40;   // (pulled up)
	if (port == 2) v = m->buttons & PLUG_A ? v & ~0x400u : v | 0x400;
	return v;
}
