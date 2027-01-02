/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "vt1682.h"
#include "../plug.h"

#include <stdlib.h>
#include <string.h>

// The VT1682, from docs/notes/vt1682.md: its two 6502s on the shared core, the main one's banked ROM
// windows and registers, the sound one's timers and DACs, DMA, the ALUs, and each board's inputs.

enum { IN_NONE, IN_MUX, IN_SERIAL, IN_UIOA, IN_UIOB };

// The boards, by MAME's machine configurations
static const char* const boardNames[] = {
	"intech_interact", "intech_interact_bank", "vt1682_exsport", "vt1682_exsportp", "vt1682_wow",
	"vt1682_dance", "gm235upc", "vt1682_24c02", "vt1682_unk1682", "vt1682_lxts3", "anpncpc", "mx10",
};

// A direct port's eight bits, each the button that pulls it low
struct Layout {
	const char* ports;
	uint16_t bit[8];
};

#define A_ 0x10
#define B_ 0x20
#define X_ 0x40
#define Y_ 0x80
#define UP 0x01
#define DN 0x02
#define LT 0x04
#define RT 0x08
#define ST 0x400
#define SE 0x800

static const struct Layout layouts[] = {
	{ "110dance", { A_, B_, X_, ST, UP, DN, LT, RT } },
	{ "lxts3", { A_, B_, X_, ST, UP, DN, LT, RT } },
	{ "icb", { 0, 0, B_, A_, UP, DN, LT, RT } },
	{ "njp60in1", { UP, DN, LT, RT, X_, ST, A_, B_ } },
	{ "anpncpc", { 0 } },
	{ "mx10", { RT, LT, DN, UP, 0, X_ | SE, B_, A_ } },
	// The serial pads send the same eight
	{ "exsprt48", { A_, B_, X_, ST, UP, DN, LT, RT } },
	{ "dance555", { A_, B_, X_, ST, UP, DN, LT, RT } },
};

static void board(struct Vt1682* m, uint32_t machine, uint32_t init) {
	const char* name = "";
	for (size_t n = 0; n < sizeof boardNames / sizeof *boardNames; n++) {
		if (plugNameCrc(boardNames[n], strlen(boardNames[n])) == machine) {
			name = boardNames[n];
		}
	}
	bool const intec = !strncmp(name, "intech", 6);
	bool const sports = !strncmp(name, "vt1682_exsport", 14) || !strcmp(name, "vt1682_wow");
	m->pal = !strcmp(name, "vt1682_exsportp") || !strcmp(name, "vt1682_wow") || !strcmp(name, "vt1682_dance") ||
	         !strcmp(name, "gm235upc") || !strcmp(name, "vt1682_unk1682");
	m->swap = intec || !strncmp(name, "vt1682_exsport", 14) ? 1 : !strcmp(name, "vt1682_wow") ? 2 : 0;
	m->mono = !sports;
	m->inputs = intec ? IN_MUX : sports ? IN_SERIAL : !strcmp(name, "mx10") ? IN_UIOB : IN_UIOA;
	m->bankBoard = !strcmp(name, "intech_interact_bank") ? 1 : !strcmp(name, "mx10") ? 2 : 0;
	m->boardRamOn = !strcmp(name, "gm235upc");
	m->link = !strcmp(name, "gm235upc");
	m->eeprom = !strcmp(name, "vt1682_24c02") ? 256 : !strcmp(name, "anpncpc") ? I2CMEM64_MAX : 0;
	m->eepromSda = 2;
	m->eepromScl = m->eeprom > I2CMEM_MAX ? 1 : 3;
	m->scpuStack = !strcmp(name, "anpncpc") ? 0xF3 : !strcmp(name, "mx10") ? 0xE7 : -1;
	m->scpuP = !strcmp(name, "mx10") ? 0x06 : -1;
	double const crystal = m->pal ? 26601712.0 : 21477272.0;
	m->soundClock = crystal;
	// The odd-swap board keeps the NTSC main clock on its PAL screen, as MAME has it
	m->mainClock = !strcmp(name, "vt1682_wow") ? 21477272.0 / 4 : m->pal ? crystal / 5 : crystal / 4;
	m->lines = m->pal ? 312 : 262;
	static const char* const plain[] = { "unk1682_init", "njp60in1_init", "pgs268_init", "mx10_init" };
	for (size_t n = 0; n < sizeof plain / sizeof *plain; n++) {
		if (plugNameCrc(plain[n], strlen(plain[n])) == init) {
			m->ignorePalDepth = true;
		}
	}
}

static const struct Layout* layoutFor(uint32_t portsName) {
	for (size_t n = 0; n < sizeof layouts / sizeof *layouts; n++) {
		if (plugNameCrc(layouts[n].ports, strlen(layouts[n].ports)) == portsName) {
			return &layouts[n];
		}
	}
	return &layouts[1];
}

static uint8_t layoutRead(const uint16_t* bits, uint16_t held) {
	uint8_t v = 0xFF;
	for (unsigned b = 0; b < 8; b++) {
		if (bits[b] & held) {
			v &= (uint8_t) ~(1 << b);
		}
	}
	return v;
}

// ---- The external bus

uint8_t vtExtRead(struct Vt1682* m, uint32_t address) {
	address &= 0x1FFFFFF;
	if (m->boardRamOn && address >= 0x1000000 && address < 0x1020000) {
		return m->s.boardRam[address - 0x1000000];
	}
	if (m->flash && address - VT_FLASH_AT < VT_FLASH) {
		return m->flash[address - VT_FLASH_AT];
	}
	uint32_t at = address;
	if (m->bankBoard == 1) {
		at += ((uint32_t) m->s.extBank * 0x2000000) & (m->romSize - 1);
	} else if (m->bankBoard == 2) {
		at += (uint32_t) m->s.extBank * 0x2000000;
	}
	return at < m->romSize ? m->rom[at] : 0;
}

