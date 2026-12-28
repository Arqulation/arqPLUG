/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "xavix2.h"

#include "../plug.h"
#include "../sets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Flags, in hr[4]
enum { F_Z = 1, F_N = 2, F_C = 4, F_V = 8, F_I = 16 };

// The interrupt levels the board raises
enum { IRQ_EDGE = 2, IRQ_TIMER2 = 5, IRQ_MATHS = 6, IRQ_VBLANK = 7, IRQ_SENSOR = 8, IRQ_TIMER = 10, IRQ_DMA = 12 };

// The two timers: periods at 0xFFFFE210 and E218, controls at E220 and E221, whose bit 0 runs the timer,
// bit 1 acknowledges it and starts its period afresh, bit 2 lets it interrupt and bit 3 makes the interrupt acknowledge itself
// The capture's 128 samples at E232's 42 cycles by eight, just inside the 50000 the sets wait
enum { SENSOR_TIME = 128 * 42 * 8 };

static const uint8_t timerLevel[2] = { IRQ_TIMER, IRQ_TIMER2 };

// The canvas's window that reaches the screen: its centre
enum { CANVAS_W = 2048, CANVAS_H = 1024 };

static inline uint32_t sext(uint32_t v, unsigned bits) {
	uint32_t const m = 1u << (bits - 1);
	return (v ^ m) - m;
}

// ---- The interrupt controller ----

static inline bool irqLine(const struct X2* m) {
	return m->s.active != 0;
}

static void irqRaise(struct X2* m, unsigned level) {
	// A level latches only while it is enabled, or in the second mask
	if ((m->s.enable | m->s.nmi) >> level & 1) {
		m->s.active |= (uint16_t) (1u << level);
	}
}

// ---- The bus ----

static uint8_t ioRead(struct X2* m, uint32_t a);
static void ioWritten(struct X2* m, uint32_t a, unsigned size, uint32_t v);
static void soundNow(struct X2* m);

// A byte written to the ROM reads back for a while: the fitness sets put a palette's address in a record in
// the ROM and fetch it a few instructions later. A cache in the chip is the likely reason; its size is a guess
static uint8_t romRead(const struct X2* m, uint32_t a) {
	for (unsigned i = 0; i < 16; i++) {
		if (m->s.romAt[i] == a) {
			return m->s.romByte[i];
		}
	}
	return m->rom[a];
}

static void romWritten(struct X2* m, uint32_t a, uint8_t v) {
	unsigned i = 0;
	while (i < 16 && m->s.romAt[i] != a) {
		i++;
	}
	if (i == 16) {
		i = m->s.romNext & 15;
		m->s.romNext = (uint8_t) (16 | ((i + 1) & 15)); // never 0 again: reads look here
	}
	m->s.romAt[i] = a;
	m->s.romByte[i] = v;
}

static inline uint8_t rd8(struct X2* m, uint32_t a) {
	if (a < X2_RAM_SIZE) {
		return m->s.ram[a];
	}
	if (a < X2_ROM_SIZE) {
		return m->s.romNext ? romRead(m, a) : m->rom[a]; // the ROM's low mirror, its first 64 KB under the RAM
	}
	if (a - 0x40000000u < X2_ROM_SIZE) {
		a -= 0x40000000u;
		return m->s.romNext ? romRead(m, a) : m->rom[a];
	}
	if (a - 0xC0000000u < X2_CRAM_SIZE) {
		return m->s.cram[a - 0xC0000000u];
	}
	if (a >= 0xFFFFE000u) {
		return ioRead(m, a);
	}
	return 0;
}

static inline void wr8(struct X2* m, uint32_t a, uint8_t v) {
	if (a < X2_RAM_SIZE) {
		m->s.ram[a] = v;
	} else if ((a & ~0x40000000u) < X2_ROM_SIZE) {
		romWritten(m, a & ~0x40000000u, v);
	} else if (a - 0xC0000000u < X2_CRAM_SIZE) {
		m->s.cram[a - 0xC0000000u] = v;
	} else if (a >= 0xFFFFE000u) {
		m->s.io[a & 0x1FFF] = v;
	}
}

