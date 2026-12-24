/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "z80tv.h"
#include "../plug.h"

#include <string.h>

static struct Z80tv* cur;

enum { SOUND_RATE = 48000, AMPLITUDE = 9000 };

// The speaker's level up to clock, made into 48 kHz samples: each the share of its time the speaker was
// high, then a high-pass so it centres on 0
static void soundTo(struct Z80tv* m, int32_t clock) {
	struct Z80tvState* const s = &m->s;
	if (clock <= s->clock) return;
	uint64_t units = (uint64_t) (clock - s->clock) * SOUND_RATE;
	while (units) {
		uint64_t const room = m->cpuHz - s->sampleAt, take = units < room ? units : room;
		if (s->speaker) s->sampleHigh += (uint32_t) take;
		s->sampleAt += (uint32_t) take;
		units -= take;
		if (s->sampleAt == m->cpuHz) {
			float const in = (float) s->sampleHigh / (float) m->cpuHz;
			s->hpOut = 0.995f * (s->hpOut + in - s->hpIn);
			s->hpIn = in;
			if (m->soundCount < m->soundMax) {
				int16_t const v = (int16_t) (s->hpOut * AMPLITUDE);
				m->sound[2 * m->soundCount] = v;
				m->sound[2 * m->soundCount + 1] = v;
				m->soundCount++;
			}
			s->sampleAt = 0;
			s->sampleHigh = 0;
		}
	}
}

static void setSpeaker(struct Z80tv* m, uint8_t level) {
	m->s.speaker = level;   // the sound is made up to now as the clock moves
}

// The keypad: the rows chosen low, each key low while held. Row 0 is tiles 1-6, row 1 tiles 7-12, row 2
// tile 13, the drawn tile, and the calls (pon, chi, kan, reach, ron).
static uint8_t keypad(const struct Z80tv* m) {
	// Without L or R: the d-pad and face buttons are tiles 1-8. With L: tiles 9-13 and the drawn tile. With
	// R: the calls. Start picks option 1 and Select option 2 at the start (tiles 1 and 2).
	static const uint16_t plain[8] = { PLUG_LEFT, PLUG_UP, PLUG_RIGHT, PLUG_DOWN, PLUG_Y, PLUG_X, PLUG_B, PLUG_A };
	uint16_t const b = m->buttons;
	bool keys[20] = { 0 };   // 0-12 tiles 1-13, 13 the drawn tile, 14-18 pon, chi, kan, reach, ron
	if (b & PLUG_L) {
		static const uint16_t l[6] = { PLUG_LEFT, PLUG_UP, PLUG_RIGHT, PLUG_DOWN, PLUG_Y, PLUG_A };
		for (int i = 0; i < 6; i++) keys[8 + i] = (b & l[i]) != 0;
	} else if (b & PLUG_R) {
		static const uint16_t r[5] = { PLUG_Y, PLUG_X, PLUG_B, PLUG_LEFT, PLUG_A };
		for (int i = 0; i < 5; i++) keys[14 + i] = (b & r[i]) != 0;
	} else {
		for (int i = 0; i < 8; i++) keys[i] = (b & plain[i]) != 0;
	}
	if (b & PLUG_START) keys[0] = true;
	if (b & PLUG_SELECT) keys[1] = true;
	uint8_t v = 0xFF;
	for (int row = 0; row < 3; row++) {
		if (m->s.rows >> row & 1) continue;
		for (int k = 0; k < 7; k++) {
			int const key = row * 6 + k;
			if ((row < 2 && k >= 6) || key >= 19) continue;
			if (keys[key]) v &= (uint8_t) ~(1u << k);
		}
	}
	return v;
}

static uint8_t busRead(struct Z80tv* m, uint16_t a) {
	if (m->kind == Z80TV_GAME) {
		if (a < 0x8000) return a < m->romSize ? m->rom[a] : 0xFF;
		if (a < 0xC000) return m->s.ram[a - 0x8000];
		if (a < 0xE000) return m->s.vram[a - 0xC000];
		return 0xFF;
	}
	if (a < 0x4000) return a < m->romSize ? m->rom[a] : 0xFF;
	if (a >= 0x5000 && a < 0x5400) return m->s.ram[a & 0x3FF];
	if (a >= 0x6000 && a < 0x6400) return m->s.vram[a & 0x3FF];
	if (a == 0x7001) return keypad(m);
	return 0xFF;
}

static void busWrite(struct Z80tv* m, uint16_t a, uint8_t v) {
	if (m->kind == Z80TV_GAME) {
		if (a >= 0x8000 && a < 0xC000) m->s.ram[a - 0x8000] = v;
		else if (a >= 0xC000 && a < 0xE000) m->s.vram[a - 0xC000] = v;
		return;
	}
	if (a >= 0x5000 && a < 0x5400) m->s.ram[a & 0x3FF] = v;
	else if (a >= 0x6000 && a < 0x6400) m->s.vram[a & 0x3FF] = v;
	else if (a == 0x7002) m->s.rows = v;
	else if (a == 0x7004) setSpeaker(m, v & 1);
}