// An SST39VF3201, in words, each written low byte first. Its commands' addresses are 0x5555 and 0x2AAA; it erases 4 KB
// sectors (0x30) or 64 KB blocks (0x50), and is always done by the next read
static void flashWrite(struct Vt1682* m, uint32_t address, uint8_t high) {
	struct VtState* const s = &m->s;
	uint8_t const low = s->flashByte;
	uint32_t const word = address >> 1 & 0x7FFF, at = (address & ~1u) - VT_FLASH_AT;
	unsigned const step = s->flashStep;
	s->flashStep = 0;
	if (s->flashCommand == 0xA0) {
		if (at < VT_FLASH) {
			m->flash[at] &= low;
			m->flash[at + 1] &= high;
		}
		s->flashCommand = 0;
	} else if (!step && word == 0x5555 && low == 0xAA) {
		s->flashStep = 1;
	} else if (step == 1 && word == 0x2AAA && low == 0x55) {
		s->flashStep = 2;
	} else if (step == 2 && s->flashCommand == 0x80 && (low == 0x30 || low == 0x50)) {
		uint32_t const size = low == 0x30 ? 0x1000 : 0x10000;
		if (at < VT_FLASH) {
			memset(m->flash + (at & ~(size - 1)), 0xFF, size);
		}
		s->flashCommand = 0;
	} else {
		s->flashCommand = step == 2 && word == 0x5555 && (low == 0xA0 || low == 0x80) ? low : 0;
	}
}

static void extWrite(struct Vt1682* m, uint32_t address, uint8_t v) {
	address &= 0x1FFFFFF;
	if (m->flash && address < 0x400000) {
		if (address & 1) {
			flashWrite(m, address, v);
		} else {
			m->s.flashByte = v;
		}
		return;
	}
	if (m->boardRamOn && address >= 0x1000000 && address < 0x1020000) {
		m->s.boardRam[address - 0x1000000] = v;
	}
}

// The ROM address a CPU address from 0x4000 up reaches, through the bank registers
static uint32_t translate(struct Vt1682* m, uint16_t a) {
	const uint8_t* const pb = m->s.pb;
	bool const comr6 = m->s.sys[0x05] & 0x40, pq2 = m->s.sys[0x0B] & 0x40;
	unsigned const select = m->s.sys[0x0B] & 7;
	uint8_t tp, hi;
	switch (a >> 13) {
	case 2: tp = pb[4]; hi = pb[10]; break;
	case 3: tp = pb[5]; hi = pb[11]; break;
	case 4:
	case 6:
		if (comr6 == ((a >> 13) == 4)) {
			if (pq2) {
				tp = pb[2]; hi = pb[8];
			} else {
				tp = 0xFE; hi = pb[9];
			}
		} else {
			tp = pb[0]; hi = pb[6];
		}
		break;
	case 5: tp = pb[1]; hi = pb[7]; break;
	default: tp = 0xFF; hi = pb[9]; break;
	}
	if (a >= 0x8000 && (m->s.sys[0x1C] & 0x20)) {
		hi = pb[9];
	}
	uint8_t page;
	if (select == 7) {
		page = tp;
	} else if (select == 6) {
		page = pb[3];
	} else {
		uint8_t const mask = (uint8_t) (0xFF << (6 - select));
		page = (uint8_t) ((pb[3] & mask) | (tp & ~mask));
	}
	return (uint32_t) (hi & 15) << 21 | (uint32_t) page << 13 | (a & 0x1FFF);
}

// ---- Video ports

static void spramWrite(struct Vt1682* m, uint8_t v) {
	uint16_t a = m->s.spramAddress & 0x7FF;
	m->s.spram[a] = v;
	a++;
	if ((a & 7) >= 6) {
		a = (uint16_t) ((a + 8) & ~7);
	}
	m->s.spramAddress = a & 0x7FF;
}

static void vramWrite(struct Vt1682* m, uint8_t v) {
	uint16_t a = m->s.vramAddress;
	if (a < 0x2000) {
		m->s.vram[a] = v;
	}
	if ((m->s.video[0] & 4) && (a & 1)) {
		a = (uint16_t) ((a + 0x40) & ~1);
	} else {
		a++;
	}
	m->s.vramAddress = a;
}

// ---- Timers

static void timerStart(struct VtTimer* t) {
	t->count = t->preload;
	t->sub = 0;
}

// n of the timer's clock ticks: whether it ran out
static bool timerTick(struct VtTimer* t, uint32_t n) {
	if (!(t->control & 1)) {
		return false;
	}
	uint32_t c = t->count + n;
	bool fired = false;
	while (c >= 0x10000) {
		c = c - 0x10000 + t->preload;
		fired = true;
	}
	t->count = (uint16_t) c;
	return fired && (t->control & 2);
}

// ---- ALU

static void aluWrite(uint8_t* r, unsigned n, uint8_t v) {
	r[n] = v;
	if (n == 5) {
		uint32_t const p = (uint32_t) (r[4] | r[5] << 8) * (uint32_t) (r[0] | r[1] << 8);
		r[0] = (uint8_t) p;
		r[1] = (uint8_t) (p >> 8);
		r[2] = (uint8_t) (p >> 16);
		r[3] = (uint8_t) (p >> 24);
		r[4] = r[0];
		r[5] = r[1];
	} else if (n == 7) {
		uint32_t const dividend = (uint32_t) r[0] | (uint32_t) r[1] << 8 | (uint32_t) r[2] << 16 | (uint32_t) r[3] << 24;
		uint16_t const divisor = (uint16_t) (r[6] | r[7] << 8);
		if (divisor) {
			uint32_t const q = dividend / divisor;
			uint16_t rem = (uint16_t) (dividend - divisor * (q & ~1u));
			rem = (uint16_t) (rem >> 1 | (rem & 1) << 15);
			r[0] = (uint8_t) q;
			r[1] = (uint8_t) (q >> 8);
			r[2] = (uint8_t) (q >> 16);
			r[3] = (uint8_t) (q >> 24);
			r[4] = (uint8_t) rem;
			r[5] = (uint8_t) (rem >> 8);
		}
	}
}

// ---- Inputs