// Data is little-endian, and the chip ignores the address bits below the access's size: a clearing loop
// that steps by two with four-byte stores counts on it
static uint32_t rd(struct X2* m, uint32_t a, unsigned size) {
	a &= ~(size - 1);
	if (a < X2_RAM_SIZE - 3) {
		const uint8_t* const p = m->s.ram + a;
		return size == 1 ? p[0] : size == 2 ? (uint32_t) (p[0] | p[1] << 8)
		                                    : (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
	}
	uint32_t v = 0;
	for (unsigned i = 0; i < size; i++) {
		v |= (uint32_t) rd8(m, a + i) << 8 * i;
	}
	return v;
}

static void wr(struct X2* m, uint32_t a, unsigned size, uint32_t v) {
	a &= ~(size - 1);
	for (unsigned i = 0; i < size; i++) {
		wr8(m, a + i, (uint8_t) (v >> 8 * i));
	}
	if (a >= 0xFFFFE000u) {
		ioWritten(m, a, size, v);
	}
}

// Code always comes from the ROM: at the low addresses, where data finds the RAM, the chip's paging brings
// the ROM's code in by itself
static inline uint8_t fetch8(const struct X2* m, uint32_t a) {
	a = a - 0x40000000u < X2_ROM_SIZE ? a - 0x40000000u : a;
	return a < X2_ROM_SIZE ? m->rom[a] : 0;
}

// ---- PIO and the EEPROM ----

static uint32_t io32(const struct X2* m, uint32_t a) {
	const uint8_t* const p = m->s.io + (a & 0x1FFF);
	return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

static uint16_t io16(const struct X2* m, uint32_t a) {
	const uint8_t* const p = m->s.io + (a & 0x1FFF);
	return (uint16_t) (p[0] | p[1] << 8);
}

// The pins set as outputs: mode field 3
static uint32_t outputs(const struct X2* m) {
	uint32_t out = 0;
	for (unsigned p = 0; p < 32; p++) {
		uint32_t const mode = io32(m, 0xFFFFE200u + (p >> 4) * 4);
		if ((mode >> 2 * (p & 15) & 3) == 3) {
			out |= 1u << p;
		}
	}
	return out;
}

static bool eepromOut(const struct X2* m) {
	return m->board == 2 ? m->s.eeprom64.out : m->board ? m->s.eeprom.out : true;
}

enum { PAD_CLOCK = 11, PAD_DATA = 21 };

// ---- The bike's receiver ----

// It shares the fitness base's clock on pin 12 and data on pin 11, answers on pin 14 and is selected by pin 15 low.
// Ready, it interrupts on pin 2; then the program sends a command, or takes the answer the next time it selects it
enum { BIKE_IDLE, BIKE_COMMAND, BIKE_ANSWER };
enum { BIKE_DATA = 11, BIKE_CLOCK = 12, BIKE_ANSWERS = 14, BIKE_SELECT = 15, BIKE_READY = 4000, BIKE_CODE = 1 };

static void bikeAnswer(struct X2* m) {
	struct X2State* const s = &m->s;
	uint8_t const command = s->bikeData[0] & 7, form = s->bikeData[1] & 15;
	uint8_t const state = s->crank & 0x8000 ? 0x80 : 0; // turns over once a turn; the low six are its own buttons
	uint8_t* const d = s->bikeData;
	d[0] = command;
	s->bikeLength = 2;
	if (command == 1) { // who is there
		d[1] = BIKE_CODE;
	} else if (command == 3) { // the state, or a number and the pulse, or all of them
		unsigned n = 1;
		if (form != 1) {
			d[n++] = state;
		}
		if (form) {
			d[n++] = 0;
			d[n++] = 0;
			d[n++] = 0;
		}
		s->bikeLength = (uint8_t) n;
	} else {
		d[1] = 0;
	}
}

static void bikeLines(struct X2* m, uint32_t lines) {
	struct X2State* const s = &m->s;
	uint8_t const now = (uint8_t) (lines >> BIKE_DATA & 31), was = s->bikeLines;
	enum { DATA = 1, CLOCK = 2, SELECT = 1 << (BIKE_SELECT - BIKE_DATA) };
	s->bikeLines = now;
	if ((now ^ was) & SELECT) {
		if (!(now & SELECT)) {
			if (s->bikePhase != BIKE_ANSWER) {
				s->bikePhase = BIKE_COMMAND;
			}
			s->bikeBits = 0;
			s->bikeAt = s->clock + BIKE_READY;
		} else {
			s->bikeAt = 0;
			if (s->bikePhase == BIKE_COMMAND && s->bikeBits >= 16) {
				bikeAnswer(m);
				s->bikePhase = BIKE_ANSWER;
			} else {
				s->bikePhase = BIKE_IDLE;
			}
		}
	} else if (!(now & SELECT) && (now ^ was) & CLOCK) {
		unsigned const at = s->bikeBits >> 3, bit = 7 - (s->bikeBits & 7);
		if (s->bikePhase == BIKE_ANSWER && !(now & CLOCK)) {
			s->bikeOut = at < s->bikeLength && s->bikeData[at] >> bit & 1;
			s->bikeBits += s->bikeBits < 255;
		} else if (s->bikePhase == BIKE_COMMAND && now & CLOCK) {
			if (at < sizeof s->bikeData) {
				s->bikeData[at] = (uint8_t) ((s->bikeData[at] & ~(1 << bit)) | (now & DATA) << bit);
			}
			s->bikeBits += s->bikeBits < 255;
		}
	}
}

static void pioLines(struct X2* m) {
	if (!m->board) {
		return;
	}
	uint32_t const out = outputs(m), latch = io32(m, 0xFFFFE208u);
	bool const sda = (out >> m->sdaPin & 1) ? (latch >> m->sdaPin & 1) : true;
	bool const scl = (out >> m->sclPin & 1) ? (latch >> m->sclPin & 1) : false;
	if (m->board == 2) {
		// The base's buttons are 32 bits behind pin 21: pin 12 low takes them in, pin 11 rising moves to the next
		uint8_t const lines = (out & latch) >> PAD_CLOCK & 3;
		if (!(lines & 2)) {
			m->s.padAt = 0;
		} else if (lines & ~m->s.padLines & 1) {
			m->s.padAt += m->s.padAt < 32;
		}
		m->s.padLines = lines;
		if (!m->mat) {
			bikeLines(m, latch);
		}
		i2cMem64Lines(&m->s.eeprom64, scl, sda);
	} else {
		i2cMemLines(&m->s.eeprom, scl, sda);
	}
}

// The sets whose buttons are known, each found by pressing its pins one by one at its menus
enum { GRIP_NONE, GRIP_4, GRIP_6 };

struct X2Keys {
	const char* set;
	bool eeprom; // it has the Bandai boards' EEPROM, on pins 16 and 17
	bool hands;  // the sensor watches the player's hands
	struct { uint16_t button; uint8_t pin; } key[8];
	uint8_t grip;        // the wireless controller: how many inputs its code carries
	uint16_t inputs[6];  // its buttons, lowest first
	bool letters;        // it has the letter pad
};

static const struct X2Keys setKeys[] = {
	{"ban_bldj", false, true, {{0, 0}}},
	{"ban_db2j", false, true, {{PLUG_A, 16}, {PLUG_B, 19}}}, // S and the star
	{"ban_dbz", false, true, {{0, 0}}},
	{"ban_naru", false, true, {{0, 0}}},
	{"epo_dab2j", false, false, {{PLUG_A, 12}, {PLUG_B, 13}, {PLUG_LEFT, 16}, {PLUG_RIGHT | PLUG_Y, 17}, {PLUG_L, 18}, {PLUG_R, 19}, {PLUG_X, 20}}, .letters = true},
	{"epo_dabj", false, false, {{PLUG_A, 13}, {PLUG_B, 14}, {PLUG_RIGHT, 15}, {PLUG_LEFT, 16}}, .letters = true},
	{"epo_dtcj", true, false, {{PLUG_A, 14}}, GRIP_4, {PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT}},
	{"epo_pabj", false, false, {{PLUG_A, 13}, {PLUG_RIGHT, 15}, {PLUG_LEFT, 16}, {PLUG_B, 17}, {PLUG_X, 18}}, .letters = true},
	{"epo_ssk2", true, false, {{PLUG_A, 14}, {PLUG_B, 15}}, GRIP_6, {PLUG_X, PLUG_Y, PLUG_DOWN, PLUG_UP, PLUG_LEFT, PLUG_RIGHT}},
	{"epo_sskj", true, false, {{PLUG_A, 14}, {PLUG_B, 15}}, GRIP_6, {PLUG_X, PLUG_Y, PLUG_DOWN, PLUG_UP, PLUG_LEFT, PLUG_RIGHT}},
};

// The infrared receiver's pin, and the length of a cell of its signal: 406 us, from the times the programs sample at
enum { GRIP_PIN = 7, GRIP_CELL = 40000 };

// The letter pad's keys, counted from 1 through the pairs of its lines, by where a Japanese keyboard has each kana.
// The rest of its keys go straight to one of the program's parts
static uint8_t letterHeld(const struct X2* m) {
	#define K(c) (PLUG_KEY_A + (c) - 'A')
	#define N(d) (PLUG_KEY_0 + (d))
	static const uint8_t keys[] = {
		[N(3)] = 9, [K('E')] = 10, [N(4)] = 11, [N(5)] = 12, [N(6)] = 13,                       // a i u e o
		[K('T')] = 15, [K('G')] = 16, [K('H')] = 17, [PLUG_KEY_COLON] = 18, [K('B')] = 19,      // ka
		[K('X')] = 21, [K('D')] = 22, [K('R')] = 23, [K('P')] = 24, [K('C')] = 25,              // sa
		[K('Q')] = 27, [K('A')] = 28, [K('Z')] = 29, [K('W')] = 30, [K('S')] = 31,              // ta
		[K('U')] = 33, [K('I')] = 34, [N(1)] = 35, [PLUG_KEY_COMMA] = 36, [K('K')] = 37,        // na
		[K('F')] = 39, [K('V')] = 40, [N(2)] = 41, [PLUG_KEY_CARET] = 42, [PLUG_KEY_MINUS] = 43, // ha
		[K('J')] = 45, [K('N')] = 46, [PLUG_KEY_SLASH] = 48, [K('M')] = 49,                     // ma mi me mo
		[N(7)] = 51, [N(8)] = 53, [N(9)] = 55,                                                  // ya yu yo
		[K('O')] = 57, [K('L')] = 58, [PLUG_KEY_PERIOD] = 59, [PLUG_KEY_SEMICOLON] = 60, [PLUG_KEY_RO] = 61, // ra
		[N(0)] = 63, [K('Y')] = 65,                                                             // wa n
		[PLUG_KEY_AT] = 38, [PLUG_KEY_BRACKET] = 44,                                            // the two voicing marks
		[PLUG_KEY_ERASE] = 50, [PLUG_KEY_SPACE] = 56, [PLUG_KEY_ENTER] = 78,
		[PLUG_KEY_HOME] = 5, [PLUG_KEY_MODE] = 52,                                              // the menu and the letters
	};
	// With Shift: the small tsu, wo, the long mark and mu, whose own key a Western keyboard lacks
	static const uint8_t shifted[][2] = { { K('Z'), 32 }, { N(0), 64 }, { PLUG_KEY_MINUS, 66 }, { PLUG_KEY_BRACKET, 47 } };
	#undef K
	#undef N
	if (m->typed >> PLUG_KEY_SHIFT & 1) {
		for (unsigned i = 0; i < sizeof shifted / sizeof *shifted; i++) {
			if (m->typed >> shifted[i][0] & 1) {
				return shifted[i][1];
			}
		}
	}
	for (unsigned i = 0; i < sizeof keys; i++) {
		if (keys[i] && (m->typed >> i & 1)) {
			return keys[i];
		}
	}
	// A pad's one letter is for the names that must be given
	return m->buttons & PLUG_START ? 5 : m->buttons & PLUG_SELECT ? 9 : 0;
}

// What the input pins read: the pad's buttons where the board's port list puts them, active high
static uint32_t inputs(const struct X2* m) {
	uint16_t const b = m->buttons;
	uint32_t in = 0;
	if (m->keys) {
		for (unsigned i = 0; i < 8 && m->keys->key[i].button; i++) {
			in |= (b & m->keys->key[i].button) ? 1u << m->keys->key[i].pin : 0;
		}
	} else if (m->board == 1) {
		// Buttons 1 and 2 at 16 and 17, the stick's up and down at 18 and 19, buttons 3 up from 0
		static const uint16_t pad[] = { PLUG_X, PLUG_Y, PLUG_L, PLUG_R, PLUG_START, PLUG_SELECT, PLUG_LEFT, PLUG_RIGHT };
		for (unsigned i = 0; i < sizeof pad / sizeof *pad; i++) {
			in |= (b & pad[i]) ? 1u << i : 0;
		}
		in |= (b & PLUG_A) ? 1u << 16 : 0;
		in |= (b & PLUG_B) ? 1u << 17 : 0;
		in |= (b & PLUG_UP) ? 1u << 18 : 0;
		in |= (b & PLUG_DOWN) ? 1u << 19 : 0;
	}
	if (m->keys && m->keys->grip) {
		in = (in & ~(1u << GRIP_PIN)) | (uint32_t) m->s.gripLine << GRIP_PIN;
	}
	if (m->letter) {
		// A key of the letter pad joins two of pins 0-12. The program drives one at a time and sees which other follows
		unsigned low = m->letter - 1u, high = 1;
		while (low >= high) {
			low -= high++;
		}
		uint32_t const pair = 1u << low | 1u << high;
		if (outputs(m) & io32(m, 0xFFFFE208u) & pair) {
			in |= pair;
		}
	}
	if (m->board) {
		in &= ~(1u << m->sdaPin | 1u << m->sclPin);
		in |= (uint32_t) eepromOut(m) << m->sdaPin;
		if (m->board == 2) { // low for a button held
			// The base's yes, no and arrows, then what is plugged in, then the mat's pads: the front
			// row from the left, and the back two. Bit 10 alone says a mat; 17 and 19 do nothing.
			static const uint16_t base[20] = { PLUG_A, PLUG_B, PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT };
			static const uint16_t mat[20] = { [12] = PLUG_LEFT, PLUG_L, PLUG_R, PLUG_RIGHT, PLUG_Y, 0, PLUG_X };
			unsigned const at = m->s.padAt;
			bool const held = at < 20 && (b & base[at] || (m->mat && (at == 10 || b & mat[at])));
			in |= (uint32_t) !held << PAD_DATA;
			if (!m->mat) {
				in = (in & ~(1u << BIKE_ANSWERS)) | (uint32_t) m->s.bikeOut << BIKE_ANSWERS;
			}
		}
	}
	return in;
}

// ---- The wireless controllers ----

// A code is a run of cells: the inputs upside down, a filler where three in a row could be alike, and checks.
// Worked out from the codes the programs accept: epo_sskj lists 64, epo_ssk2 takes the same by their pulses'
// lengths, and epo_dtcj lists 16 of the shorter kind
static uint16_t gripCode(const struct X2* m) {
	unsigned b[6], n = 0;
	uint16_t cells = 0;
	for (unsigned i = 0; i < 6; i++) {
		b[i] = (m->buttons & m->keys->inputs[i]) != 0;
	}
	if (m->keys->grip == GRIP_6) {
		unsigned const c[] = { 1, !b[0], !b[1], b[1] & (b[0] | b[2]), !b[2], !b[3], !b[4], b[4] & (b[3] | b[5]), !b[5],
			b[0] ^ b[2] ^ b[5], 1 ^ b[0] ^ b[3] ^ b[4], b[1] ^ b[2] ^ b[4] ^ b[5], 1 ^ b[1] ^ b[3] ^ b[4] ^ b[5], 1 };
		for (; n < sizeof c / sizeof *c; n++) {
			cells |= (uint16_t) (c[n] << n);
		}
	} else {
		unsigned const c[] = { 1, 0, !b[0], b[0] & b[1], !b[1], !b[2], b[2] & b[3], !b[3],
			b[0] ^ b[2], 1 ^ b[0] ^ b[3], b[1] ^ b[2], 1 ^ b[1] ^ b[3], 1 };
		for (; n < sizeof c / sizeof *c; n++) {
			cells |= (uint16_t) (c[n] << n);
		}
	}
	return cells;
}

// The next change: the line falls to start, then come the cells, then it rests high. The long code's start is two
// and a half cells low; the short one's is one low, with its first cell two and a half long. A falling edge
// interrupts while E268's bit 3 is set, or a rising one with E269's clear
static void gripRun(struct X2* m) {
	struct X2State* const s = &m->s;
	bool const six = m->keys->grip == GRIP_6;
	unsigned const count = six ? 14 : 13, at = s->gripStep++;
	uint8_t const was = s->gripLine;
	if (!at) {
		s->gripCells = gripCode(m);
		s->gripLine = 0;
	} else {
		s->gripLine = at > count ? 1 : s->gripCells >> (at - 1) & 1;
	}
	s->gripAt = at > count ? 0 : s->gripAt + (at == (six ? 0 : 1) ? GRIP_CELL * 5 / 2 : GRIP_CELL);
	if (was != s->gripLine && (s->io[0x268] & 8) && s->gripLine != (s->io[0x269] >> 3 & 1)) {
		irqRaise(m, IRQ_EDGE);
	}
}

// ---- The hands' sensor ----

// E241 = 2 records the sensor's line, 128 samples into the memory from E244 to E246. The sets take two samples as
// a bit: 1, 0, 1, six numbers of six bits, lowest first (each hand's x, y and size), then 1, 0, 1
static void sensorDone(struct X2* m) {
	uint64_t bits = 5;
	for (unsigned i = 0; i < 6; i++) {
		bits |= (uint64_t) (m->hand[i / 3][i % 3] & 63) << (3 + 6 * i);
	}
	bits |= (uint64_t) 5 << 39;
	uint32_t const to = io16(m, 0xFFFFE244u);
	for (unsigned i = 0; i < 16; i++) {
		uint8_t v = 0;
		for (unsigned k = 0; k < 4; k++) {
			unsigned const n = 4 * i + k;
			v |= (uint8_t) ((bits >> n & 1) * 3 << 2 * k);
		}
		wr8(m, to + i, v);
	}
	m->s.sensorAt = 0;
	irqRaise(m, IRQ_SENSOR);
}

bool x2Hands(const struct X2* m) {
	return m->keys && m->keys->hands;
}

// The pad's hands, once a picture. The stick or the arrows move a hand, which stays in view for four seconds; X, Y, L
// and R swing it across, down, back across and up, A pushes it forward and B brings the other hand up beside it.
// Where the set has buttons of its own on A and B, Start and Select do those two
static void handsRun(struct X2* m) {
	enum { SWING = 12, SHOWN = 240, NEAR = 40, FAR = 14 };
	struct X2State* const s = &m->s;
	bool const own = m->keys->key[0].button;
	uint16_t const b = m->buttons, pressed = b & ~s->handKeys, pushKey = own ? PLUG_START : PLUG_A, bothKey = own ? PLUG_SELECT : PLUG_B;
	static const uint16_t swings[4] = { PLUG_X, PLUG_Y, PLUG_L, PLUG_R };
	s->handKeys = b;
	int const dx = b & PLUG_LEFT ? -256 : b & PLUG_RIGHT ? 256 : m->stick[0] / 100;
	int const dy = b & PLUG_DOWN ? -256 : b & PLUG_UP ? 256 : -m->stick[1] / 100;
	if (dx > 24 || dx < -24 || dy > 24 || dy < -24) {
		int const x = s->handX + dx, y = s->handY + dy;
		s->handX = (int16_t) (x < 0 ? 0 : x > 63 * 256 ? 63 * 256 : x);
		s->handY = (int16_t) (y < 0 ? 0 : y > 63 * 256 ? 63 * 256 : y);
		s->handShown = SHOWN;
	}
	for (unsigned n = 0; n < 4; n++) {
		if (pressed & swings[n]) {
			s->swing = 1;
			s->swingWay = (uint8_t) n;
		}
	}
	if (b & (pushKey | bothKey)) {
		s->handShown = SHOWN;
	}
	s->push = b & pushKey ? (uint8_t) (s->push < SWING ? s->push + 1 : SWING) : 0;
	int x = s->handX >> 8, y = s->handY >> 8;
	if (s->swing) {
		int const go = 6 + (s->swing - 1) * 51 / (SWING - 1);
		x = s->swingWay == 0 ? go : s->swingWay == 2 ? 63 - go : 32;
		y = s->swingWay == 1 ? 63 - go : s->swingWay == 3 ? go : 32;
		s->swing = s->swing < SWING ? s->swing + 1 : 0;
	}
	bool const shown = s->swing || s->handShown;
	s->handShown -= s->handShown != 0;
	m->hand[0][0] = (uint8_t) x;
	m->hand[0][1] = (uint8_t) y;
	m->hand[0][2] = shown ? (uint8_t) (FAR + s->push * (NEAR - FAR) / SWING) : 0;
	m->hand[1][0] = (uint8_t) (63 - x);
	m->hand[1][1] = (uint8_t) y;
	m->hand[1][2] = b & bothKey ? m->hand[0][2] : 0;
}

// ---- Video: the draw lists ----

static uint32_t colour(uint16_t c) {
	unsigned const r = c & 31, g = c >> 5 & 31, b = c >> 10 & 31;
	return (uint32_t) ((r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2));
}

static int compareDown(const void* a, const void* b) {
	uint32_t const x = *(const uint32_t*) a, y = *(const uint32_t*) b;
	return x < y ? 1 : x > y ? -1 : 0;
}

// The part of the canvas the screen shows. E650 is a dot's width, E656 and E658 the corner; the CRTC's
// registers tell an interlaced picture (E644), and the display's control a 50 Hz one
struct View {
	int x, y, w, h;
};

static struct View view(const struct X2* m) {
	unsigned const dot = m->s.io[0x650];
	bool const tall = io16(m, 0xFFFFE644u) == 2, pal = m->s.io[0x60A] & 0x20;
	struct View v = { io16(m, 0xFFFFE656u) & (CANVAS_W - 1), io16(m, 0xFFFFE658u) & (CANVAS_H - 1), tall ? 640 : 320, pal ? 288 : 240 };
	if (dot >= 8 && dot <= 20) {
		v.w = (int) (5120 / dot);
	}
	v.h <<= tall;
	return v;
}

// A colour with its top bit set lets some of what's behind it through: the lowest bits of blue, green and red
// say how many sevenths, and what's left of the colour is added. 8421, black with all seven, is nothing at all
static inline void dot(struct X2* m, size_t at, uint16_t c) {
	if (!(c & 0x8000)) {
		m->screen[at] = colour(c);
		return;
	}
	if (c == 0x8421) {
		return;
	}
	uint32_t const behind = (c >> 8 & 4) | (c >> 4 & 2) | (c & 1), front = colour(c & 0x7BDE), back = m->screen[at];
	uint32_t out = 0;
	for (unsigned s = 0; s < 24; s += 8) {
		uint32_t const sum = (front >> s & 0xFF) + (back >> s & 0xFF) * behind / 7;
		out |= (sum > 0xFF ? 0xFF : sum) << s;
	}
	m->screen[at] = out;
}

// The display's control bit 2 picks the sprites' layout: 11 bits of x, 10 of y and 8 of depth, or 10, 9 and 7
// with positions from the middle quarter's corner
static bool smallSprites(const struct X2* m) {
	return m->s.io[0x60A] & 4;
}

// List 1: rectangles of pixels
static void drawSprite(struct X2* m, struct View v, uint32_t i) {
	uint32_t const at0 = io16(m, 0xFFFFE40Cu) + 8 * i;
	uint32_t const sizes = io16(m, 0xFFFFE608u), bases = io16(m, 0xFFFFE622u);
	bool const small = smallSprites(m);
	uint32_t const lo = rd(m, at0, 4), hi = rd(m, at0 + 4, 4);
	int const x = (small ? (int) (lo & 0x3FF) + CANVAS_W / 4 : (int) (lo & 0x7FF)) - v.x;
	int const y = (small ? (int) (lo >> 10 & 0x1FF) + CANVAS_H / 4 : (int) (lo >> 11 & 0x3FF)) - v.y;
	unsigned const size = (lo >> 30 | hi << 2) & 0x3F;
	// The scales have four bits of fraction
	unsigned const sx = hi >> 4 & 0x3F, sy = hi >> 10 & 0x3F;
	uint32_t const offset = hi >> 16 & 0x3FF, which = hi >> 26 & 0x3F;
	uint32_t const desc = rd(m, sizes + 4 * size, 4);
	unsigned const w = (desc & 0xFF) + 1, h = (desc >> 8 & 0xFF) + 1, bpp = (desc >> 24 & 7) + 1;
	unsigned const bank = desc >> 27;
	uint32_t const data = (rd(m, bases + 2 * which, 2) << 14) + offset * 32;
	int const outW = (int) (w * sx + 15) >> 4, outH = (int) (h * sy + 15) >> 4;
	if (!sx || !sy || x >= v.w || y >= v.h || x + outW <= 0 || y + outH <= 0) {
		return;
	}
	unsigned const perWord = 64 / bpp, rowBytes = (w + perWord - 1) / perWord * 8;
	uint32_t const pixMask = (1u << bpp) - 1;
	int const last = y + outH < v.h ? y + outH : v.h;
	uint16_t line[256];
	unsigned have = ~0u;
	for (int cy = y > 0 ? y : 0; cy < last; cy++) {
		unsigned const row = (unsigned) (cy - y) * 16 / sy;
		if (row != have) {
			uint32_t at = data + row * rowBytes;
			uint64_t word = 0;
			unsigned left = 0;
			for (unsigned col = 0; col < w; col++) {
				if (!left) {
					word = (uint64_t) rd(m, at, 4) | (uint64_t) rd(m, at + 4, 4) << 32;
					at += 8;
					left = perWord;
				}
				unsigned const index = ((bank << bpp) | (unsigned) (word & pixMask)) & 0x1FF;
				word >>= bpp;
				left--;
				line[col] = (uint16_t) (m->s.cram[index * 4] | m->s.cram[index * 4 + 1] << 8);
			}
			have = row;
		}
		int const right = x + outW < v.w ? x + outW : v.w;
		for (int cx = x > 0 ? x : 0; cx < right; cx++) {
			uint16_t const raw = line[(unsigned) (cx - x) * 16 / sx];
			dot(m, (size_t) (cy * v.w + cx), raw);
		}
	}
}

// A texture is kept as two triangles, each folded into half its height: the part past the middle line is
// turned round beside the rest. The entry's bit 125 says that each 64-bit word is a block of dots, as wide as
// this for each depth; otherwise the lines are plain, 1, 2, 4... bytes long
struct Texture {
	uint32_t data; // where its pixels start
	unsigned w, h, bpp, bank;
	unsigned blockW, blockH, columns, lines;
	bool blocks;
	unsigned lineBytes, lineDots;
};

static struct Texture texture(struct X2* m, uint32_t at) {
	static uint8_t const widths[8] = {8, 8, 7, 4, 4, 5, 3, 4};
	uint32_t const where = rd(m, at + 10, 2), size = rd(m, at + 12, 2) & 0x3F;
	uint32_t const desc = rd(m, io16(m, 0xFFFFE608u) + 4 * size, 4);
	struct Texture t;
	t.data = (rd(m, io16(m, 0xFFFFE622u) + 2 * (where >> 10), 2) << 14) + (where & 0x3FF) * 32;
	t.w = (desc & 0xFF) + 1;
	t.h = (desc >> 8 & 0xFF) + 1;
	t.bpp = (desc >> 24 & 7) + 1;
	t.bank = desc >> 27;
	t.blockW = widths[t.bpp - 1];
	t.blockH = 64 / t.bpp / t.blockW;
	t.columns = (t.w + t.blockW - 1) / t.blockW;
	t.lines = ((t.h + 1) / 2 + t.blockH - 1) / t.blockH * t.blockH;
	t.lineDots = t.columns * t.blockW;
	t.blocks = !(m->s.io[0x60A] & 4);
	if (!t.blocks) {
		t.lines = (t.h + 1) / 2;
		// A line is 1, 2 or 4 bytes, or whole words
		unsigned const perWord = 64 / t.bpp;
		for (t.lineBytes = 1; t.lineBytes < 8 && t.lineBytes * 8 / t.bpp < t.w; t.lineBytes *= 2) {
		}
		if (t.lineBytes == 8) {
			t.lineBytes *= (t.w + perWord - 1) / perWord;
		}
		t.lineDots = t.lineBytes < 8 ? t.lineBytes * 8 / t.bpp : t.lineBytes / 8 * perWord;
	}
	return t;
}

static uint16_t texel(struct X2* m, const struct Texture* t, unsigned x, unsigned y) {
	if (y >= t->lines) {
		x = t->lineDots - 1 - x;
		y = t->lines * 2 - 1 - y;
	}
	uint32_t at = t->data + 8 * (y / t->blockH * t->columns + x / t->blockW);
	unsigned bit = (y % t->blockH * t->blockW + x % t->blockW) * t->bpp;
	if (!t->blocks) {
		unsigned const perWord = 64 / t->bpp;
		uint32_t const byte = t->data + y * t->lineBytes + x / perWord * 8;
		at = byte & ~7u;
		bit = x % perWord * t->bpp + (byte & 7) * 8;
	}
	uint64_t const word = (uint64_t) rd(m, at, 4) | (uint64_t) rd(m, at + 4, 4) << 32;
	unsigned const index = (t->bank << t->bpp | (unsigned) (word >> bit & ((1u << t->bpp) - 1))) & 0x1FF;
	return (uint16_t) (m->s.cram[index * 4] | m->s.cram[index * 4 + 1] << 8);
}

// A textured entry has two weights in place of the first and third colours' low bits, with six bits of
// fraction: how much the second and third corners count against the first, which is what makes a texture
// shrink into the distance. The first colour's top five bits are the light
static uint16_t textured(struct X2* m, const struct Texture* t, const int e[3], uint32_t w1, uint32_t w2,
		unsigned lit) {
	int64_t const a = (int64_t) e[1] * w1, b = (int64_t) e[2] * w2, sum = (int64_t) e[0] * 64 + a + b;
	// Corners far enough off weigh nothing, and then the edge between them has no sum
	unsigned x = sum ? (unsigned) (a * t->w / sum) : 0, y = sum ? (unsigned) (b * t->h / sum) : 0;
	x = x < t->w ? x : t->w - 1;
	y = y < t->h ? y : t->h - 1;
	uint16_t const c = texel(m, t, x, y);
	if (c == 0x8421) {
		return c;
	}
	uint16_t const keep = c & 0x8000 ? 0x8421 : 0; // how much shows through stays as it is
	uint16_t out = c & keep;
	for (unsigned s = 0; s < 15; s += 5) {
		out |= (uint16_t) (((c >> s & 31) * lit / 31 << s) & ~keep);
	}
	return out;
}

// List 0: triangles, 16 bytes each. The first 64 bits are a flag and three corners, 10 bits of y then 11
// of x; then a colour for each corner and the depth, from the third colour's top bit up
static void drawTriangle(struct X2* m, struct View v, uint32_t i) {
	uint32_t const at = io16(m, 0xFFFFE400u) + 16 * i;
	uint64_t const pos = (uint64_t) rd(m, at, 4) | (uint64_t) rd(m, at + 4, 4) << 32;
	int px[3], py[3];
	uint16_t c[3];
	for (unsigned n = 0; n < 3; n++) {
		py[n] = (int) (pos >> (1 + 21 * n) & 0x3FF) - v.y;
		px[n] = (int) (pos >> (11 + 21 * n) & 0x7FF) - v.x;
		c[n] = (uint16_t) rd(m, at + 8 + 2 * n, 2);
	}
	int const area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
	if (!area) {
		return;
	}
	int const sign = area < 0 ? -1 : 1, whole = area * sign;
	int x0 = v.w, x1 = 0, y0 = v.h, y1 = 0;
	for (unsigned n = 0; n < 3; n++) {
		x0 = px[n] < x0 ? px[n] : x0;
		x1 = px[n] > x1 ? px[n] : x1;
		y0 = py[n] < y0 ? py[n] : y0;
		y1 = py[n] > y1 ? py[n] : y1;
	}
	x0 = x0 < 0 ? 0 : x0;
	y0 = y0 < 0 ? 0 : y0;
	x1 = x1 > v.w ? v.w : x1;
	y1 = y1 > v.h ? v.h : y1;
	struct Texture tex = {0};
	if (!(pos & 1)) {
		tex = texture(m, at);
	}
	bool const flat = ((c[0] ^ c[1]) & 0x7FFF) == 0 && ((c[0] ^ c[2]) & 0x7FFF) == 0;
	for (int y = y0; y < y1; y++) {
		for (int x = x0; x < x1; x++) {
			int e[3];
			for (unsigned n = 0; n < 3; n++) {
				unsigned const a = (n + 1) % 3, b = (n + 2) % 3;
				e[n] = ((px[b] - px[a]) * (y - py[a]) - (py[b] - py[a]) * (x - px[a])) * sign;
			}
			if (e[0] < 0 || e[1] < 0 || e[2] < 0) {
				continue;
			}
			uint16_t mix = c[0] & 0x7FFF;
			if (!(pos & 1)) {
				mix = textured(m, &tex, e, c[0] & 0xFF, c[2] >> 7 & 0xFF, c[0] >> 10 & 31);
			} else if (!flat) {
				mix = 0;
				for (unsigned s = 0; s < 15; s += 5) {
					int64_t sum = 0;
					for (unsigned n = 0; n < 3; n++) {
						sum += (int64_t) e[n] * (c[n] >> s & 31);
					}
					mix |= (uint16_t) (sum / whole << s);
				}
			}
			dot(m, (size_t) (y * v.w + x), mix);
		}
	}
}

// Both lists together, the farthest first, since a dot can let what's behind it through. A sprite's depth makes
// the top bits of the triangles' twelve. The logo's background alone has bits 30 and 31 set, and lies behind all. At one depth a list's first entry ends on top, and sprites over triangles
static void drawLists(struct X2* m, unsigned which) {
	uint32_t const triangles = which & 1 ? io16(m, 0xFFFFE404u) : 0, sprites = which & 2 ? io16(m, 0xFFFFE410u) : 0;
	uint32_t const at0 = io16(m, 0xFFFFE400u), at1 = io16(m, 0xFFFFE40Cu);
	bool const small = smallSprites(m);
	struct View const v = view(m);
	uint32_t n = 0;
	for (uint32_t i = 0; i < triangles; i++) {
		uint32_t const last = rd(m, at0 + 16 * i + 12, 4);
		m->order[n++] = (last >> 30) << 29 | (last >> 15 & 0xFFF) << 17 | 0x10000 | (0xFFFF - i);
	}
	for (uint32_t i = 0; i < sprites; i++) {
		uint32_t const lo = rd(m, at1 + 8 * i, 4);
		m->order[n++] = (small ? (lo >> 19 & 0x7F) << 5 : (lo >> 21 & 0xFF) << 4) << 17 | (0xFFFF - i);
	}
	qsort(m->order, n, sizeof *m->order, compareDown);
	for (uint32_t k = 0; k < n; k++) {
		if (m->order[k] & 0x10000) {
			drawTriangle(m, v, 0xFFFF - (m->order[k] & 0xFFFF));
		} else {
			drawSprite(m, v, 0xFFFF - (m->order[k] & 0xFFFF));
		}
	}
}

// Drawing takes the chip time: dombikec starts the lists and fills in the pictures' addresses 3000 cycles later. So
// the lists wait a little, or for the frame's end, which also gives the programs time to start both
enum { DRAW_WAIT = 4096 };

static void listStarted(struct X2* m, unsigned which) {
	if (m->lists & which) {
		drawLists(m, m->lists);
		m->lists = 0;
	}
	m->lists |= which;
	m->s.drawAt = m->s.clock + DRAW_WAIT;
}

static void clearCanvas(struct X2* m) {
	uint32_t const c = colour(io16(m, 0xFFFFE60Eu));
	for (size_t i = 0; i < X2_MAX_WIDTH * X2_MAX_HEIGHT; i++) {
		m->screen[i] = c;
	}
}

// ---- The maths unit: models' points into the triangles' list ----

// A point or normal is three signed 10-bit numbers from bit 2 up: z, y, x. A point's have eight bits of
// fraction, and the low two bits say how many fewer
static void unpack(uint32_t v, bool point, int32_t p[3]) {
	int32_t const scale = point ? 1 << (v & 3) : 1;
	p[2] = (int32_t) sext(v >> 2 & 0x3FF, 10) * scale;
	p[1] = (int32_t) sext(v >> 12 & 0x3FF, 10) * scale;
	p[0] = (int32_t) sext(v >> 22, 10) * scale;
}

// 10: the matrix at the source times the one in the registers, both three rows of three 16.16 numbers and
// a move, into the destination
static void matrixProduct(struct X2* m, uint32_t src, uint32_t dst) {
	int32_t a[12], b[12], out[12];
	for (unsigned i = 0; i < 12; i++) {
		a[i] = (int32_t) rd(m, src + 4 * i, 4);
		b[i] = (int32_t) io32(m, 0xFFFFE800u + 4 * i);
	}
	for (unsigned row = 0; row < 3; row++) {
		for (unsigned col = 0; col < 4; col++) {
			int64_t sum = 0;
			for (unsigned k = 0; k < 3; k++) {
				sum += (int64_t) a[row * 4 + k] * b[k * 4 + col];
			}
			out[row * 4 + col] = (int32_t) (uint32_t) (sum >> 16) + (col == 3 ? a[row * 4 + 3] : 0);
		}
	}
	for (unsigned i = 0; i < 12; i++) {
		wr(m, dst + 4 * i, 4, (uint32_t) out[i]);
	}
}

// One point through the matrix: 8.8, the moves and the result 16.16
static void transform(struct X2* m, const int32_t p[3], int64_t v[3]) {
	for (unsigned row = 0; row < 3; row++) {
		int64_t sum = 0;
		for (unsigned k = 0; k < 3; k++) {
			sum += (int64_t) (int16_t) io16(m, 0xFFFFE800u + 16 * row + 4 * k) * p[k];
		}
		v[row] = sum + (int32_t) io32(m, 0xFFFFE80Cu + 16 * row);
	}
}

static int64_t onScreen(struct X2* m, int64_t v, int64_t z) {
	return z > 0 ? v * io16(m, 0xFFFFE840u) * 2 / z : 0x7FFFFFFF;
}

// Its place in half dots from the canvas's corner, 0xFFFF where the canvas doesn't reach
static uint32_t placed(struct X2* m, int64_t v, uint32_t centre, int64_t size) {
	int64_t const at = v + io16(m, centre);
	return at >= 0 && at < size * 2 ? (uint32_t) at : 0xFFFF;
}

// 0C: points onto the screen. Each comes out as its depth in 16.16, then y and x
static void projectPoints(struct X2* m, uint32_t src, uint32_t dst, uint32_t count) {
	for (uint32_t i = 0; i < count; i++) {
		int32_t p[3];
		int64_t v[3];
		unpack(rd(m, src + 4 * i, 4), true, p);
		transform(m, p, v);
		wr(m, dst + 8 * i, 4, (uint32_t) (int32_t) v[2]);
		wr(m, dst + 8 * i + 4, 2, placed(m, onScreen(m, v[1], v[2]), 0xFFFFE84Au, CANVAS_H));
		wr(m, dst + 8 * i + 6, 2, placed(m, onScreen(m, v[0], v[2]), 0xFFFFE848u, CANVAS_W));
	}
}

// One axis of a direction turned by the matrix of nine numbers, 8.8 each
static int64_t turned(struct X2* m, const int32_t n[3], unsigned row) {
	int64_t sum = 0;
	for (unsigned k = 0; k < 3; k++) {
		sum += (int64_t) (int32_t) io32(m, 0xFFFFE800u + 12 * row + 4 * k) * n[k];
	}
	return sum;
}

// A normal's light, 0 to 31: the light's own part E856, and E84C's by how squarely it faces E850-E854
static uint8_t light(struct X2* m, uint32_t packed) {
	int32_t n[3];
	int64_t dot = 0;
	unpack(packed, false, n);
	for (unsigned row = 0; row < 3; row++) {
		dot += (turned(m, n, row) >> 8) * (int16_t) io16(m, 0xFFFFE850u + 2 * row);
	}
	int64_t const lit = m->s.io[0x856] + (dot > 0 ? dot * m->s.io[0x84C] / (511 * 32768) : 0);
	return (uint8_t) (lit > 31 ? 31 : lit);
}

// 4D: the triangles' corner numbers become places on the screen, and those not seen are dropped
static void placeTriangles(struct X2* m, uint32_t points, uint32_t list, uint32_t count) {
	uint32_t kept = 0;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t const from = list + 16 * i, to = list + 16 * kept;
		uint32_t const flags = rd(m, from, 2);
		int64_t depth = 0;
		int x[3], y[3];
		int32_t zs[3];
		bool seen = true;
		for (unsigned n = 0; n < 3; n++) {
			uint32_t const p = points + 8 * rd(m, from + 2 + 2 * n, 2);
			int32_t const z = (int32_t) rd(m, p, 4);
			y[n] = (int) rd(m, p + 4, 2);
			x[n] = (int) rd(m, p + 6, 2);
			zs[n] = z;
			depth += z;
			seen &= z > 0 && x[n] != 0xFFFF && y[n] != 0xFFFF;
		}
		int64_t const area = (int64_t) (x[1] - x[0]) * (y[2] - y[0]) - (int64_t) (x[2] - x[0]) * (y[1] - y[0]);
		if (!seen || (!(flags & 2) && area <= 0)) {
			continue;
		}
		uint64_t pos = flags & 1;
		for (unsigned n = 0; n < 3; n++) {
			pos |= (uint64_t) (y[n] >> 1) << (1 + 21 * n) | (uint64_t) (x[n] >> 1) << (11 + 21 * n);
		}
		depth = depth / 3 >> 11; // 128 is as far as it goes
		uint32_t colours = rd(m, from + 8, 4), rest = rd(m, from + 12, 4);
		if (!(flags & 1)) { // the texture's weights go with how near the corners are
			uint64_t const w1 = (uint64_t) (colours & 0xFF) * (uint32_t) zs[0] / (uint32_t) zs[1];
			uint64_t const w2 = (uint64_t) (rest >> 7 & 0xFF) * (uint32_t) zs[0] / (uint32_t) zs[2];
			colours = (colours & ~0xFFu) | (uint32_t) (w1 > 255 ? 255 : w1);
			rest = (rest & ~0x7F80u) | (uint32_t) (w2 > 255 ? 255 : w2) << 7;
		}
		wr(m, to, 4, (uint32_t) pos);
		wr(m, to + 4, 4, (uint32_t) (pos >> 32));
		wr(m, to + 8, 4, colours);
		wr(m, to + 12, 4, (rest & 0xF8007FFF) | (uint32_t) (depth > 0xFFE ? 0xFFE : depth) << 15);
		kept++;
	}
	m->s.io[0x85C] = (uint8_t) kept;
	m->s.io[0x85D] = (uint8_t) (kept >> 8);
}

static uint32_t squareRoot(uint32_t v) {
	uint32_t root = 0;
	for (uint32_t bit = 1u << 15; bit; bit >>= 1) {
		if ((uint64_t) (root | bit) * (root | bit) <= v) {
			root |= bit;
		}
	}
	return root;
}

static void maths(struct X2* m, uint8_t command) {
	uint32_t const src = io16(m, 0xFFFFE860u), count = io16(m, 0xFFFFE85Au) + 1u;
	uint32_t const dst = io16(m, 0xFFFFE862u), list = io16(m, 0xFFFFE864u);
	switch (command & 0x3F) {
	// 0C in its three steps. 1 leaves z, y and x in 16.16; 2 the depth, then how far down and right of
	// the middle; 3 adds the middle
	case 0x01:
		for (uint32_t i = 0; i < count; i++) {
			int32_t p[3];
			int64_t v[3];
			unpack(rd(m, src + 4 * i, 4), true, p);
			transform(m, p, v);
			for (unsigned k = 0; k < 3; k++) {
				wr(m, dst + 12 * i + 4 * k, 4, (uint32_t) (int32_t) v[2 - k]);
			}
		}
		break;
	case 0x02:
		for (uint32_t i = 0; i < count; i++) {
			int32_t const z = (int32_t) rd(m, src + 12 * i, 4);
			int64_t const y = onScreen(m, (int32_t) rd(m, src + 12 * i + 4, 4), z);
			int64_t const x = onScreen(m, (int32_t) rd(m, src + 12 * i + 8, 4), z);
			wr(m, dst + 8 * i, 4, (uint32_t) z);
			wr(m, dst + 8 * i + 4, 2, (uint32_t) (y > 0x7FFF ? 0x7FFF : y < -0x8000 ? -0x8000 : y));
			wr(m, dst + 8 * i + 6, 2, (uint32_t) (x > 0x7FFF ? 0x7FFF : x < -0x8000 ? -0x8000 : x));
		}
		break;
	case 0x03:
		for (uint32_t i = 0; i < count; i++) {
			int16_t const y = (int16_t) rd(m, src + 8 * i + 4, 2), x = (int16_t) rd(m, src + 8 * i + 6, 2);
			wr(m, dst + 8 * i, 4, rd(m, src + 8 * i, 4));
			wr(m, dst + 8 * i + 4, 2, placed(m, y, 0xFFFFE84Au, CANVAS_H));
			wr(m, dst + 8 * i + 6, 2, placed(m, x, 0xFFFFE848u, CANVAS_W));
		}
		break;
	case 0x07: // directions turned by the nine-number matrix: z, y and x as 1.15, ready for the light's registers
		for (uint32_t i = 0; i < count; i++) {
			int32_t n[3];
			unpack(rd(m, src + 4 * i, 4), false, n);
			for (unsigned k = 0; k < 3; k++) {
				int64_t v = turned(m, n, 2 - k) >> 2;
				v = v > 0x7FFF ? 0x7FFF : v < -0x8000 ? -0x8000 : v;
				wr(m, dst + 6 * i + 2 * k, 2, (uint32_t) v);
			}
		}
		break;
	case 0x0B: // the lit triangles' colours, by their corners' light
		for (uint32_t i = 0; i < count; i++) {
			for (unsigned n = 0; n < 3; n++) {
				uint32_t const l = rd(m, src + rd(m, list + 16 * i + 2 + 2 * n, 2), 1);
				uint32_t const c = rd(m, list + 16 * i + 8 + 2 * n, 2);
				uint32_t out = c & 0x8000;
				for (unsigned s = 0; s < 15; s += 5) {
					out |= (c >> s & 31) * l / 31 << s;
				}
				wr(m, list + 16 * i + 8 + 2 * n, 2, out);
			}
		}
		break;
	case 0x0C:
		projectPoints(m, src, dst, count);
		break;
	case 0x0D:
		placeTriangles(m, src, list, count);
		break;
	case 0x0E: // a light for each textured triangle, in its first colour's top five bits
		for (uint32_t i = 0; i < count; i++) {
			uint32_t const at = list + 16 * i + 9;
			wr(m, at, 1, (rd(m, at, 1) & 0x83) | (uint32_t) light(m, rd(m, src + 4 * i, 4)) << 2);
		}
		break;
	case 0x0F:
		for (uint32_t i = 0; i < count; i++) {
			wr(m, dst + i, 1, light(m, rd(m, src + 4 * i, 4)));
		}
		break;
	case 0x10:
		matrixProduct(m, src, dst);
		break;
	case 0x11: {
		uint32_t const root = squareRoot(io32(m, 0xFFFFE800u));
		m->s.io[0x804] = (uint8_t) root;
		m->s.io[0x805] = (uint8_t) (root >> 8);
		break;
	}
	default:
		if (m->debug) {
			fprintf(stderr, "maths command %02X, count %u\n", command, count);
		}
	}
	if (command & 0x80) {
		irqRaise(m, IRQ_MATHS);
	}
}

// ---- The I/O registers ----

static uint8_t ioRead(struct X2* m, uint32_t a) {
	switch (a) {
	// Bits 0 and 2 while the DMA runs, bit 1 while its interrupt waits to be acknowledged
	case 0xFFFFE010u: return (uint8_t) ((m->s.dmaAt ? 5 : 0) | (m->s.active >> IRQ_DMA & 1 ? 2 : 0));
	// The batteries, always full: bit 2 is whether they give more than the level set in bits 0 and 1
	case 0xFFFFEC48u:
		return (m->s.io[0xC48] & 3) | 4;
	case 0xFFFFE208u: case 0xFFFFE209u: case 0xFFFFE20Au: case 0xFFFFE20Bu: {
		uint32_t const out = outputs(m);
		uint32_t const v = (inputs(m) & ~out) | (io32(m, 0xFFFFE208u) & out);
		return (uint8_t) (v >> 8 * (a & 3));
	}
	// How far into its period a timer is
	case 0xFFFFE214u: case 0xFFFFE215u: case 0xFFFFE216u: case 0xFFFFE217u:
	case 0xFFFFE21Cu: case 0xFFFFE21Du: case 0xFFFFE21Eu: case 0xFFFFE21Fu: {
		unsigned const t = a >> 3 & 1;
		uint64_t const left = m->s.timerAt[t] > m->s.clock ? m->s.timerAt[t] - m->s.clock : 0;
		uint32_t const period = io32(m, 0xFFFFE210u + 8 * t);
		return m->s.timerAt[t] && left < period ? (uint8_t) ((period - (uint32_t) left) >> 8 * (a & 3)) : 0;
	}
	case 0xFFFFE238u: return 0;
	// The capture's place comes back to where it began
	case 0xFFFFE24Au: case 0xFFFFE24Bu: return m->s.io[a - 0xFFFFE000u - 6];
	case 0xFFFFEA0Bu: return 0; // the sound takes a command at once
	case 0xFFFFEA10u: case 0xFFFFEA11u: case 0xFFFFEA12u: case 0xFFFFEA13u: {
		uint8_t playing = 0;
		soundNow(m);
		for (unsigned i = 0; i < 8; i++) {
			playing |= (uint8_t) (m->s.voice[(a & 3) * 8 + i].on << i);
		}
		return playing;
	}
	case 0xFFFFE859u: return m->s.io[0x859] & ~0x20; // the maths unit is never busy: it's done at once
	case 0xFFFFE239u: return 2; // ready to send, nothing received
	// The display's control: bit 8 turns the triangles' list on and bit 9 the sprites', which the
	// programs test before sending each. Bit 6 is the board's: set for a 50 Hz television
	case 0xFFFFE60Au: return (uint8_t) ((m->s.io[0x60A] & ~0x40) | (x2Rate(m) == 50 ? 0x40 : 0));
	case 0xFFFFE630u: case 0xFFFFE632u: return 0x10;
	case 0xFFFFE631u: case 0xFFFFE633u: return 0x02;
	case 0xFFFFFC00u: {
		for (unsigned l = 0; l < 13; l++) {
			if (m->s.active >> l & 1) {
				// A timer with its control's bit 3 needs no acknowledging: being read is enough
				for (unsigned t = 0; t < 2; t++) {
					if (l == timerLevel[t] && (m->s.io[0x220 + t] & 8)) {
						m->s.active &= (uint16_t) ~(1u << l);
					}
				}
				return (uint8_t) l;
			}
		}
		return 0xFF;
	}
	case 0xFFFFFC01u: case 0xFFFFFC02u: case 0xFFFFFC03u: return 0;
	case 0xFFFFFC08u: return (uint8_t) m->s.nmi;
	case 0xFFFFFC09u: return (uint8_t) (m->s.nmi >> 8);
	case 0xFFFFFC0Au: return (uint8_t) m->s.enable;
	case 0xFFFFFC0Bu: return (uint8_t) (m->s.enable >> 8);
	}
	return m->s.io[a & 0x1FFF];
}

static inline bool touches(uint32_t a, unsigned size, uint32_t reg) {
	return reg >= a && reg < a + size;
}

static void dma(struct X2* m, uint8_t control) {
	if (control != 3 && control != 7) {
		return;
	}
	uint32_t src = io32(m, 0xFFFFE000u);
	uint32_t const dst = io16(m, 0xFFFFE004u), count = io16(m, 0xFFFFE008u);
	if (control == 7) {
		src |= 0x40000000u;
	}
	for (uint32_t i = 0; i < count; i++) {
		wr8(m, dst + i, rd8(m, src + i));
	}
	m->s.dmaAt = m->s.clock + (count ? count : 1);
}

static void timerWritten(struct X2* m, unsigned t) {
	struct X2State* const s = &m->s;
	uint8_t const c = s->io[0x220 + t];
	uint32_t const period = io32(m, 0xFFFFE210u + 8 * t);
	if (c & 2) {
		s->active &= (uint16_t) ~(1u << timerLevel[t]);
	}
	if (!(c & 1) || !period) {
		s->timerAt[t] = 0;
	} else if (!s->timerAt[t] || (c & 2)) {
		s->timerAt[t] = s->clock + period;
	}
}

static void timersRun(struct X2* m) {
	struct X2State* const s = &m->s;
	for (unsigned t = 0; t < 2; t++) {
		if (s->timerAt[t] && s->clock >= s->timerAt[t]) {
			uint32_t const period = io32(m, 0xFFFFE210u + 8 * t);
			s->timerAt[t] = period ? s->timerAt[t] + period : 0;
			if (s->io[0x220 + t] & 4) {
				irqRaise(m, timerLevel[t]);
			}
		}
	}
}

// When the next timer or DMA is due, or the frame's end
static uint64_t nextEvent(const struct X2State* s, uint64_t end) {
	uint64_t at = end;
	uint64_t const due[] = { s->dmaAt, s->sensorAt, s->timerAt[0], s->timerAt[1], s->gripAt, s->bikeAt, s->drawAt };
	for (unsigned i = 0; i < sizeof due / sizeof *due; i++) {
		at = due[i] && due[i] < at ? due[i] : at;
	}
	return at;
}

// ---- Sound ----

// A voice's 64 bytes are 16 words with their top halves in use
enum {
	V_START_HIGH = 2, V_START = 6, V_LOOP_HIGH = 14, V_LOOP = 18, V_PITCH = 22, V_FLAGS = 27, V_ENV_HIGH = 30,
	V_ENV = 34, V_LEFT = 50, V_RIGHT = 51, V_RELEASE = 54,
	ENV_RATE = 480, // steps a second. Inferred: EA02's time base is 15360 Hz on both boards, and a 32nd of it
	                // makes the envelopes' lengths those of instruments
};

static uint8_t* voiceTable(struct X2* m, unsigned v) {
	return m->s.cram + 0x10000 + 64 * v;
}

static uint32_t half(const uint8_t* p) {
	return (uint32_t) (p[0] | p[1] << 8);
}

// An envelope is pairs of steps and change; a pair with no steps ends it, and the level stays
static void envelopePair(struct X2* m, struct X2Voice* o) {
	const uint8_t* const p = m->rom + (o->env & (X2_ROM_SIZE - 4));
	o->left = (uint16_t) half(p);
	o->change = (int16_t) half(p + 2);
	if (o->left) {
		o->env += 4;
	}
}

static void voiceStart(struct X2* m, unsigned v) {
	const uint8_t* const t = voiceTable(m, v);
	struct X2Voice* const o = &m->s.voice[v];
	*o = (struct X2Voice) { .at = half(t + V_START_HIGH) << 16 | half(t + V_START),
	                        .env = half(t + V_ENV_HIGH) << 16 | half(t + V_ENV), .on = true };
	envelopePair(m, o);
}

static void envelopeSteps(struct X2* m) {
	for (unsigned v = 0; v < 32; v++) {
		struct X2Voice* const o = &m->s.voice[v];
		if (!o->on) {
			continue;
		}
		const uint8_t* const t = voiceTable(m, v);
		if (t[V_FLAGS] & 1) { // let go: the level falls to this many 256ths each step
			o->level = (uint16_t) ((uint32_t) o->level * t[V_RELEASE] >> 8);
			o->on = o->level >= 0x40;
		} else if (o->left) {
			int32_t const level = o->level + o->change;
			o->level = (uint16_t) (level < 0 ? 0 : level > 0xFFFF ? 0xFFFF : level);
			if (!--o->left) {
				envelopePair(m, o);
			}
		}
	}
}

// One voice into a stretch of the frame. Every tick of the mixer moves the address by the pitch's 65536ths;
// a sample ends at 0x80, and goes on at its loop's address if it has one
static void voiceMix(struct X2* m, unsigned v, const uint8_t* ticks, int32_t (*mix)[2], unsigned count) {
	const uint8_t* const t = voiceTable(m, v);
	struct X2Voice* const o = &m->s.voice[v];
	uint32_t const pitch = half(t + V_PITCH), loop = half(t + V_LOOP_HIGH) << 16 | half(t + V_LOOP);
	int32_t const left = t[V_LEFT], right = t[V_RIGHT], level = o->level;
	uint32_t part = o->part, at = o->at & (X2_ROM_SIZE - 1);
	int32_t now = (int8_t) m->rom[at];
	for (unsigned i = 0; i < count; i++) {
		int32_t sum = 0;
		for (unsigned k = 0; k < ticks[i]; k++) {
			if (now == -128) {
				at = loop & (X2_ROM_SIZE - 1);
				now = (int8_t) m->rom[at];
				if (!loop || now == -128) {
					o->on = false;
					return;
				}
			}
			sum += now;
			part += pitch;
			if (part >> 16) {
				part &= 0xFFFF;
				at = (at + 1) & (X2_ROM_SIZE - 1);
				now = (int8_t) m->rom[at];
			}
		}
		if (ticks[i]) {
			int32_t const one = (sum * 16 / ticks[i]) * level >> 16;
			mix[i][0] += one * left;
			mix[i][1] += one * right;
		}
	}
	o->part = (uint16_t) part;
	o->at = at;
}

// Makes the frame's sound up to now
static void soundUpTo(struct X2* m, uint32_t frames) {
	struct X2State* const s = &m->s;
	uint32_t const ticksRate = X2_CLOCK / ((s->io[0xA05] + 1u) * (s->io[0xA00] + 1u));
	while (m->soundDone < frames) {
		unsigned count = X2_SOUND_RATE / ENV_RATE - s->envRest;
		count = count > frames - m->soundDone ? frames - m->soundDone : count;
		int32_t mix[X2_SOUND_RATE / ENV_RATE][2] = {{0}};
		uint8_t ticks[X2_SOUND_RATE / ENV_RATE];
		for (unsigned i = 0; i < count; i++) {
			s->soundRest += ticksRate;
			uint32_t const n = s->soundRest / X2_SOUND_RATE;
			s->soundRest %= X2_SOUND_RATE;
			ticks[i] = (uint8_t) (n > 16 ? 16 : n);
		}
		for (unsigned v = 0; v < 32; v++) {
			if (s->voice[v].on) {
				voiceMix(m, v, ticks, mix, count);
			}
		}
		int16_t* const out = m->sound + 2 * m->soundDone;
		for (unsigned i = 0; i < 2 * count; i++) {
			// The programs' own volume in EA04, then room for several voices at once
			int32_t const sum = mix[i / 2][i & 1] / 16 * s->io[0xA04] / 128;
			out[i] = (int16_t) (sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
		}
		m->soundDone += count;
		s->envRest = (uint8_t) (s->envRest + count);
		if (s->envRest == X2_SOUND_RATE / ENV_RATE) {
			s->envRest = 0;
			envelopeSteps(m);
		}
	}
}

static void soundNow(struct X2* m) {
	if (m->sound) {
		uint64_t const at = (m->s.clock - m->soundFrom) * m->soundFrames / (X2_CLOCK / x2Rate(m));
		soundUpTo(m, at < m->soundFrames ? (uint32_t) at : m->soundFrames);
	}
}

// EA0A: 40 and a voice starts it, 80 stops it, C0 gives it EA18's pitch, EA1B's flags and EA1C's volumes
static void soundCommand(struct X2* m, uint8_t command) {
	unsigned const v = command & 31;
	soundNow(m);
	switch (command & 0xE0) {
	case 0x40:
		voiceStart(m, v);
		break;
	case 0x80:
		m->s.voice[v].on = false;
		break;
	case 0xC0: {
		uint8_t* const t = voiceTable(m, v);
		memcpy(t + V_PITCH, m->s.io + 0xA18, 2);
		memcpy(t + V_FLAGS - 1, m->s.io + 0xA1A, 2);
		memcpy(t + V_LEFT, m->s.io + 0xA1C, 2);
		break;
	}
	}
}

static void ioWritten(struct X2* m, uint32_t a, unsigned size, uint32_t v) {
	struct X2State* const s = &m->s;
	if (touches(a, size, 0xFFFFE00Cu)) {
		dma(m, s->io[0x00C]);
	}
	if (touches(a, size, 0xFFFFE010u) && s->io[0x010] == 2) {
		s->active &= (uint16_t) ~(1u << IRQ_DMA);
	}
	for (unsigned t = 0; t < 2; t++) {
		if (touches(a, size, 0xFFFFE220u + t)) {
			timerWritten(m, t);
		}
	}
	if (a < 0xFFFFE20Cu && a + size > 0xFFFFE200u) {
		pioLines(m);
	}
	// The receiver's edge is acknowledged at E26A; epo_ssk2 only turns the edge round
	if ((touches(a, size, 0xFFFFE26Au) && (s->io[0x26A] & 12)) || touches(a, size, 0xFFFFE269u)) {
		s->active &= (uint16_t) ~(1u << IRQ_EDGE);
	}
	if (touches(a, size, 0xFFFFE238u) && m->debug) {
		uint8_t const c = s->io[0x238];
		if (c && c != '\r') {
			fputc(c, stderr);
		}
	}
	if (touches(a, size, 0xFFFFE241u)) {
		s->sensorAt = s->io[0x241] & 2 ? s->clock + SENSOR_TIME : 0;
		if (!(s->io[0x241] & 2)) {
			s->active &= (uint16_t) ~(1u << IRQ_SENSOR);
		}
	}
	if (touches(a, size, 0xFFFFE234u)) {
		s->active &= (uint16_t) ~(1u << IRQ_SENSOR);
	}
	if (touches(a, size, 0xFFFFEA0Au)) {
		soundCommand(m, s->io[0xA0A]);
	}
	if (touches(a, size, 0xFFFFE858u)) {
		maths(m, s->io[0x858]);
	}
	if (touches(a, size, 0xFFFFE859u) && (s->io[0x859] & 0x10)) {
		s->active &= (uint16_t) ~(1u << IRQ_MATHS);
		s->io[0x859] = 0;
	}
	if (touches(a, size, 0xFFFFE408u)) {
		listStarted(m, 1);
	}
	if (touches(a, size, 0xFFFFE414u)) {
		listStarted(m, 2);
	}
	if (touches(a, size, 0xFFFFFC04u) || touches(a, size, 0xFFFFFC05u)) {
		s->active &= (uint16_t) ~io16(m, 0xFFFFFC04u);
	}
	if (touches(a, size, 0xFFFFFC08u) || touches(a, size, 0xFFFFFC09u)) {
		s->nmi = io16(m, 0xFFFFFC08u) & 0x1FFF;
	}
	if (touches(a, size, 0xFFFFFC0Au) || touches(a, size, 0xFFFFFC0Bu)) {
		// Levels being turned off drop what they had pending
		s->enable = io16(m, 0xFFFFFC0Au) & 0x1FFF;
		s->active &= s->enable | s->nmi;
	}
	(void) v;
}

// ---- The CPU ----

static inline void setNZ(struct X2Cpu* c, uint32_t r, uint32_t cv) {
	c->hr[4] = (c->hr[4] & ~0xFu) | (r ? 0 : F_Z) | (r >> 31 ? F_N : 0) | cv;
}

static uint32_t add(struct X2Cpu* c, uint32_t a, uint32_t b) {
	uint32_t const r = a + b;
	setNZ(c, r, (r < a ? F_C : 0) | ((~(a ^ b) & (a ^ r)) >> 31 ? F_V : 0));
	return r;
}

static uint32_t addCarry(struct X2Cpu* c, uint32_t a, uint32_t b) {
	uint64_t const wide = (uint64_t) a + b + (c->hr[4] & F_C ? 1 : 0);
	uint32_t const r = (uint32_t) wide;
	setNZ(c, r, (wide >> 32 ? F_C : 0) | ((~(a ^ b) & (a ^ r)) >> 31 ? F_V : 0));
	return r;
}

static uint32_t sub(struct X2Cpu* c, uint32_t a, uint32_t b) {
	uint32_t const r = a - b;
	setNZ(c, r, (a < b ? F_C : 0) | (((a ^ b) & (a ^ r)) >> 31 ? F_V : 0));
	return r;
}

static uint32_t subBorrow(struct X2Cpu* c, uint32_t a, uint32_t b) {
	uint64_t const take = (uint64_t) b + (c->hr[4] & F_C ? 1 : 0);
	uint32_t const r = (uint32_t) (a - take);
	setNZ(c, r, (a < take ? F_C : 0) | (((a ^ b) & (a ^ r)) >> 31 ? F_V : 0));
	return r;
}

static uint32_t logic(struct X2Cpu* c, uint32_t r) {
	setNZ(c, r, 0);
	return r;
}

static uint32_t lsl(struct X2Cpu* c, uint32_t v, uint32_t n) {
	uint32_t r, cf = 0;
	if (!n) {
		r = v;
	} else if (n < 32) {
		r = v << n;
		cf = v >> (32 - n) & 1;
	} else {
		r = 0;
		cf = n == 32 ? (v & 1) : 0;
	}
	setNZ(c, r, cf ? F_C : 0);
	return r;
}

static uint32_t lsr(struct X2Cpu* c, uint32_t v, uint32_t n) {
	uint32_t r, cf = 0;
	if (!n) {
		r = v;
	} else if (n < 32) {
		r = v >> n;
		cf = v >> (n - 1) & 1;
	} else {
		r = 0;
		cf = n == 32 ? v >> 31 : 0;
	}
	setNZ(c, r, cf ? F_C : 0);
	return r;
}

static uint32_t asr(struct X2Cpu* c, uint32_t v, uint32_t n) {
	if (!n) {
		setNZ(c, v, 0);
		return v;
	}
	if (n < 32) {
		uint32_t const r = (uint32_t) ((int32_t) v >> n);
		setNZ(c, r, (v >> (n - 1) & 1) ? F_C : 0);
		return r;
	}
	if (v >> 31) {
		c->hr[4] = (c->hr[4] & ~0xFu) | F_C;
		return 0xFFFFFFFFu;
	}
	c->hr[4] = (c->hr[4] & ~0xFu) | F_Z;
	return 0;
}

static bool condition(uint32_t f, unsigned cc) {
	bool const z = f & F_Z, n = f & F_N, cy = f & F_C, v = f & F_V;
	bool r;
	switch (cc & 7) {
	case 0: r = v; break;
	case 1: r = cy; break;
	case 2: r = z; break;
	case 3: r = cy || z; break;
	case 4: r = n; break;
	case 5: r = true; break;
	case 6: r = n != v; break;
	default: r = z || n != v; break;
	}
	return cc & 8 ? !r : r;
}

// A load or store: kind is the opcode's low four bits less the register's bit
static void memory(struct X2* m, unsigned kind, unsigned ra, uint32_t a) {
	uint32_t* const r = m->s.cpu.r;
	switch (kind) {
	case 0x0: r[ra] = sext(rd(m, a, 1), 8); break;
	case 0x2: r[ra] = rd(m, a, 1); break;
	case 0x4: r[ra] = sext(rd(m, a, 2), 16); break;
	case 0x6: r[ra] = rd(m, a, 2); break;
	case 0x8: r[ra] = rd(m, a, 4); break;
	case 0xA: wr(m, a, 1, r[ra] & 0xFF); break;
	case 0xC: wr(m, a, 2, r[ra] & 0xFFFF); break;
	default: wr(m, a, 4, r[ra]); break;
	}
}

static void interrupt(struct X2* m, uint32_t back) {
	struct X2Cpu* const c = &m->s.cpu;
	c->ilr = back;
	c->iflags = (uint8_t) c->hr[4];
	c->hr[4] &= ~(uint32_t) F_I;
	c->wait = false;
	c->eiDelay = 0;
	c->pc = 0x40000010u;
}

// Runs one instruction; gives its cycles, one a byte
static unsigned step(struct X2* m) {
	struct X2Cpu* const c = &m->s.cpu;
	uint32_t* const r = c->r;
	uint32_t const pc = c->pc;
	uint8_t const op = fetch8(m, pc);
	unsigned const len = op < 0x20 ? 4 : op < 0x60 ? 3 : op < 0xE0 ? 2 : 1;
	uint32_t w = (uint32_t) op << 24;
	for (unsigned i = 1; i < len; i++) {
		w |= (uint32_t) fetch8(m, pc + i) << (24 - 8 * i);
	}
	uint32_t const next = pc + len;
	c->pc = next;
	unsigned const ra = w >> 22 & 7, rb = w >> 19 & 7, rc = w >> 16 & 7;
	uint32_t const k19 = sext(w & 0x7FFFF, 19);
	uint32_t const k14 = sext(w >> 8 & 0x3FFF, 14), k11 = sext(w >> 8 & 0x7FF, 11);
	uint32_t const k6 = sext(w >> 16 & 0x3F, 6), u6 = w >> 16 & 0x3F;
	switch (op & 0xFE) {
	// Four bytes
	case 0x00: r[ra] = add(c, r[rb], k19); break;
	case 0x02: r[ra] = (w & 0x3FFFFF) << 10; break;
	case 0x04: r[ra] = sub(c, r[rb], k19); break;
	case 0x06: r[ra] = k19; break;
	case 0x08:
		if (op & 1) {
			r[7] = next;
		}
		c->pc = (pc & 0xFF000000u) | (w & 0xFFFFFF);
		break;
	case 0x0A: r[ra] = logic(c, r[rb] & k19); break;
	case 0x0C: r[ra] = logic(c, r[rb] | k19); break;
	case 0x0E: r[ra] = logic(c, r[rb] ^ k19); break;
	case 0x10: case 0x12: case 0x14: case 0x16: case 0x18: case 0x1A: case 0x1C: case 0x1E:
		memory(m, op & 0xE, ra, r[rb] + k19);
		break;
	// Three bytes
	case 0x20: r[ra] = add(c, r[rb], k11); break;
	case 0x22: r[ra] = (w >> 8 & 0x3FFF) << 18; break;
	case 0x24: r[ra] = sub(c, r[rb], k11); break;
	case 0x26: sub(c, r[ra], k11); break;
	case 0x28:
		if (op & 1) {
			r[7] = next;
		}
		c->pc = pc + sext(w >> 8 & 0xFFFF, 16);
		break;
	case 0x2A: r[ra] = logic(c, r[rb] & k11); break;
	case 0x2C: r[ra] = logic(c, r[rb] | k11); break;
	case 0x2E: r[ra] = logic(c, r[rb] ^ k11); break;
	case 0x30: case 0x32: case 0x34: case 0x36: case 0x38: case 0x3A: case 0x3C: case 0x3E:
		memory(m, op & 0xE, ra, r[6] + k14);
		break;
	case 0x40: case 0x42: case 0x44: case 0x46: case 0x48: case 0x4A: case 0x4C: case 0x4E:
		memory(m, op & 0xE, ra, r[rb] + k11);
		break;
	case 0x50: case 0x52: case 0x54: case 0x56: case 0x58: case 0x5A: case 0x5C: case 0x5E:
		memory(m, op & 0xE, ra, k14);
		break;
	// Two bytes
	case 0x60: r[ra] = add(c, r[ra], k6); break;
	case 0x62: r[ra] = k6; break;
	case 0x64: r[ra] = sub(c, r[ra], k6); break;
	case 0x66: sub(c, r[ra], k6); break;
	case 0x6A: r[ra] = asr(c, r[rb], rc); break;
	case 0x6C: r[ra] = lsr(c, r[rb], rc); break;
	case 0x6E: r[ra] = lsl(c, r[rb], rc); break;
	case 0x70: case 0x72: case 0x74: case 0x76: case 0x78: case 0x7A: case 0x7C: case 0x7E:
		memory(m, op & 0xE, ra, r[6] + k6);
		break;
	case 0x80: r[ra] = add(c, r[rb], r[rc]); break;
	case 0x82: r[ra] = addCarry(c, r[rb], r[rc]); break;
	case 0x84: r[ra] = sub(c, r[rb], r[rc]); break;
	case 0x86: r[ra] = subBorrow(c, r[rb], r[rc]); break;
	case 0x88:
		if (!(op & 1)) {
			c->pc = r[rb];
		}
		break;
	case 0x8A: r[ra] = logic(c, r[rb] & r[rc]); break;
	case 0x8C: r[ra] = logic(c, r[rb] | r[rc]); break;
	case 0x8E: r[ra] = logic(c, r[rb] ^ r[rc]); break;
	case 0x90: case 0x92: case 0x94: case 0x96: case 0x98: case 0x9A: case 0x9C: case 0x9E:
		memory(m, op & 0xE, ra, r[rb] + sext(rc, 3));
		break;
	case 0xA0: r[ra] = ~r[rb]; break;
	case 0xA2: r[ra] = r[rb]; break;
	case 0xA4: r[ra] = 0 - r[rb]; break;
	case 0xA6: sub(c, r[ra], r[rb]); break;
	case 0xA8:
		if (!(op & 1)) {
			uint32_t const to = r[rb];
			r[7] = next;
			c->pc = to;
		}
		break;
	case 0xAA: r[ra] = asr(c, r[rb], r[rc]); break;
	case 0xAC: r[ra] = lsr(c, r[rb], r[rc]); break;
	case 0xAE: r[ra] = lsl(c, r[rb], r[rc]); break;
	case 0xB0: case 0xB2: c->hr[0] = r[ra] * r[rb]; break;
	case 0xB6: {
		uint64_t const p = (uint64_t) r[ra] * r[rb];
		c->hr[0] = (uint32_t) p;
		c->hr[1] = (uint32_t) (p >> 32);
		break;
	}
	case 0xB4: {
		int64_t const p = (int64_t) (int32_t) r[ra] * (int32_t) r[rb];
		c->hr[0] = (uint32_t) p;
		c->hr[1] = (uint32_t) ((uint64_t) p >> 32);
		break;
	}
	case 0xBC:
		if (r[rb]) {
			int32_t const x = (int32_t) r[ra], y = (int32_t) r[rb];
			if (x == INT32_MIN && y == -1) {
				c->hr[2] = 0x80000000u;
				c->hr[3] = 0;
			} else {
				c->hr[2] = (uint32_t) (x / y);
				c->hr[3] = (uint32_t) (x % y);
			}
		}
		break;
	case 0xBE:
		if (r[rb]) {
			c->hr[2] = r[ra] / r[rb];
			c->hr[3] = r[ra] % r[rb];
		}
		break;
	// It sets the flags: the sets' angle code branches on a remainder it has just fetched
	case 0xC8: r[ra] = logic(c, c->hr[u6]); break;
	case 0xCA: c->hr[u6] = r[ra]; break;
	case 0xD0: case 0xD2: case 0xD4: case 0xD6: case 0xD8: case 0xDA: case 0xDC: case 0xDE:
		if (condition(c->hr[4], op & 15)) {
			c->pc = pc + sext(w >> 16 & 0xFF, 8);
		}
		break;
	// One byte
	case 0xE0:
		if (op & 1) {
			c->hr[4] = c->iflags; // rti
			c->pc = c->ilr;
		} else {
			c->pc = r[7];
		}
		break;
	case 0xF0: case 0xF2: case 0xF4: case 0xF6: {
		// The even opcode of each pair clears the flag and the odd one sets it. F0 and F6 are proven by routines that
		// return a yes or no in the flag; nothing seen says which of N and V the other two are
		static const uint32_t flag[4] = { F_C, F_V, F_N, F_Z };
		uint32_t const f = flag[(op >> 1) & 3];
		c->hr[4] = (op & 1) ? c->hr[4] | f : c->hr[4] & ~f;
		break;
	}
	case 0xF8:
		if (op & 1) {
			c->hr[4] |= F_I;
			c->eiDelay = 2;
		} else {
			c->hr[4] &= ~(uint32_t) F_I;
		}
		break;
	case 0xFE:
		if (!(op & 1)) {
			c->wait = true;
			c->pc = pc; // it stays here until an interrupt
		}
		break;
	default: break; // the undefined ones fetch their bytes and do nothing
	}
	return len;
}

// ---- The machine ----

bool x2Init(struct X2* m, const uint8_t* rom, uint32_t size, uint32_t name, uint32_t portsName) {
	memset(m, 0, sizeof *m);
	m->rom = calloc(1, X2_ROM_SIZE);
	if (!m->rom) {
		return false;
	}
	memcpy(m->rom, rom, size < X2_ROM_SIZE ? size : X2_ROM_SIZE);
	if (portsName == plugNameCrc("naruto", 6)) {
		m->board = 1;
		m->sdaPin = 21;
		m->sclPin = 20;
	} else if (portsName == plugNameCrc("domyos", 6)) {
		m->board = 2;
		m->mat = name == plugNameCrc("domfitad", 8);
		m->sdaPin = 16;
		m->sclPin = 17;
	}
	for (unsigned i = 0; i < sizeof setKeys / sizeof *setKeys; i++) {
		if (name == plugNameCrc(setKeys[i].set, strlen(setKeys[i].set))) {
			m->keys = &setKeys[i];
			if (setKeys[i].eeprom) {
				m->board = 3;
				m->sdaPin = 16;
				m->sclPin = 17;
			}
		}
	}
	m->debug = getenv("XAVIX2_DEBUG") != NULL;
	memset(m->s.eeprom.data, 0xFF, sizeof m->s.eeprom.data);
	memset(m->s.eeprom64.data, 0xFF, sizeof m->s.eeprom64.data);
	x2Reset(m);
	return true;
}

void x2Free(struct X2* m) {
	free(m->rom);
	m->rom = NULL;
}

void x2Reset(struct X2* m) {
	struct X2State* const s = &m->s;
	uint8_t eeprom[I2CMEM_MAX], eeprom64[I2CMEM64_MAX];
	memcpy(eeprom, s->eeprom.data, sizeof eeprom);
	memcpy(eeprom64, s->eeprom64.data, sizeof eeprom64);
	i2cMemReset(&s->eeprom, 1024);
	memcpy(s->eeprom.data, eeprom, sizeof eeprom);
	i2cMem64Reset(&s->eeprom64, 8192);
	memcpy(s->eeprom64.data, eeprom64, sizeof eeprom64);
	// The DMA's registers, the pending levels and the background colour clear; the CPU starts at the ROM
	memset(s->io, 0, 0x14);
	s->io[0x60E] = s->io[0x60F] = 0;
	memset(s->voice, 0, sizeof s->voice);
	s->active = 0;
	s->sensorAt = s->gripAt = s->bikeAt = s->drawAt = 0;
	s->bikeLines = 31;
	s->bikePhase = BIKE_IDLE;
	s->gripLine = 1;
	s->handX = s->handY = 32 * 256;
	s->handShown = s->swing = s->push = 0;
	s->dmaAt = s->timerAt[0] = s->timerAt[1] = 0;
	s->cpu.pc = 0x40000000u;
	s->cpu.hr[4] = 0;
	s->cpu.wait = false;
	s->cpu.eiDelay = 0;
	clearCanvas(m);
}

// The fitness cartridges are European
unsigned x2Rate(const struct X2* m) {
	return m->board == 2 ? 50 : 60;
}

void x2Buttons(struct X2* m, uint16_t buttons, const int16_t stick[2]) {
	m->buttons = buttons;
	m->stick[0] = stick[0];
	m->stick[1] = stick[1];
	m->letter = m->keys && m->keys->letters ? letterHeld(m) : 0;
}

bool x2Letters(const struct X2* m) {
	return m->keys && m->keys->letters;
}

size_t x2RunFrame(struct X2* m, uint32_t* picture, int16_t* sound, size_t max) {
	struct X2State* const s = &m->s;
	struct X2Cpu* const c = &s->cpu;
	// 98 MHz over the frames in a second, the remainder carried in parts of one
	uint32_t const total = X2_CLOCK + s->frameRest, rate = x2Rate(m);
	uint64_t const end = s->clock + total / rate;
	s->frameRest = total % rate;
	if (x2Hands(m)) {
		handsRun(m);
	}
	if (m->board == 2 && !m->mat) { // R pedals at 90 turns a minute, L at 60, both at 120: 3000 pictures a minute
		uint16_t const held = m->buttons & (PLUG_L | PLUG_R);
		s->crank += (uint16_t) ((held == (PLUG_L | PLUG_R) ? 120 : held & PLUG_R ? 90 : held ? 60 : 0) * 65536 / 3000);
	}
	if (m->keys && m->keys->grip && !s->gripAt) {
		s->gripStep = 0;
		s->gripAt = s->clock + GRIP_CELL; // once a picture: how often a real one repeats isn't known
	}
	m->sound = sound;
	m->soundDone = 0;
	m->soundFrames = X2_SOUND_RATE / rate < max ? X2_SOUND_RATE / rate : (uint32_t) max;
	m->soundFrom = s->clock;
	while (s->clock < end) {
		if (s->dmaAt && s->clock >= s->dmaAt) {
			s->dmaAt = 0;
			if (s->io[0x00C] & 4) {
				irqRaise(m, IRQ_DMA); // 7 asks for the interrupt, 3 doesn't
			}
		}
		if (s->sensorAt && s->clock >= s->sensorAt) {
			sensorDone(m);
		}
		if (s->drawAt && s->clock >= s->drawAt) {
			s->drawAt = 0;
			drawLists(m, m->lists);
			m->lists = 0;
		}
		if (s->bikeAt && s->clock >= s->bikeAt) {
			s->bikeAt = 0;
			if (s->io[0x268] & 4) {
				irqRaise(m, IRQ_EDGE);
			}
		}
		if (s->gripAt && s->clock >= s->gripAt) {
			gripRun(m);
		}
		timersRun(m);
		if (c->wait) {
			if (irqLine(m)) {
				interrupt(m, c->pc + 1);
				continue;
			}
			// Asleep until something is due
			s->clock = nextEvent(s, end);
			continue;
		}
		if (c->eiDelay) {
			c->eiDelay--;
		}
		if (!c->eiDelay && irqLine(m) && (c->hr[4] & F_I)) {
			interrupt(m, c->pc);
		}
		s->clock += step(m);
	}
	if (m->lists) {
		drawLists(m, m->lists);
		m->lists = 0;
		m->s.drawAt = 0;
	}
	// The vblank: show what was painted, clear the canvas to the background and tell the program
	struct View const v = view(m);
	m->width = (unsigned) v.w;
	m->height = (unsigned) v.h;
	memcpy(picture, m->screen, m->width * m->height * sizeof *picture);
	clearCanvas(m);
	irqRaise(m, IRQ_VBLANK);
	soundUpTo(m, m->soundFrames);
	m->sound = NULL;
	return m->soundFrames;
}

void x2Loaded(struct X2* m) {
	i2cMemLoaded(&m->s.eeprom);
	i2cMem64Loaded(&m->s.eeprom64);
	m->lists = 0;
	clearCanvas(m);
}

uint8_t* x2Eeprom(struct X2* m, size_t* size) {
	if (m->board == 1 || m->board == 3) {
		*size = 1024;
		return m->s.eeprom.data;
	}
	if (m->board == 2) {
		*size = 8192;
		return m->s.eeprom64.data;
	}
	*size = 0;
	return NULL;
}