// The 8255 (the TV game's only port device, at every fourth port): port A is the stick and buttons when
// it's an input, port C's bit 0 the speaker. The control's bit 7 sets the modes and clears the outputs; with
// it clear, it sets or clears one bit of port C.
static uint8_t portRead(struct Z80tv* m, uint8_t a) {
	if (m->kind != Z80TV_GAME) return 0xFF;
	unsigned const i = a & 3;
	if (i == 0 && (m->s.ppi[3] & 0x10)) {
		static const uint16_t held[6] = { PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, PLUG_A, PLUG_B };
		uint8_t v = 0xFF;
		for (int k = 0; k < 6; k++) {
			if (m->buttons & held[k]) v &= (uint8_t) ~(1u << k);
		}
		return v;
	}
	return i == 3 ? 0xFF : m->s.ppi[i];
}

static void portWrite(struct Z80tv* m, uint8_t a, uint8_t v) {
	if (m->kind != Z80TV_GAME) return;
	unsigned const i = a & 3;
	if (i == 3) {
		if (v & 0x80) {
			m->s.ppi[3] = v;
			m->s.ppi[0] = m->s.ppi[1] = m->s.ppi[2] = 0;
		} else {
			unsigned const bit = v >> 1 & 7;
			m->s.ppi[2] = (uint8_t) ((m->s.ppi[2] & ~(1u << bit)) | (v & 1) << bit);
		}
	} else {
		m->s.ppi[i] = v;
	}
	setSpeaker(m, m->s.ppi[2] & 1);
}

#define z80 (cur->s.cpu)
#define Z80_STEP(n) z80tvStep((uint32_t) (n))
#define Z80_READ(address) busRead(cur, (uint16_t) (address))
#define Z80_FETCH(address) busRead(cur, (uint16_t) (address))
#define Z80_WRITE(address, data) busWrite(cur, (uint16_t) (address), (uint8_t) (data))
#define Z80_IN(address) portRead(cur, (uint8_t) (address))
#define Z80_OUT(address, data) portWrite(cur, (uint8_t) (address), (uint8_t) (data))
static inline void z80tvStep(uint32_t n) {
	soundTo(cur, cur->s.clock + (int32_t) n);
	cur->s.clock += (int32_t) n;
}
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"   // neither machine takes an interrupt
#include "z80.inc"
#pragma GCC diagnostic pop
#undef z80

static void draw(const struct Z80tv* m, uint32_t* picture) {
	if (m->kind == Z80TV_GAME) {
		for (unsigned y = 0; y < 213; y++) {
			uint32_t* const row = picture + y * 216;
			unsigned const at = 241 + y * 30;
			for (unsigned x = 0; x < 27; x++) {
				uint8_t const g = m->s.vram[at + x];
				for (int b = 0; b < 8; b++) row[x * 8 + b] = (g >> b & 1) ? 0xFFFFFF : 0;
			}
		}
		return;
	}
	for (unsigned ty = 0; ty < 24; ty++) {
		for (unsigned tx = 0; tx < 32; tx++) {
			uint8_t const code = m->s.vram[ty * 32 + tx];
			for (unsigned fy = 0; fy < 8; fy++) {
				uint8_t const g = (unsigned) code * 8 + fy < m->tilesSize ? m->tiles[code * 8 + fy] : 0;
				uint32_t* const p = picture + (ty * 8 + fy) * 256 + tx * 8;
				for (int b = 0; b < 8; b++) p[b] = (g >> (7 - b) & 1) ? 0xFFFFFF : 0;
			}
		}
	}
}

bool z80tvInit(struct Z80tv* m, int kind, const uint8_t* rom, uint32_t romSize, const uint8_t* tiles, uint32_t tilesSize) {
	memset(m, 0, sizeof *m);
	m->kind = kind;
	m->rom = rom;
	m->romSize = romSize;
	m->tiles = tiles;
	m->tilesSize = tilesSize;
	if (kind == Z80TV_GAME) {
		m->cpuHz = 4000000;
		m->fps = 50.0;
		m->width = 216;
		m->height = 213;
	} else {
		m->cpuHz = 2764800;   // 11.0592 MHz / 4
		m->fps = 60.0;
		m->width = 256;
		m->height = 192;
	}
	m->frameClocks = (uint32_t) (m->cpuHz / m->fps);
	return true;
}

void z80tvReset(struct Z80tv* m) {
	memset(&m->s, 0, sizeof m->s);
	m->s.rows = 0xFF;
	m->s.ppi[3] = 0x9B;   // the 8255 powers on with every port an input
	cur = m;
	z80Power(MOSFET_NMOS);
	z80Reset();
}

void z80tvButtons(struct Z80tv* m, uint16_t buttons) {
	m->buttons = buttons;
}

size_t z80tvRunFrame(struct Z80tv* m, uint32_t* picture, int16_t* sound, size_t max) {
	cur = m;
	m->sound = sound;
	m->soundCount = 0;
	m->soundMax = max;
	int32_t const end = (int32_t) m->frameClocks;
	while (m->s.clock < end) {
		z80Instruction();
	}
	m->s.clock -= end;
	draw(m, picture);
	return m->soundCount;
}

void z80tvLoaded(struct Z80tv* m) {
	cur = m;
	z80Loaded();
	m->s.speaker &= 1;
	if (m->s.sampleAt >= m->cpuHz) m->s.sampleAt = 0;
	if (m->s.sampleHigh > m->cpuHz) m->s.sampleHigh = 0;
	if (m->s.clock < 0 || m->s.clock > (int32_t) m->frameClocks) m->s.clock = 0;
	if (!(m->s.hpIn >= -2 && m->s.hpIn <= 2) || !(m->s.hpOut >= -2 && m->s.hpOut <= 2)) m->s.hpIn = m->s.hpOut = 0;
}
