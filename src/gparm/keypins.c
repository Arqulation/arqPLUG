/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The pin expander some units have their keys on: three ports of eight pins, on the SPI port or on pins the program
// works by hand. A register's number goes out first, its top bit set to write, then its byte. Port n's
// registers: n what it drives, 4 + n the pins it drives, 8 + n which of the rest are pulled up, the others down, and
// C + n what they read. The program drives one row at a time, high or low, and a held key joins a column to it.

#include "gparm.h"
#include "plug.h"

_Static_assert(PLUG_KEYS == sizeof plugTyping[0].pin, "a place for each key");
enum { NONE = 0xFF, TOUCH = 4 };   // (no pin, and the wiring with a touch panel)

// Port n's pins: a held key's is at the level of the driven one it's joined to, or turned round if it's on its own
static uint8_t portGet(const struct GpArm* m, unsigned n) {
	const struct GpArmKeyPins* const s = &m->s.keyPins;
	uint8_t const driven = s->regs[4 + n];
	uint8_t v = (uint8_t) ((s->regs[n] & driven) | (s->regs[8 + n] & ~driven));
	for (unsigned i = 0; m->typing && i < PLUG_KEYS; i++) {
		unsigned const pin = m->typing->pin[i] - 129u, across = m->typing->across[i] - 129u;
		uint8_t const bit = (uint8_t) (1u << (pin & 7));
		if (!(m->typed >> i & 1) || pin / 8 != n || across >= 24 || (driven & bit)) continue;
		if (s->regs[4 + across / 8] >> (across & 7) & 1) v = (uint8_t) ((s->regs[across / 8] >> (across & 7) & 1) ? v | bit : v & ~bit);
	}
	for (unsigned i = 0; i < 12; i++) {
		unsigned const pin = m->pins->pin[i] - 129u, across = m->pins->across[i] - 129u;
		uint8_t const bit = (uint8_t) (1u << (pin & 7));
		if (m->pins->pin[i] <= 128 || pin / 8 != n || !(m->buttons >> i & 1) || (driven & bit)) continue;
		if (!m->pins->across[i]) v ^= bit;
		else if (across < 24 && (s->regs[4 + across / 8] >> (across & 7) & 1)) {
			v = (uint8_t) ((s->regs[across / 8] >> (across & 7) & 1) ? v | bit : v & ~bit);
		}
	}
	// The touch panel of the pads is a grid: pins 0 to 5 across it from the left and 8 to 15 down it
	if (m->pins->chip == TOUCH && n == 1 && (m->buttons & PLUG_A) && (s->regs[4] >> m->cell[0] & 1) && !(driven >> m->cell[1] & 1)) {
		uint8_t const bit = (uint8_t) (1u << m->cell[1]);
		v = (uint8_t) ((s->regs[0] >> m->cell[0] & 1) ? v | bit : v & ~bit);
	}
	if (m->pins->chip == 2 && !n && m->s.powerKey) v |= 1;   // any key switches this one on: held as it starts
	return v;
}

// Register numbers 10, 20 and 30 hex on from a register's keep only, set and turn round its bits
static void regSet(struct GpArmKeyPins* s, uint8_t v) {
	uint8_t* const r = &s->regs[s->command & 15];
	switch (s->command >> 4 & 3) {
	case 0: *r = v; break;
	case 1: *r &= v; break;
	case 2: *r |= v; break;
	default: *r ^= v; break;
	}
}

static uint8_t regGet(const struct GpArm* m, uint8_t reg) {
	reg &= 15;
	return reg >= 12 && reg < 15 ? portGet(m, reg - 12u) : m->s.keyPins.regs[reg];
}

bool gpArmKeyPinsPicked(struct GpArm* m) {
	unsigned const chip = m->pins ? m->pins->chip : 0;
	if (chip != 1 && chip != 2 && chip != 7) return false;
	uint32_t const port = chip == 1 ? 0xC0000020 : chip == 2 ? 0xC0000040 : 0xC00000A0, pin = chip == 1 ? 0x100 : chip == 2 ? 0x400 : 0x20;
	return ~*gpArmReg(m, port + 4) & *gpArmReg(m, port + 8) & pin;   // driven low
}

