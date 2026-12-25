/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The optical mouse sensor of the toy laptops, on two pins of port F that the program works by hand: data on 8,
// clock on 9. A register's number goes out in eight pulses (its top bit set to write), then its eight bits come
// or go. Registers: 0 the part's number, 2 bit 7 set when it has moved, 3 and 4 how far, to the left and down.

#include "gparm.h"

enum { MOUSE_DATA = 1 << 8, MOUSE_CLOCK = 1 << 9 };

// How far it has gone since the last read, as much as a signed byte takes
static uint8_t mouseTake(int32_t* moved) {
	int32_t const whole = *moved / 256, n = whole > 127 ? 127 : whole < -127 ? -127 : whole;
	*moved -= n * 256;
	return (uint8_t) n;
}

static uint8_t mouseGet(struct GpArmMouse* s, uint8_t reg) {
	switch (reg) {
	case 0: return 0x30;
	case 1: return 0x50;
	case 2: return s->moved[0] / 256 || s->moved[1] / 256 ? 0x80 : 0;
	case 3: return (uint8_t) -mouseTake(&s->moved[0]);
	case 4: return mouseTake(&s->moved[1]);
	default: return s->regs[reg & 7];
	}
}

void gpArmMousePins(struct GpArm* m, uint32_t level) {
	struct GpArmMouse* const s = &m->s.mouse;
	bool const clock = level & MOUSE_CLOCK;
	if (clock == s->clock) return;
	s->clock = clock;
	if (clock) {   // a bit out
		if (m->frames != s->frame) s->bits = 0;   // a transfer never lasts to another frame: a new one
		s->frame = m->frames;
		if (s->bits == 8 && !(s->command & 0x80)) s->shift = mouseGet(s, s->command);
		if (s->bits >= 8) s->out = s->shift >> (15 - s->bits) & 1;
		return;
	}
	if (s->bits < 8) s->command = (uint8_t) (s->command << 1 | !!(level & MOUSE_DATA));
	else if (s->command & 0x80) s->shift = (uint8_t) (s->shift << 1 | !!(level & MOUSE_DATA));
	if (++s->bits < 16) return;
	if (s->command & 0x80) s->regs[s->command & 7] = s->shift;
	s->bits = 0;
}

// The stick moves it: a full push crosses the picture in about a second and a half
void gpArmMouseMove(struct GpArm* m, const int16_t stick[2]) {
	for (int i = 0; i < 2; i++) {
		int32_t const v = stick[i] > -4000 && stick[i] < 4000 ? 0 : stick[i];
		int32_t const to = m->s.mouse.moved[i] + v / 8;
		m->s.mouse.moved[i] = to > 0x8000 ? 0x8000 : to < -0x8000 ? -0x8000 : to;
	}
}