static uint8_t muxGroup(struct Vt1682* m) {
	uint16_t const h = m->buttons;
	switch (m->s.padPos) {
	case 1: return (uint8_t) (0xF & ~((h & RT ? 1 : 0) | (h & LT ? 2 : 0) | (h & DN ? 4 : 0) | (h & UP ? 8 : 0)));
	case 2: return (uint8_t) (0xF & ~((h & ST ? 1 : 0) | (h & (SE | X_) ? 2 : 0) | (h & B_ ? 4 : 0) | (h & A_ ? 8 : 0)));
	case 3: return 0xF;
	case 4: return (uint8_t) (0xF & ~(h & Y_ ? 8 : 0));
	default: return 0;
	}
}

static uint32_t muxWindow(const struct Vt1682* m) {
	return (uint32_t) (m->mainClock / 10000); // 100 microseconds
}

static void gpioWrite(struct Vt1682* m, unsigned port, uint8_t v) {
	uint8_t const old = m->s.ioOut[port];
	m->s.ioOut[port] = v & 15;
	if (m->inputs == IN_MUX && port == 1 && ((old ^ v) & 1)) {
		uint64_t const now = m->s.cycles;
		if (now < m->s.padChange + muxWindow(m)) {
			m->s.padPos++;
			m->s.padChange = now;
		} else if (!(v & 1)) {
			m->s.padPos = 0;
			m->s.padChange = now;
		}
	}
}

static uint8_t gpioRead(struct Vt1682* m, unsigned port) {
	if (m->s.sys[0x0D] >> (port * 2) & 1) {
		return m->s.ioOut[port];
	}
	if (m->inputs == IN_MUX) {
		if (port == 0) {
			return muxGroup(m);
		}
		if (port == 2) {
			return m->s.cycles >= m->s.padChange + muxWindow(m) ? 1 : 0;
		}
	}
	return 0;
}

static uint8_t iofRead(struct Vt1682* m) {
	uint8_t const outputs = m->s.sys[0x1E] & 15;
	uint8_t v = (uint8_t) ((m->s.iofOut & outputs) | (~outputs & 15));
	if (m->eeprom) {
		bool const sdaMaster = !(outputs >> m->eepromSda & 1) || (m->s.iofOut >> m->eepromSda & 1);
		v = (uint8_t) ((v & ~(1 << m->eepromSda)) | ((sdaMaster && (m->eeprom > I2CMEM_MAX ? m->s.eeprom64.out : m->s.eeprom.out)) << m->eepromSda));
		v |= (uint8_t) (1 << m->eepromScl);
	}
	return v;
}

static void iofLines(struct Vt1682* m) {
	if (!m->eeprom) {
		return;
	}
	uint8_t const outputs = m->s.sys[0x1E] & 15;
	bool const sda = !(outputs >> m->eepromSda & 1) || (m->s.iofOut >> m->eepromSda & 1);
	bool const scl = !(outputs >> m->eepromScl & 1) || (m->s.iofOut >> m->eepromScl & 1);
	if (m->eeprom > I2CMEM_MAX) {
		// The chip holds the line low through its acknowledgement, where the program lets go of it and takes
		// it back with the clock high
		i2cMem64Lines(&m->s.eeprom64, scl, sda && m->s.eeprom64.out);
	} else {
		i2cMemLines(&m->s.eeprom, scl, sda);
	}
}

// The unit with a second controller has its keys in four rows, picked by port F's lines low, of eight on port A and
// three on port B: by PlugKey, 1 + 11 * the row + the line, 0 for none; then by button
static uint8_t const unitKeys[PLUG_KEYS] = {
	24, 39, 37, 26, 14, 27, 28, 29, 19, 30, 31, 32, 41, // A to M
	40, 20, 21, 12, 15, 25, 16, 18, 38, 13, 36, 17, 35, // N to Z
	[PLUG_KEY_PERIOD] = 42, [PLUG_KEY_SPACE] = 34, [PLUG_KEY_SHIFT] = 23, [PLUG_KEY_ERASE] = 44, [PLUG_KEY_ENTER] = 43,
	[PLUG_KEY_HOME] = 5, [PLUG_KEY_MODE] = 33, [PLUG_KEY_SMALL] = 22,
};
static uint8_t const unitButtons[12] = { 1, 3, 2, 4, 9, 10, 7, 8, 6, 11, 43, 5 };

static uint8_t unitKeysRead(const struct Vt1682* m, unsigned line, unsigned lines) {
	uint8_t v = 0xFF;
	for (unsigned i = 0; i < PLUG_KEYS + 12; i++) {
		bool const held = i < PLUG_KEYS ? m->typed >> i & 1 : m->buttons >> (i - PLUG_KEYS) & 1;
		unsigned const key = i < PLUG_KEYS ? unitKeys[i] : unitButtons[i - PLUG_KEYS];
		if (held && key && !(m->s.iofOut >> (key - 1) / 11 & 1) && (key - 1) % 11 - line < lines) {
			v &= (uint8_t) ~(1u << ((key - 1) % 11 - line));
		}
	}
	return v;
}

static uint8_t uioARead(struct Vt1682* m) {
	if (m->link) {
		return unitKeysRead(m, 0, 8);
	}
	if (m->inputs == IN_UIOA) {
		return layoutRead(m->layout, m->buttons);
	}
	return 0xFF;
}

// ---- The main CPU's bus

static void soundRelease(struct Vt1682* m);
static void dmaStart(struct Vt1682* m);

static uint8_t mainRead(struct Vt1682* m, uint16_t a);

// A keyboard toy's key chip on the SPI lines: three 8-bit ports, 0x4C to 0x4E reading one and 0xC0 to 0xCA, each with a
// value after, setting them up. The keys join port 0's eight lines to nine, port 1's and port 2's bit 0; the program
// drives one side and reads the other, then turns that round. Two switches are on port 2's bits 3 and 4, low when on.
// Each key's place by PlugKey: 1 + port 0's line + 8 * the other's, counted from port 2's; 0 for none.
static uint8_t const toyKeys[PLUG_KEYS] = {
	0x44, 0x25, 0x35, 0x34, 0x33, 0x2C, 0x24, 0x1C, 0x0B, 0x14, 0x0C, 0x04, 0x15, // A to M
	0x1D, 0x03, 0x2E, 0x43, 0x2B, 0x3C, 0x23, 0x13, 0x2D, 0x3B, 0x3D, 0x1B, 0x45, // N to Z
	0x46, 0x42, 0x3A, 0x32, 0x2A, 0x22, 0x1A, 0x12, 0x0A, 0x02,                   // 0 to 9
	[PLUG_KEY_COMMA] = 0x0D, [PLUG_KEY_PERIOD] = 0x05, [PLUG_KEY_SHIFT] = 0x47,
	[PLUG_KEY_SPACE] = 0x20, [PLUG_KEY_ERASE] = 0x18, [PLUG_KEY_ENTER] = 0x48,
};

