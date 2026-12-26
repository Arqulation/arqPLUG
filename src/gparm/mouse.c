/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The optical mouse sensor of the toy laptops, on two pins that the program works by hand. A register's number goes
// out in eight pulses (its top bit set to write), then its eight bits come or go, and on some a third pin is low once
// it has moved. Registers: 0 the part's number, 2 bit 7 set when it has moved, 3 and 4 how far, to the left and down.

#include "gparm.h"

// The boards' wirings (PlugPins' mouse, from 1): the pins, sixteen a port. Where the clock rests low the program sets
// a bit it sends while it's high, and where it rests high, while it's low; most sensors are turned half round
static struct {
	uint8_t data, clock;
	bool high, turned;
} const wirings[] = {
	{ 5 * 16 + 8, 5 * 16 + 9, false, false },
	{ 5 * 16 + 9, 5 * 16 + 8, true, true },
	{ 1 * 16 + 8, 1 * 16 + 9, true, true },
	{ 5 * 16 + 11, 1 * 16 + 5, true, true },
	{ 5 * 16 + 8, 5 * 16 + 9, false, true },
};
enum { MOVED = 5 * 16 + 5 };   // low once it has moved, on the boards that look

// How far it has gone since the last read, as much as a signed byte takes
static uint8_t mouseTake(int32_t* moved) {
	int32_t const whole = *moved / 256, n = whole > 127 ? 127 : whole < -127 ? -127 : whole;
	*moved -= n * 256;
	return (uint8_t) n;
}

static bool mouseMoved(const struct GpArmMouse* s) {
	return s->moved[0] / 256 || s->moved[1] / 256;
}

static uint8_t mouseGet(struct GpArmMouse* s, uint8_t reg, bool turned) {
	switch (reg) {
	case 0: return 0x30;
	case 1: return 0x50;
	case 2: return mouseMoved(s) ? 0x82 : 2;   // (one program wants the 2 with it)
	case 3: return (uint8_t) (turned ? mouseTake(&s->moved[0]) : -mouseTake(&s->moved[0]));
	case 4: return (uint8_t) (turned ? -mouseTake(&s->moved[1]) : mouseTake(&s->moved[1]));
	default: return s->regs[reg & 7];
	}
}

// What the pins of a port read, v being the rest of them and in those the port doesn't drive
uint32_t gpArmMouseRead(const struct GpArm* m, unsigned port, uint32_t v, uint32_t in) {
	unsigned const data = wirings[m->pins->mouse - 1].data;
	if (data / 16 == port && (in >> data % 16 & 1)) v = (v & ~(1u << data % 16)) | (uint32_t) m->s.mouse.out << data % 16;
	if (MOVED / 16 == port && m->pins->mouse != 2 && mouseMoved(&m->s.mouse)) v &= ~(1u << MOVED % 16);
	return v;
}

// A port's outputs written
void gpArmMousePins(struct GpArm* m) {
	struct GpArmMouse* const s = &m->s.mouse;
	unsigned const kind = m->pins->mouse - 1u, c = wirings[kind].clock, d = wirings[kind].data;
	bool const clock = gpArmPortOut(m, c / 16) >> c % 16 & 1, data = gpArmPortOut(m, d / 16) >> d % 16 & 1;
	if (clock == s->clock) return;
	s->clock = clock;
	if (s->idle) s->bits = 0;   // a transfer never lasts to another frame: a new one
	s->idle = 0;
	if (clock != wirings[kind].high) {   // a bit out
		if (s->bits == 8 && !(s->command & 0x80)) s->shift = mouseGet(s, s->command, wirings[kind].turned);
		if (s->bits >= 8) s->out = s->shift >> (15 - s->bits) & 1;
		return;
	}
	if (s->bits < 8) s->command = (uint8_t) (s->command << 1 | data);
	else if (s->command & 0x80) s->shift = (uint8_t) (s->shift << 1 | data);
	if (++s->bits < 16) return;
	if (s->command & 0x80) s->regs[s->command & 7] = s->shift;
	s->bits = 0;
}

// The stick moves it: a full push crosses the picture in about a second and a half
void gpArmMouseMove(struct GpArm* m, const int16_t stick[2]) {
	m->s.mouse.idle = 1;
	for (int i = 0; i < 2; i++) {
		int32_t const v = stick[i] > -4000 && stick[i] < 4000 ? 0 : stick[i];
		int32_t const to = m->s.mouse.moved[i] + v / 8;
		m->s.mouse.moved[i] = to > 0x8000 ? 0x8000 : to < -0x8000 ? -0x8000 : to;
	}
}