uint8_t gpArmKeyPinsByte(struct GpArm* m, uint8_t out) {
	struct GpArmKeyPins* const s = &m->s.keyPins;
	if (!s->bits) {
		s->command = out;
		s->bits = 8;
		return 0xFF;
	}
	s->bits = 0;
	if (!(s->command & 0x80)) return regGet(m, s->command);
	regSet(s, out);
	return 0xFF;
}

// The pins of those worked by hand (PlugPins' chip, from 3), sixteen a port
static struct {
	uint8_t select, clock, in, out;
} const wirings[] = {
	{ NONE, 2 * 16 + 1, 2 * 16 + 3, 2 * 16 + 3 },
	{ 1 * 16 + 11, 1 * 16 + 8, 1 * 16 + 10, 1 * 16 + 9 },
	{ 6 * 16 + 6, 6 * 16 + 14, 7 * 16 + 7, 6 * 16 + 15 },
};

// The motion sensor one of the pads has on the same bus, picked by pin H6: a Bosch BMA25x read ten bits an axis (bit 0
// of the low byte says there's a new reading), at the 2 g range it starts in. The stick tilts it while the pen is up
enum { MOTION = 7 * 16 + 6, G = 256 };
static uint8_t motionGet(const struct GpArm* m, uint8_t reg) {
	if (reg < 2 || reg > 7) return reg ? 0 : 0xFA;
	int const axis = (reg - 2) / 2;
	int const v = axis == 2 ? G : m->tilt[axis] * (G * 3 / 2) / 32768;
	return (uint8_t) (reg & 1 ? v >> 2 : (v & 3) << 6 | 1);
}

static bool pinOut(struct GpArm* m, unsigned pin) {
	return gpArmPortOut(m, pin / 16) >> pin % 16 & 1;
}

// A port's outputs written
void gpArmKeyPinsLines(struct GpArm* m) {
	struct GpArmKeyPins* const s = &m->s.keyPins;
	unsigned const kind = m->pins->chip - 3u;
	bool const clock = pinOut(m, wirings[kind].clock), data = pinOut(m, wirings[kind].in);
	bool const motion = kind == 1 && !pinOut(m, MOTION) && (*gpArmReg(m, 0xC00000E8) & 0x40) && pinOut(m, wirings[1].select);
	bool const selected = motion || wirings[kind].select == NONE || !pinOut(m, wirings[kind].select);
	if (motion != s->motion) s->bits = 0;
	s->motion = motion;
	if (!selected) s->bits = 0;
	if (clock == s->clock) return;
	s->clock = clock;
	if (s->idle > 1) s->bits = 0;   // a transfer never lasts that long: a new one
	s->idle = 0;
	if (!clock) {
		s->bits &= 15;
		return;
	}
	if (!selected) return;
	s->bits++;
	if (s->bits <= 8) {
		s->command = (uint8_t) (s->command << 1 | data);
		if (s->bits == 8 && motion) s->shift = motionGet(m, s->command & 0x7F);   // (its top bit is set to read)
		else if (s->bits == 8 && !(s->command & 0x80)) s->shift = regGet(m, s->command);
	} else if ((s->command & 0x80) && !motion) {
		s->shift = (uint8_t) (s->shift << 1 | data);
		if (s->bits == 16) regSet(s, s->shift);
	} else {
		s->out = s->shift >> (16 - s->bits) & 1;
	}
}

// What the pins of a port read, v being the rest of them and in those the port doesn't drive
uint32_t gpArmKeyPinsRead(const struct GpArm* m, unsigned port, uint32_t v, uint32_t in) {
	const struct GpArmKeyPins* const s = &m->s.keyPins;
	if (m->pins->chip < 3 || m->pins->chip > 5 || s->bits <= 8 || ((s->command & 0x80) && !s->motion)) return v;
	unsigned const pin = wirings[m->pins->chip - 3].out;
	return pin / 16 == port && (in >> pin % 16 & 1) ? (v & ~(1u << pin % 16)) | (uint32_t) s->out << pin % 16 : v;
}