// Its arrows and its Enter key, from the pad's buttons
static uint8_t const toyButtons[][2] = {
	{ PLUG_UP, 0x0F }, { PLUG_DOWN, 0x17 }, { PLUG_LEFT, 0x1F }, { PLUG_RIGHT, 0x27 },
};
enum { TOY_ENTER = 0x48 };

static void keyHeld(uint8_t key, uint8_t* rows, unsigned* across) {
	*rows |= (uint8_t) (1u << (key - 1) % 8);
	*across |= 1u << (key - 1) / 8;
}

static void keyChipSent(struct Vt1682* m, uint8_t v) {
	if (m->eeprom <= I2CMEM_MAX) {
		return;
	}
	if (m->s.keyRegister) {
		m->s.keyRegister = 0;
	} else if (v >= 0xC0) {
		m->s.keyRegister = v;
	} else if (v >= 0x4C && v <= 0x4E) {
		uint8_t rows = 0;
		unsigned across = 0;
		for (unsigned i = 0; i < PLUG_KEYS; i++) {
			if ((m->typed >> i & 1) && toyKeys[i]) {
				keyHeld(toyKeys[i], &rows, &across);
			}
		}
		for (unsigned i = 0; i < sizeof toyButtons / sizeof *toyButtons; i++) {
			if (m->buttons & toyButtons[i][0]) {
				keyHeld(toyButtons[i][1], &rows, &across);
			}
		}
		if (m->buttons & PLUG_START) {
			keyHeld(TOY_ENTER, &rows, &across);
		}
		m->s.keyAnswer = v == 0x4C ? (uint8_t) ~rows : v == 0x4D ? (uint8_t) (across >> 1) : (uint8_t) (0x1E | (across & 1));
	}
}

static uint8_t regRead(struct Vt1682* m, uint16_t a) {
	if (a < 0x2034) {
		unsigned const r = a & 0xFF;
		switch (r) {
		case 0x01: return (uint8_t) ((m->s.line >= 240 ? 0x80 : 0));
		case 0x02: return m->s.spramAddress & 7;
		case 0x03: return (uint8_t) (m->s.spramAddress >> 3);
		case 0x04: return m->s.spram[m->s.spramAddress & 0x7FF];
		case 0x05: return (uint8_t) m->s.vramAddress;
		case 0x06: return (uint8_t) (m->s.vramAddress >> 8);
		case 0x07: return m->s.vramAddress < 0x2000 ? m->s.vram[m->s.vramAddress] : 0;
		default: return m->s.video[r];
		}
	}
	if (a < 0x2100 || a >= 0x2150) {
		return 0;
	}
	unsigned const r = a & 0xFF;
	switch (r) {
	case 0x00: return m->s.pb[9];
	case 0x07: case 0x08: case 0x09: case 0x0A: return m->s.pb[r - 7];
	case 0x0C: return m->s.pb[8];
	case 0x0E: return (uint8_t) (gpioRead(m, 0) | gpioRead(m, 1) << 4);
	case 0x0F: return (uint8_t) (gpioRead(m, 2) | gpioRead(m, 3) << 4);
	case 0x10: return m->s.pb[4];
	case 0x11: return m->s.pb[5];
	case 0x12: return m->s.pb[6];
	case 0x13: return m->s.pb[7];
	case 0x17: return m->s.keyAnswer;
	case 0x18: return (uint8_t) ((m->s.pb[10] & 15) | m->s.pb[11] << 4);
	case 0x1D: return 0;
	case 0x1E: return m->eeprom > I2CMEM_MAX ? 0xFF : 0; // the ADC: the keyboard toys' batteries, full; nothing is wired to it elsewhere
	case 0x27: return 0; // DMA is never busy
	case 0x29: return uioARead(m);
	case 0x2A:
		m->s.serialPos++;
		return m->s.uioADir;
	case 0x2C:
		m->s.random ^= m->s.random << 13;
		m->s.random ^= m->s.random >> 17;
		m->s.random ^= m->s.random << 5;
		return (uint8_t) m->s.random;
	case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: return m->s.alu[0][r - 0x30];
	case 0x49:
		if (m->link) {
			return unitKeysRead(m, 8, 3);
		}
		if (m->inputs == IN_SERIAL || m->inputs == IN_MUX) { // (one of the boards has both)
			uint8_t const pos = m->s.serialPos;
			uint8_t const p1 = pos < 8 ? m->s.serialLatch[0] >> pos & 1 : 1;
			uint8_t const p2 = pos < 8 ? m->s.serialLatch[1] >> pos & 1 : 1;
			return (uint8_t) (p1 << 1 | p2 << 3);
		}
		if (m->inputs == IN_UIOB) {
			return layoutRead(m->layout, m->buttons) | 0x10;
		}
		return 0xFF;
	case 0x4A: return m->s.uioBDir;
	case 0x4D: return (uint8_t) ((m->s.ioeOut & 15) | iofRead(m) << 4);
	default: return m->s.sys[r];
	}
}

static void regWrite(struct Vt1682* m, uint16_t a, uint8_t v) {
	if (a < 0x2034) {
		unsigned const r = a & 0xFF;
		m->s.video[r] = v;
		switch (r) {
		case 0x02: m->s.spramAddress = (uint16_t) ((m->s.spramAddress & ~7) | (v & 7)); break;
		case 0x03: m->s.spramAddress = (uint16_t) ((m->s.spramAddress & 7) | v << 3); break;
		case 0x04: spramWrite(m, v); break;
		case 0x05: m->s.vramAddress = (uint16_t) ((m->s.vramAddress & 0xFF00) | v); break;
		case 0x06: m->s.vramAddress = (uint16_t) ((m->s.vramAddress & 0xFF) | v << 8); break;
		case 0x07: vramWrite(m, v); break;
		}
		return;
	}
	if (a < 0x2100 || a >= 0x2150) {
		return;
	}
	unsigned const r = a & 0xFF;
	uint8_t const old = m->s.sys[r];
	m->s.sys[r] = v;
	switch (r) {
	case 0x00: m->s.pb[9] = v & 15; break;
	case 0x01: m->s.timer.preload = (uint16_t) ((m->s.timer.preload & 0xFF00) | v); break;
	case 0x04:
		m->s.timer.preload = (uint16_t) ((m->s.timer.preload & 0xFF) | v << 8);
		if (m->s.timer.control & 1) {
			timerStart(&m->s.timer);
		}
		break;
	case 0x02:
		m->s.timer.control = v & 3;
		if (v & 1) {
			timerStart(&m->s.timer);
		}
		break;
	case 0x03: m->s.timerIrq = false; break;
	case 0x06:
		if (v & 0x20) {
			if (m->s.scpuReset) {
				soundRelease(m);
			}
		} else {
			m->s.scpuReset = true;
		}
		break;
	case 0x07: case 0x08: case 0x09: case 0x0A: m->s.pb[r - 7] = v; break;
	case 0x0C: m->s.pb[8] = v & 15; break;
	case 0x0E: gpioWrite(m, 0, v & 15); gpioWrite(m, 1, v >> 4); break;
	case 0x0F: gpioWrite(m, 2, v & 15); gpioWrite(m, 3, v >> 4); break;
	case 0x10: m->s.pb[6] = v & 15; break;
	case 0x11: m->s.pb[7] = v & 15; break;
	case 0x12: m->s.pb[4] = v; break;
	case 0x13: m->s.pb[5] = v; break;
	case 0x17: keyChipSent(m, v); break;
	case 0x18: m->s.pb[10] = v & 15; m->s.pb[11] = v >> 4; break;
	case 0x1E: iofLines(m); break;
	case 0x27: dmaStart(m); break;
	case 0x29:
		m->s.uioA = v;
		if (m->bankBoard == 1) {
			m->s.extBank |= v & 3;
		}
		break;
	case 0x2A: m->s.uioADir = v; break;
	case 0x2C: m->s.random = v ? v : 1; break;
	case 0x2E: m->s.soundToMainIrq = false; break;
	case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
		aluWrite(m->s.alu[0], r - 0x30, v);
		break;
	case 0x49:
		if ((m->inputs == IN_SERIAL || m->inputs == IN_MUX) && (old & 1) && !(v & 1)) {
			m->s.serialPos = 0;
			uint8_t const p1 = layoutRead(layouts[7].bit, m->buttons);
			m->s.serialLatch[0] = p1;
			m->s.serialLatch[1] = 0xFF;
		}
		if (m->bankBoard == 2 && (m->s.uioBDir & 0x10)) {
			m->s.extBank = v >> 4 & 1;
		}
		m->s.uioB = v;
		break;
	case 0x4A: m->s.uioBDir = v; break;
	case 0x4D:
		m->s.ioeOut = v & 15;
		m->s.iofOut = v >> 4;
		iofLines(m);
		break;
	}
	if (r == 0x49) {
		m->s.sys[r] = v; // its last write is what the falling edge is seen against
	}
}

static uint8_t mainRead(struct Vt1682* m, uint16_t a) {
	if (a < 0x1000) {
		return m->s.ram[a];
	}
	if (a < 0x2000) {
		return m->s.shared[a & 0xFFF];
	}
	if (a < 0x3000) {
		return regRead(m, a);
	}
	if (a < 0x4000) {
		return 0; // the internal ROM, which nobody has read out
	}
	return vtExtRead(m, translate(m, a));
}

static void mainWrite(struct Vt1682* m, uint16_t a, uint8_t v) {
	if (a < 0x1000) {
		m->s.ram[a] = v;
	} else if (a < 0x2000) {
		m->s.shared[a & 0xFFF] = v;
		// A new sound program's vectors hold its CPU in reset until it is let go again (MAME's
		// reading of one board, which loads a program without resetting it)
		if (a >= 0x1FF4) {
			m->s.scpuReset = true;
		}
	} else if (a < 0x3000) {
		regWrite(m, a, v);
	} else if (a >= 0x8000) {
		extWrite(m, translate(m, a), v);
	}
}

static uint8_t unscramble(const struct Vt1682* m, uint8_t v) {
	if (m->swap == 1) {
		return (uint8_t) ((v & 0x7B) | (v >> 5 & 4) | (v << 5 & 0x80));
	}
	if (m->swap == 2) {
		return (uint8_t) ((v & 0x9F) | (v >> 1 & 0x20) | (v << 1 & 0x40));
	}
	return v;
}

static inline uint8_t mainCpuRead(struct Vt1682* m, uint16_t a) {
	m->s.cycles++;
	if (m->irqEntry && a >= 0xFFFE) {
		// The chip gives each IRQ source its own vector
		if (a == 0xFFFE) {
			m->s.vectorSource = m->s.timerIrq ? 0xF8 : m->s.soundToMainIrq ? 0xF6 : 0xFE;
		}
		a = (uint16_t) (0xFF00 | m->s.vectorSource | (a & 1));
	}
	uint8_t const v = mainRead(m, a);
	if (m->opFetch) {
		m->opFetch = false;
		return unscramble(m, v);
	}
	return v;
}

static inline void mainCpuWrite(struct Vt1682* m, uint16_t a, uint8_t v) {
	m->s.cycles++;
	m->opFetch = false;
	mainWrite(m, a, v);
}

#define M6502_BUS struct Vt1682
#define M6502_RD(m, a) mainCpuRead(m, a)
#define M6502_WR(m, a, v) mainCpuWrite(m, a, v)
#define M6502_NAME(x) vtMain##x
#include "../../arqulators/cpu/m6502/m6502.inc"
#undef M6502_NAME
#undef M6502_RD
#undef M6502_WR

// ---- DMA

static void dmaStart(struct Vt1682* m) {
	uint8_t* const sys = m->s.sys;
	unsigned length = sys[0x27] ? sys[0x27] * 2u : 512u;
	uint16_t src = (uint16_t) (sys[0x24] | sys[0x25] << 8), dst = (uint16_t) (sys[0x22] | sys[0x23] << 8);
	bool const srcExt = src & 0x8000, dstExt = dst & 0x8000;
	src &= 0x7FFF;
	dst &= 0x7FFF;
	uint32_t const bank = (uint32_t) (sys[0x26] | (sys[0x28] & 3) << 8);
	bool const port = !dstExt && (dst == 0x2004 || dst == 0x2007);
	if ((src & 1) || ((dst & 1) && !port) || dstExt) {
		return;
	}
	while (length--) {
		uint8_t const v = srcExt ? vtExtRead(m, bank << 15 | src) : mainRead(m, src);
		mainWrite(m, dst, v);
		src = (src + 1) & 0x7FFF;
		if (!port) {
			dst = (dst + 1) & 0x7FFF;
		}
	}
	sys[0x24] = (uint8_t) src;
	sys[0x25] = (uint8_t) ((src >> 8) | (srcExt ? 0x80 : 0));
	sys[0x22] = (uint8_t) dst;
	sys[0x23] = (uint8_t) (dst >> 8);
}

// ---- The sound CPU's bus

// The keyboard toys' mouse, on the sound CPU's ports: two phases across on port A's bits 0 and 1 and two down on 2
// and 3, both of a pair low at rest, and a round of the four steps for each notch it moves. Which of a pair rises
// first is the way it goes. The program looks at them about 16,000 times a second.
static uint8_t mousePhases(const struct Vt1682* m) {
	unsigned const step = (unsigned) ((double) (m->s.scycles - m->mouseStart) * 4000 / m->soundClock);
	uint8_t v = 0;
	for (unsigned i = 0; i < 2; i++) {
		int const notches = (i ? m->aim[i] : -m->aim[i]) / 4096;
		if (step < (unsigned) abs(notches) * 4) {
			unsigned const at = notches > 0 ? step & 3 : (4 - (step & 3)) & 3;
			v |= (uint8_t) ((at ^ at >> 1) << i * 2);
		}
	}
	return v;
}

// A second controller beside the sound CPU, with the clock and a computer's cable, whose program isn't dumped. Port
// 0x2140's bits 0, 2 and 6 are the console's lines (sending, a byte's strobe, a packet's end) and 1, 3 and 7 the
// controller's, with the bytes on 0x2144. A packet is a command or its answer, its bytes and their sum.
enum { LINK_SENDING = 0x01, LINK_ANSWERING = 0x02, LINK_STROBE = 0x04, LINK_READY = 0x08, LINK_END = 0x40, LINK_DONE = 0x80 };

static void linkAnswer(struct VtState* s) {
	// By command: the answer and how many bytes it has
	static uint8_t const answers[10][2] = {
		[1] = { 0x81, 8 }, [2] = { 0x88, 0 }, [4] = { 0x83, 1 }, [5] = { 0x84, 0 }, [6] = { 0x88, 0 },
		[7] = { 0x88, 0 }, [8] = { 0x8A, 8 }, [9] = { 0x89, 4 },
	};
	uint8_t const asked = s->linkPacket[0];
	if (asked == 2 && s->linkCount == 10) {
		memcpy(s->linkClock, &s->linkPacket[1], sizeof s->linkClock);
	}
	s->linkCount = 0;
	if (asked >= 10 || !answers[asked][0]) {
		return;
	}
	unsigned const bytes = answers[asked][1];
	memset(s->linkPacket, 0, sizeof s->linkPacket);
	s->linkPacket[0] = answers[asked][0];
	if (asked == 1) {
		memcpy(&s->linkPacket[1], s->linkClock, sizeof s->linkClock);
	}
	uint8_t sum = 0;
	for (unsigned i = 0; i <= bytes; i++) {
		sum = (uint8_t) (sum + s->linkPacket[i]);
	}
	s->linkPacket[bytes + 1] = sum;
	s->linkCount = (uint8_t) (bytes + 2);
	s->linkLines = LINK_ANSWERING | LINK_READY;
}

static void linkWrite(struct Vt1682* m, uint8_t v) {
	struct VtState* const s = &m->s;
	uint8_t const rose = (uint8_t) (v & ~s->linkOut), fell = (uint8_t) (s->linkOut & ~v);
	s->linkOut = v;
	bool const answering = s->linkLines & LINK_ANSWERING;
	if (rose & LINK_SENDING) {
		s->linkCount = s->linkAt = 0;
		s->linkLines = 0;
	}
	if (rose & LINK_STROBE) {
		if (answering) {
			s->linkLines &= (uint8_t) ~LINK_READY;
		} else {
			if (s->linkCount < sizeof s->linkPacket) {
				s->linkPacket[s->linkCount] = s->linkByte;
			}
			s->linkCount++;
			s->linkLines |= LINK_READY;
		}
	}
	if (fell & LINK_STROBE) {
		if (!answering) {
			s->linkLines &= (uint8_t) ~LINK_READY;
		} else if (++s->linkAt < s->linkCount) {
			s->linkLines |= LINK_READY;
		} else {
			s->linkLines = 0; // the console says so when it has checked it
		}
	}
	if ((fell & LINK_SENDING) && s->linkCount) {
		s->linkLines = LINK_DONE;
	}
	bool const answered = s->linkAt; // an answer has gone, whose end the console starts
	if (rose & LINK_END) {
		s->linkLines = answered ? LINK_DONE : 0;
	}
	if (fell & LINK_END) {
		s->linkLines = 0;
		if (!answered && s->linkCount) {
			linkAnswer(s);
		}
		s->linkAt = 0;
	}
}

static uint8_t soundRead(struct Vt1682* m, uint16_t a) {
	if (m->link && a == 0x2140) {
		return m->s.linkLines;
	}
	if (m->link && a == 0x2144) {
		return m->s.linkPacket[m->s.linkAt & 15];
	}
	if (m->eeprom > I2CMEM_MAX && a == 0x2140) {
		return mousePhases(m);
	}
	if (m->eeprom > I2CMEM_MAX && a == 0x2144) { // the mouse's two buttons, low when pressed
		return (uint8_t) (0xFF & ~((m->buttons & PLUG_A ? 1 : 0) | (m->buttons & PLUG_B ? 2 : 0)));
	}
	if (a < 0x2000 || a >= 0xF000) {
		return m->s.shared[a & 0xFFF];
	}
	if (a >= 0x2130 && a < 0x2136) {
		return m->s.alu[1][a - 0x2130];
	}
	if (a >= 0x2100 && a < 0x2120) {
		struct VtTimer* const t = a < 0x2110 ? &m->s.timerA : &m->s.timerB;
		switch (a & 15) {
		case 0: return (uint8_t) t->preload;
		case 1: return (uint8_t) (t->preload >> 8);
		case 2: return t->control;
		}
	}
	if (a == 0x2140 || a == 0x2144) {
		return (uint8_t) (m->s.random >> 8);
	}
	return 0;
}

static void soundWrite(struct Vt1682* m, uint16_t a, uint8_t v) {
	if (a < 0x2000 || a >= 0xF000) {
		m->s.shared[a & 0xFFF] = v;
		return;
	}
	if (m->link && a == 0x2140) {
		linkWrite(m, v);
		return;
	}
	if (m->link && a == 0x2144) {
		m->s.linkByte = v;
		return;
	}
	if (a >= 0x2130 && a < 0x2138) {
		aluWrite(m->s.alu[1], a - 0x2130, v);
		return;
	}
	if (a >= 0x2100 && a < 0x2114 && (a & 15) < 4) {
		struct VtTimer* const t = a < 0x2110 ? &m->s.timerA : &m->s.timerB;
		switch (a & 15) {
		case 0: t->preload = (uint16_t) ((t->preload & 0xFF00) | v); break;
		case 1:
			t->preload = (uint16_t) ((t->preload & 0xFF) | v << 8);
			if (t->control & 1) {
				timerStart(t);
			}
			break;
		case 2:
			t->control = v & 3;
			if (v & 1) {
				timerStart(t);
			}
			break;
		case 3:
			if (a < 0x2110) {
				m->s.timerAIrq = false;
			} else {
				m->s.timerBIrq = false;
			}
			break;
		}
		return;
	}
	switch (a) {
	case 0x2118: m->s.sys[0x40] = v; break; // the DACs' low bytes, kept out of the main registers' way
	case 0x2119: m->s.dac[0] = (uint16_t) ((m->s.sys[0x40] | v << 8) >> 4); break;
	case 0x211A: m->s.sys[0x41] = v; break;
	case 0x211B: m->s.dac[1] = (uint16_t) ((m->s.sys[0x41] | v << 8) >> 4); break;
	case 0x211C:
		if (v & 0x10) {
			m->s.soundToMainIrq = true;
		}
		break;
	}
}

static inline uint8_t soundCpuRead(struct Vt1682* m, uint16_t a) {
	m->s.scycles++;
	if (m->sirqEntry && a >= 0xFFFE) {
		if (a == 0xFFFE) {
			m->s.vectorSource = m->s.timerAIrq ? 0xF8 : m->s.timerBIrq ? 0xF6 : 0xFE;
		}
		a = (uint16_t) (0xFF00 | m->s.vectorSource | (a & 1));
	}
	return soundRead(m, a);
}

static inline void soundCpuWrite(struct Vt1682* m, uint16_t a, uint8_t v) {
	m->s.scycles++;
	soundWrite(m, a, v);
}

#define M6502_RD(m, a) soundCpuRead(m, a)
#define M6502_WR(m, a, v) soundCpuWrite(m, a, v)
#define M6502_NAME(x) vtSound##x
#include "../../arqulators/cpu/m6502/m6502.inc"
#undef M6502_NAME
#undef M6502_RD
#undef M6502_WR
#undef M6502_BUS

static void soundRelease(struct Vt1682* m) {
	m->s.scpuReset = false;
	vtSoundReset(m, &m->s.scpu);
	if (m->scpuStack >= 0) {
		m->s.scpu.s = (uint8_t) m->scpuStack;
	}
	if (m->scpuP >= 0) {
		m->s.scpu.p = (uint8_t) m->scpuP;
	}
}

// ---- Running

static void soundEmit(struct Vt1682* m) {
	while (m->s.soundTick <= (double) m->s.scycles) {
		if (m->soundOut && m->soundPos < m->soundMax) {
			int const l = ((int) m->s.dac[0] - 2048) * 8, r = ((int) m->s.dac[1] - 2048) * 8;
			int16_t* const o = m->soundOut + 2 * m->soundPos;
			if (m->mono) {
				o[0] = o[1] = (int16_t) ((l + r) / 2);
			} else {
				o[0] = (int16_t) l;
				o[1] = (int16_t) r;
			}
			m->soundPos++;
		}
		m->s.soundTick += m->soundStep;
	}
}

static void runSound(struct Vt1682* m, uint64_t target) {
	if (m->s.scpuReset) {
		m->s.scycles = target;
		soundEmit(m);
		return;
	}
	while (m->s.scycles < target) {
		uint64_t const before = m->s.scycles;
		m->sirqEntry = m->s.scpu.intPrev;
		vtSoundStep(m, &m->s.scpu);
		m->sirqEntry = false;
		uint32_t const n = (uint32_t) (m->s.scycles - before);
		if (timerTick(&m->s.timerA, n)) {
			m->s.timerAIrq = true;
		}
		if (timerTick(&m->s.timerB, n)) {
			m->s.timerBIrq = true;
		}
		m->s.scpu.irq = (uint8_t) ((m->s.timerAIrq ? 1 : 0) | (m->s.timerBIrq ? 2 : 0));
		soundEmit(m);
	}
}

static void runTo(struct Vt1682* m, uint64_t target) {
	double const ratio = m->soundClock / m->mainClock;
	uint32_t const slow = m->pal ? 15602 : 15746;
	uint32_t const clock = (uint32_t) m->mainClock;
	while (m->s.cycles < target) {
		uint64_t const before = m->s.cycles;
		m->opFetch = true;
		m->irqEntry = m->s.cpu.intPrev;
		vtMainStep(m, &m->s.cpu);
		m->opFetch = m->irqEntry = false;
		uint32_t n = (uint32_t) (m->s.cycles - before);
		if (m->s.sys[0x0B] & 0x80) {
			m->s.timer.sub += n * slow;
			n = m->s.timer.sub / clock;
			m->s.timer.sub %= clock;
		}
		if (n && timerTick(&m->s.timer, n)) {
			m->s.timerIrq = true;
		}
		m->s.cpu.irq = (uint8_t) ((m->s.timerIrq ? 1 : 0) | (m->s.soundToMainIrq ? 2 : 0));
		runSound(m, (uint64_t) ((double) m->s.cycles * ratio));
	}
}

size_t vtRunFrame(struct Vt1682* m, uint32_t* picture, int16_t* sound, size_t max) {
	m->picture = picture;
	m->soundOut = sound;
	m->soundMax = max;
	m->soundPos = 0;
	double const fps = m->pal ? 50.007 : 60.0;
	double const perLine = m->mainClock / fps / m->lines;
	double const start = (double) m->s.cycles;
	m->mouseStart = m->s.scycles;
	for (unsigned line = 0; line < m->lines; line++) {
		m->s.line = line;
		if (line == 240 && (m->s.video[0] & 1)) {
			m->s.cpu.nmi = true;
			if (!m->s.scpuReset) {
				m->s.scpu.nmi = true;
			}
		}
		double const lineStart = start + perLine * line;
		runTo(m, (uint64_t) (lineStart + perLine * 156 / 300));
		if (line < VT_HEIGHT) {
			vtDrawLine(m, line, picture + line * VT_WIDTH);
		}
		runTo(m, (uint64_t) (lineStart + perLine));
	}
	return m->soundPos;
}

void vtButtons(struct Vt1682* m, uint16_t buttons, const int16_t stick[2]) {
	m->buttons = buttons;
	memcpy(m->aim, stick, sizeof m->aim);
}

void vtReset(struct Vt1682* m) {
	struct I2cMem const eeprom = m->s.eeprom;
	struct I2cMem64 const eeprom64 = m->s.eeprom64;
	uint8_t boardRam[sizeof m->s.boardRam];
	memcpy(boardRam, m->s.boardRam, sizeof boardRam);
	memset(&m->s, 0, sizeof m->s);
	static uint8_t const newYear[8] = { 20, 8, 1, 1, 2, 12, 0, 0 };
	memcpy(m->s.linkClock, newYear, sizeof m->s.linkClock);
	m->s.eeprom = eeprom;
	m->s.eeprom64 = eeprom64;
	memcpy(m->s.boardRam, boardRam, sizeof boardRam);
	m->s.pb[0] = 0x3F;
	m->s.scpuReset = true;
	m->s.random = 0x1682;
	m->s.cpu.s = 0xFD;
	vtMainReset(m, &m->s.cpu);
	m->s.soundTick = (double) m->s.scycles;
}

void vtLoaded(struct Vt1682* m) {
	vtMainLoaded(&m->s.cpu);
	vtSoundLoaded(&m->s.scpu);
	i2cMemLoaded(&m->s.eeprom);
	i2cMem64Loaded(&m->s.eeprom64);
	// The next sample is never far from the sound CPU's clock: a crafted state's is brought back to it
	double const ahead = m->s.soundTick - (double) m->s.scycles;
	if (!(ahead > -4 * m->soundStep && ahead < 4 * m->soundStep)) {
		m->s.soundTick = (double) m->s.scycles;
	}
}

bool vtInit(struct Vt1682* m, const uint8_t* rom, uint32_t size, uint32_t machine, uint32_t init,
            uint32_t portsName, const uint8_t* eeprom, uint32_t eepromSize) {
	memset(m, 0, sizeof *m);
	m->layout = layoutFor(portsName)->bit;
	m->romSize = size;
	board(m, machine, init);
	// Boards whose ROM the program sees changed: one crossing two data lines, and MAME's patch past a call
	// into the internal ROM nobody has read out
	bool const mx10 = init == plugNameCrc("mx10_init", 9), unk = init == plugNameCrc("unk1682_init", 12);
	if (mx10 || unk) {
		m->romCopy = malloc(size);
		if (!m->romCopy) {
			return false;
		}
		memcpy(m->romCopy, rom, size);
		if (mx10) {
			for (uint32_t i = 0; i + 1 < size; i += 2) {
				uint16_t const w = (uint16_t) (m->romCopy[i] | m->romCopy[i + 1] << 8);
				uint16_t const x = (uint16_t) ((w & ~0x2004) | (w >> 11 & 4) | (w << 11 & 0x2000));
				m->romCopy[i] = (uint8_t) x;
				m->romCopy[i + 1] = (uint8_t) (x >> 8);
			}
		}
		if (unk && size > 0x7EF45) {
			m->romCopy[0x7EF43] = m->romCopy[0x7EF44] = m->romCopy[0x7EF45] = 0xEA;
		}
		rom = m->romCopy;
	}
	m->rom = rom;
	if (m->link && size >= VT_FLASH_AT + VT_FLASH) {
		m->flash = malloc(VT_FLASH);
		if (!m->flash) {
			return false;
		}
		memcpy(m->flash, rom + VT_FLASH_AT, VT_FLASH);
	}
	m->soundStep = m->soundClock / 48000.0;
	i2cMemReset(&m->s.eeprom, m->eeprom && m->eeprom <= I2CMEM_MAX ? m->eeprom : 256);
	i2cMem64Reset(&m->s.eeprom64, I2CMEM64_MAX);
	memset(m->s.eeprom64.data, 0xFF, sizeof m->s.eeprom64.data);
	memset(m->s.eeprom.data, 0xFF, sizeof m->s.eeprom.data);
	if (m->eeprom > I2CMEM_MAX && eeprom) {
		memcpy(m->s.eeprom64.data, eeprom, eepromSize < I2CMEM64_MAX ? eepromSize : I2CMEM64_MAX);
	} else if (eeprom && eepromSize) {
		memcpy(m->s.eeprom.data, eeprom, eepromSize < I2CMEM_MAX ? eepromSize : I2CMEM_MAX);
	}
	vtReset(m);
	return true;
}

void vtFree(struct Vt1682* m) {
	free(m->romCopy);
	m->romCopy = NULL;
	free(m->flash);
	m->flash = NULL;
}
