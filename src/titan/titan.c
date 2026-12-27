/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "titan.h"
#include "plug.h"
#include "arm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The chip runs at 102 MHz; an ARM7 is taken to do STEPS_LINE instructions in one of the picture's lines, some 63
// million a second
enum { LINES = 262, STEPS_LINE = 4000, STEPS_SLICE = 250, CLOCK = 102000000, TICKS_SLICE = CLOCK / 60 / LINES * STEPS_SLICE / STEPS_LINE };

enum { DECODED = 1 << 16 };

enum { INT_MAIL = 8, INT_TIMER = 15 };

enum { SOUND_RING = 2048 };

static uint32_t get(const uint8_t* p, int size) {
	return size == 4 ? (uint32_t) (p[0] | p[1] << 8 | p[2] << 16) | (uint32_t) p[3] << 24
	     : size == 2 ? (uint32_t) (p[0] | p[1] << 8) : *p;
}

static void put(uint8_t* p, uint32_t v, int size) {
	for (int i = 0; i < size; i++) p[i] = (uint8_t) (v >> (8 * i));
}

static inline uint32_t reg(struct Titan* m, uint32_t a) { return get(m->s.io + (a & 0x1FFFC), 4); }

static inline struct TitanCore* now(struct Titan* m) { return &m->s.core[m->at]; }

static uint32_t waiting(struct Titan* m) { return now(m)->pending & ~get(now(m)->sys + 8, 4) & 0xFFFFF; }

static bool irqLine(struct Titan* m) { return waiting(m) != 0; }

static void tell(struct Titan* m, char const* what, int size, uint32_t a, uint32_t v) {   // TITAN_DEBUG
	static uint32_t seen[1 << 16][2];
	uint32_t const pc = now(m)->cpu.r[15], key = (a ^ pc * 2654435761u) | 1;
	uint32_t i = (key * 2654435761u) >> 16;
	for (int n = 0; n < 64 && seen[i][0] && seen[i][0] != key; n++) i = (i + 1) & 0xFFFF;
	if (seen[i][0] != key) seen[i][0] = key, seen[i][1] = 0;
	if (seen[i][1]++ < 3) fprintf(stderr, "ti: %s%d %08x = %08x at %08x\n", what, size * 8, a, v, pc);
}

static uint8_t* memAt(struct Titan* m, uint32_t a) {
	a &= 0x7FFFFFFF;
	if (m->at && a < 0x00800000) a += get(m->s.clock + 0x8C, 4) << 12;   // what the second sees at 0 (its cache's tags are at 0x00A00000)
	if (a >= 0x04000000 && a < 0x08000000) return m->sdram + (a & (m->sdramSize - 1));
	if (a >= 0x03E00000 && a < 0x04000000) return now(m)->iram + (a & (TITAN_IRAM - 1));
	if (m->nand && a >= 0x01000000 && a < 0x01000000 + TITAN_SRAM) return m->s.sram + (a & (TITAN_SRAM - 1));
	return NULL;
}

// The first pad's port, eight lines each an output where its two bits at 0x0180849C are 1. The stick pulls lines 4 to 7
// low by itself; a fire button joins line 0 or 1 to line 7, and a key of the keypad one of lines 0 to 3 to one of 4 to 6
static uint32_t padLines(struct Titan* m) {
	static uint16_t const stick[4] = { PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, PLUG_UP };
	static struct { uint16_t button; uint8_t key, line, to; } const keys[] = {
		{ PLUG_A, 255, 0, 7 }, { PLUG_B, 255, 1, 7 },
		{ PLUG_R, PLUG_KEY_MINUS, 0, 4 }, { 0, PLUG_KEY_0 + 7, 1, 4 }, { 0, PLUG_KEY_0 + 4, 2, 4 }, { PLUG_X, PLUG_KEY_0 + 1, 3, 4 },
		{ 0, PLUG_KEY_0, 0, 5 }, { 0, PLUG_KEY_0 + 8, 1, 5 }, { 0, PLUG_KEY_0 + 5, 2, 5 }, { PLUG_Y, PLUG_KEY_0 + 2, 3, 5 },
		{ PLUG_START, PLUG_KEY_CARET, 0, 6 }, { 0, PLUG_KEY_0 + 9, 1, 6 }, { 0, PLUG_KEY_0 + 6, 2, 6 }, { PLUG_L, PLUG_KEY_0 + 3, 3, 6 },
	};
	uint32_t const modes = reg(m, 0x849C), out = reg(m, 0x84C4);
	uint32_t driven = 0;
	for (int i = 0; i < 8; i++) if ((modes >> 2 * i & 3) == 1) driven |= 1u << i;
	uint32_t v = (out & driven) | (~driven & 0xFF);
	for (int i = 0; i < 4; i++) if (m->buttons & stick[i]) v &= ~(0x10u << i);
	for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
		bool const held = (m->buttons & keys[i].button) || (keys[i].key != 255 && (m->typed >> keys[i].key & 1));
		if (held && !(v >> keys[i].to & 1)) v &= ~(1u << keys[i].line);
	}
	return v;
}

// The NAND flash, 128 MB in pages of 2,048 bytes and 64 spare ones. One board's dump has the spare bytes of all pages at
// its end; the other's has them after each page, and starts with the chip's second block, where the file system is (the
// first has only a list of the bad blocks)
enum { NAND_PAGE = 2048, NAND_WHOLE = NAND_PAGE + 64, NAND_PAGES = 65536, NAND_BLOCK = 64 };

static uint8_t nandCell(struct Titan const* m, uint32_t page, uint32_t at) {
	uint32_t offset;
	if (at >= NAND_WHOLE) return 0xFF;
	if (m->nandWhole) {
		if (page < NAND_BLOCK) return !page && at < NAND_PAGES / NAND_BLOCK / 8 ? 0 : 0xFF;   // a bit a block, 1 for bad
		offset = (page - NAND_BLOCK) * NAND_WHOLE + at;
	} else {
		offset = at < NAND_PAGE ? page * NAND_PAGE + at : NAND_PAGES * NAND_PAGE + page * 64 + at - NAND_PAGE;
	}
	return offset < m->nandSize ? m->nand[offset] : 0xFF;
}

static uint8_t nandByte(struct Titan* m) {
	static uint8_t const id[4] = { 0xAD, 0xF1, 0x80, 0x1D };
	if (m->s.nandCommand == 0x70) return 0xC0;   // ready, not protected, no fault
	uint32_t const at = m->s.nandAt++;
	if (m->s.nandCommand == 0x90) return id[at & 3];
	return nandCell(m, m->s.nandAddress[2] | m->s.nandAddress[3] << 8, at);
}

// A byte to the NAND: 0x018084BC's bit 4 makes it a command and bit 5 part of an address. What is written or erased
// isn't kept
static void nandWrite(struct Titan* m, uint8_t v) {
	uint32_t const lines = reg(m, 0x84BC);
	if (lines & 0x10) {
		if (v == 0x30 || v == 0xE0) {
			m->s.nandAt = m->s.nandAddress[0] | m->s.nandAddress[1] << 8;
			if (m->debug) fprintf(stderr, "nand: page %u from %u, for %08x\n", (unsigned) (m->s.nandAddress[2] | m->s.nandAddress[3] << 8), (unsigned) m->s.nandAt, now(m)->cpu.r[14]);
			return;
		}
		m->s.nandCommand = v;
		m->s.nandCount = 0;
		m->s.nandAt = 0;
	} else if ((lines & 0x20) && m->s.nandCommand != 0x90 && m->s.nandCount < 5) {
		m->s.nandAddress[m->s.nandCount++] = v;
	}
}

// The board with the NAND has a six-button pad, on lines 2 to 7 of the port at 0x018084A8. What it shows goes by its
// select line, bit 3 of 0x018084C0, and how often that has gone up: after two times low is all 0, and the third shows
// the other four buttons
static uint32_t sixButtons(struct Titan* m) {
	static uint16_t const high[6] = { PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, PLUG_B, PLUG_A };
	static uint16_t const low[6] = { PLUG_UP, PLUG_DOWN, 0, 0, PLUG_Y, PLUG_START };
	static uint16_t const more[6] = { PLUG_R, PLUG_X, PLUG_L, PLUG_SELECT, PLUG_B, PLUG_A };
	bool const up = reg(m, 0x84C0) & 8;
	uint16_t const* const shown = !up ? low : m->s.padStep == 3 ? more : high;
	uint32_t v = 0xFF;
	for (int i = 0; i < 6; i++) if (m->buttons & shown[i]) v &= ~(4u << i);
	if (!up) v &= m->s.padStep == 2 ? ~0x3Cu : ~0x30u;
	return v;
}

static uint32_t busRead(struct Titan* m, uint32_t address, int size) {
	uint32_t const a = address & 0x7FFFFFFF;
	uint8_t const* const p = memAt(m, a);
	if (p) return get(p, size);
	if (m->nand && a >= 0x00300000 && a < 0x00300010) {   // each half of a word is a read of the 8-bit chip
		if (a & 8) return 0;   // the second chip isn't there
		uint32_t const low = nandByte(m);
		return size < 4 ? low : low | (uint32_t) nandByte(m) << 16;
	}
	if (a < 0x01800000) return a + 4 <= m->romSize ? get(m->rom + a, size) : 0;   // the flash
	if (a == 0x03100000) return 0xE1A0F00E;   // a routine in the chip's own ROM the start-up calls: back at once
	uint32_t v = 0;
	if (a < 0x01820000) {
		uint32_t const r = a & 0x1FFFC;
		v = reg(m, r);
		if (r == 0x4050) v = m->s.shown + (m->s.line < TITAN_HEIGHT ? m->s.line * TITAN_WIDTH : TITAN_HEIGHT * TITAN_WIDTH - 1);
		if (r == 0x4044) v = reg(m, 0x4004) + (m->s.played & ~3u);
		if (r == 0x40C8) v -= m->s.ticks;   // counts down
		if (r == 0xC008) v = m->s.line >= TITAN_HEIGHT ? 2 : 0;
		if (r == 0x8444) v = 4;   // the serial port: always ready to send
		if (r == 0x84C4) v = padLines(m);
		if (r == 0x84BC) v |= 8;   // the NAND: always ready
		if (r == 0x84C8) v = 0xFF;   // the second pad
		if (r == 0x84AC && m->nand) v = 0xFF;   // the second pad
		if (r == 0x84A8 && m->nand) v = sixButtons(m);
		else if (r == 0x84A8) v = m->buttons & PLUG_SELECT ? 0x7F : 0xFF;   // bit 7: the button back to the menu
		if (r == 0x1C014) v = m->s.analog[get(m->s.io + 0x1C008, 2) & 0x3FF];
		if (r == 0x1C020) v = 0x101;
		if (r == 0x1C060) v = 0xFFFF;
		v >>= 8 * (a & 3);
	} else if (a >= 0x03000000 && a < 0x03000100) {
		v = get(now(m)->sys + (a & 0xFC), 4);
		if ((a & 0xFC) == 0x10) {
			uint32_t const w = waiting(m);
			v = w ? (uint32_t) __builtin_ctz(w) : 0;
		}
	} else if (a >= 0x03200000 && a < 0x03202000) {
		v = get(m->s.mail + (a & 0x1FFC), 4) >> (8 * (a & 3));
	} else if (a >= 0x03400000 && a < 0x03400100) {
		v = get(m->s.clock + (a & 0xFC), 4);
		if ((a & 0xFC) == 0x84) v |= 0x10;   // the second CPU may be stopped now
	}
	if (size < 4) v &= size == 2 ? 0xFFFF : 0xFF;
	if (m->debug) tell(m, "r", size, address, v);
	return v;
}

static void secondStart(struct Titan* m, bool run);

// The serial flash: a byte to it, and the one it answers with
static uint8_t serialByte(struct Titan* m, uint8_t out) {
	unsigned const n = m->s.serialCount;
	if (n < 255) m->s.serialCount++;
	if (!n) {
		m->s.serialCommand = out;
		m->s.serialAt = 0;
		return 0xFF;
	}
	switch (m->s.serialCommand) {
	case 0x03: case 0x0B:   // read, from a 24-bit address; the fast read has a byte to wait after it
		if (n < 4) {
			m->s.serialAt = m->s.serialAt << 8 | out;
			return 0xFF;
		}
		if (n == 4 && m->s.serialCommand == 0x0B) return 0xFF;
		return m->rom[m->s.serialAt++ % m->romSize];
	case 0x9F: return n == 1 ? 0xC2 : n == 2 ? 0x20 : 0x13;   // a 25L4005
	case 0x05: return 0;   // never busy
	default: return 0xFF;
	}
}

// The serial port's command register: the low byte is what to do, the high one how many bytes, which are at 0x0181C040,
// two in each of its words
static void serialPort(struct Titan* m, uint32_t v) {
	unsigned const count = v >> 8 & 0xFF;
	if ((v & 0xFF) == 0x88) m->s.serialCount = 0;   // chosen, or with a 1 above let go
	if ((v & 0xFF) == 0x90 || (v & 0xFF) == 0xA8) {
		for (unsigned i = 0; i < count && i < 16; i++) {
			uint8_t* const at = m->s.io + 0x1C040 + (i >> 1) * 4 + (i & 1);
			uint8_t const in = serialByte(m, (v & 0xFF) == 0x90 ? *at : 0xFF);
			if ((v & 0xFF) == 0xA8) *at = in;
		}
	}
}

static void busWrite(struct Titan* m, uint32_t address, uint32_t v, int size) {
	uint32_t const a = address & 0x7FFFFFFF;
	m->touched = true;
	uint8_t* const p = memAt(m, a);
	if (p) {
		put(p, v, size);
		return;
	}
	if (m->debug) tell(m, "w", size, address, v);
	if (m->nand && (a & ~3u) == 0x00300000) nandWrite(m, (uint8_t) v);
	if (a >= 0x01800000 && a < 0x01820000) {
		uint32_t const r = a & 0x1FFFF;
		if (r == 0x40A8) {   // a 1 takes a waiting event away
			put(m->s.io + r, reg(m, r) & ~v, 4);
			return;
		}
		if (r == 0x84C0 && (v & 8) && !(reg(m, r) & 8)) {
			m->s.padStep = m->s.ticks - m->s.padTurned > CLOCK / 700 ? 1 : m->s.padStep % 3 + 1;
			m->s.padTurned = m->s.ticks;
		}
		put(m->s.io + r, v, size);
		if (r == 0x1C008 && (v & 0x8000)) m->s.analog[v & 0x3FF] = (uint16_t) get(m->s.io + 0x1C010, 2);
		if (r == 0x1C004) serialPort(m, v);
		if (r == 0x40A0 && (v & 1)) {   // the channel for the serial port: 64 bytes at a time
			uint32_t const to = reg(m, 0x4000);
			for (unsigned i = 0; i < 64 && (reg(m, 0x4080) & 0x80); i++) {
				uint8_t* const at = memAt(m, to + i);
				if (at) *at = serialByte(m, 0xFF);
			}
			put(m->s.io + 0x40A8, reg(m, 0x40A8) | 0x100, 4);
		}
		if (r == 0x40C8) put(m->s.io + r, v + m->s.ticks, 4);
		if (r == 0x40E4) m->s.alarm = !(v & 0x100) ? 0 : m->s.alarm ? m->s.alarm : reg(m, 0x40EC);   // bit 8 has it run; it counts each (low byte + 1) clocks
		if (r == 0x8448 && m->debug) fputc((int) (v & 0xFF), stderr);
	} else if (a >= 0x03000000 && a < 0x03000100) {
		if ((a & 0xFC) == 0xC) now(m)->pending &= ~v;
		else put(now(m)->sys + (a & 0xFF), v, size);
	} else if (a >= 0x03200000 && a < 0x03202000) {
		uint32_t const r = a & 0x1FFF;
		if (r == 4 || r == 0xC) {   // read: the flag goes
			put(m->s.mail + r, get(m->s.mail + r, 4) & ~v, 4);
			return;
		}
		if (r == 0x10 && v && get(m->s.mail + r, 4)) return;   // the lock: held till a 0
		put(m->s.mail + r, v, size);
		if (r == 0 || r == 8) {   // 0 is from the second to the first, 8 the other way
			m->s.mail[r + 4] |= 1;
			m->s.core[r ? 1 : 0].pending |= 1u << INT_MAIL;
		}
	} else if (a >= 0x03400000 && a < 0x03400100) {
		put(m->s.clock + (a & 0xFF), v, size);
		if (a == 0x03400084) secondStart(m, v == 1);
	}
}

static uint32_t jumps[2][64][2], jumpCount[2];   // for TITAN_DEBUG: the last jumps of each CPU

static uint32_t codeRead(struct Titan* m, uint32_t a, int size) {
	unsigned const at = m->at;
	if ((a & ~0xFFFu) + 1 != m->codePage[at]) {
		uint32_t const page = a & 0x7FFFF000;
		uint8_t const* const p = !at && page + 0x1000 <= m->romSize ? m->rom + page : memAt(m, page);
		if (!p && m->debug && page != 0x03100000) {   // lost: tell how it came here
			fprintf(stderr, "ti: CPU %u lost at %08x, r0-r15:", at, a);
			for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", now(m)->cpu.r[i]);
			for (unsigned i = 0; i < 64; i++) fprintf(stderr, "%s%08x>%08x", i % 6 ? " " : "\nlost: ", jumps[at][(jumpCount[at] + i) & 63][0], jumps[at][(jumpCount[at] + i) & 63][1]);
			fputc('\n', stderr);
			exit(3);
		}
		if (!p) return busRead(m, a, size);
		m->codePage[at] = (a & ~0xFFFu) + 1;
		m->code[at] = p;
	}
	return get(m->code[at] + (a & 0xFFF), size);
}

#define ARM_CTX struct Titan*
#define ARM_CPU_TYPE struct TitanCpu
#define ARM_CPU(m) (&now(m)->cpu)
#define ARM(name) titan_##name
#define ARM_READ(m, address, size, seq) ((void) (seq), busRead(m, address, size))
#define ARM_WRITE(m, address, value, size, seq) ((void) (seq), busWrite(m, address, value, size))
#define ARM_FETCH(m, address, thumb) codeRead(m, address, (thumb) ? 2 : 4)
#define ARM_IDLE(m) ((void) 0)
#define ARM_CODE16(m, address) codeRead(m, address, 2)
#define ARM_CODE32(m, address) codeRead(m, address, 4)
#define ARM_JUMPED(m, pc) ((void) 0)
#define ARM_FETCH_NEEDED(m, pc, thumb) true
#define ARM_BLOCK_ADDRESS(m, address) ((address) & ~3u)
#define ARM_IRQ_LINE(m) irqLine(m)
#define ARM_IRQ_TAKEN(m, pc) ((void) 0)
#define ARM_DECODED(m, address) (&(m)->decoded[(m)->at][(address) >> 1 & (DECODED - 1)])
#define ARM_STEP_HOOK(m) ((void) 0)
#define ARM_STEP_TRAP(m, pc) ((void) 0)
#define ARM_VECTOR_BASE(m) ((m)->at ? 0u : 0x03E00000u)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "arm-psr.inc"
#include "arm-flags.inc"
#include "arm-decode.inc"
#include "arm-step.inc"
#include "arm-run.inc"
#pragma GCC diagnostic pop

bool titanInit(struct Titan* m, const uint8_t* rom, uint32_t romSize, uint32_t sdramSize) {
	memset(m, 0, sizeof *m);
	m->rom = rom;
	m->romSize = romSize;
	m->sdramSize = sdramSize;
	m->sdram = calloc(1, sdramSize);
	m->decoded[0] = calloc(DECODED * 2, sizeof *m->decoded[0]);
	m->decoded[1] = m->decoded[0] ? m->decoded[0] + DECODED : NULL;
	m->debug = getenv("TITAN_DEBUG") != NULL;
	if (m->sdram && m->decoded[0]) {
		for (int i = 0; i < DECODED * 2; i++) m->decoded[0][i].address = ~0u;
		return true;
	}
	titanFree(m);
	return false;
}

void titanNand(struct Titan* m, const uint8_t* data, uint32_t size) {
	static char const start[] = "TITAN FILE SYSTEM";
	m->nand = data;
	m->nandSize = size;
	m->nandWhole = size >= sizeof start && !memcmp(data, start, sizeof start - 1);
}

void titanFree(struct Titan* m) {
	free(m->sdram);
	free(m->decoded[0]);
	m->decoded[0] = m->decoded[1] = NULL;
	m->sdram = NULL;
}

static void coreReset(struct Titan* m, unsigned at) {
	unsigned const was = m->at;
	m->at = at;
	memset(now(m), 0, sizeof *now(m));
	put(now(m)->sys + 8, 0xFFFFF, 4);
	m->codePage[at] = 0;
	now(m)->cpu.mode = MODE_SUPERVISOR;
	now(m)->cpu.cpsr = MODE_SUPERVISOR | PSR_I | PSR_F;
	now(m)->cpu.r[15] = 4;
	titan_stepReset(m);
	m->at = was;
}

static void secondStart(struct Titan* m, bool run) {
	if (run && !m->s.core[1].running) coreReset(m, 1);
	m->s.core[1].running = run;
}

void titanReset(struct Titan* m) {
	memset(&m->s, 0, sizeof m->s);
	memset(m->sdram, 0, m->sdramSize);
	if (m->nand) memcpy(m->s.sram, m->rom, m->romSize < TITAN_SRAM ? m->romSize : TITAN_SRAM);
	put(m->s.io + 0xC03C, 1, 4);   // the picture is off
	m->at = 0;
	coreReset(m, 0);
	m->s.core[0].running = true;
}

void titanLoaded(struct Titan* m) {
	for (m->at = 2; m->at-- > 0;) {
		titan_Loaded(m);
		bool* const flags[] = { &now(m)->cpu.halted, &now(m)->running };
		for (unsigned i = 0; i < 2; i++) {
			unsigned char b;
			memcpy(&b, flags[i], 1);
			*flags[i] = b != 0;
		}
		m->codePage[m->at] = 0;
		if (!m->at) break;
	}
	m->s.played &= SOUND_RING - 1;
	m->mixedCount = 0;
}

static void coreRun(struct Titan* m) {
	uint32_t turn[17] = { 0 };   // the registers at the last jump back
	m->touched = true;
	for (int i = 0; i < STEPS_SLICE && now(m)->running; i++) {
		uint32_t const from = now(m)->cpu.r[15];
		titan_stepInstruction(m);
		if (m->debug && now(m)->cpu.r[15] - from > 8) {
			uint32_t* const j = jumps[m->at][jumpCount[m->at]++ & 63];
			j[0] = from;
			j[1] = now(m)->cpu.r[15];
		}
		if (now(m)->cpu.r[15] < from) {   // a loop that comes back with nothing changed waits: on to the next slice
			if (!m->touched && turn[16] == now(m)->cpu.cpsr && !memcmp(turn, now(m)->cpu.r, 16 * sizeof *turn) && !irqLine(m)) break;
			memcpy(turn, now(m)->cpu.r, 16 * sizeof *turn);
			turn[16] = now(m)->cpu.cpsr;
			m->touched = false;
		}
	}
}

static void lineRun(struct Titan* m) {
	for (int slice = 0; slice < STEPS_LINE; slice += STEPS_SLICE) {
		for (m->at = 0; m->at < 2; m->at++) coreRun(m);
		m->at = 0;
		m->s.ticks += TICKS_SLICE;
		if (!m->s.alarm) continue;
		uint32_t const each = (reg(m, 0x40E4) & 0xFF) + 1;
		m->s.alarmPart += TICKS_SLICE;
		uint32_t const counts = m->s.alarmPart / each;
		m->s.alarmPart %= each;
		if (m->s.alarm <= counts) {
			uint32_t const again = reg(m, 0x40EC);
			m->s.alarm += again > counts ? again : counts + 1;
			put(m->s.io + 0x40A8, reg(m, 0x40A8) | 1u << 19, 4);
			m->s.core[0].pending |= 1u << INT_TIMER;
		}
		m->s.alarm -= counts;
	}
	uint8_t const* const ring = memAt(m, reg(m, 0x4004));
	m->s.playedPart += 110250 / ((reg(m, 0x8500) >> 10 & 63) + 1);
	while (m->s.playedPart >= LINES * 60) {
		m->s.playedPart -= LINES * 60;
		int const v = ring && (reg(m, 0x4024) & 0xFFFF) ? (ring[m->s.played] - 128) * 256 : 0;
		if (m->mixedCount < sizeof m->mixed / sizeof *m->mixed) m->mixed[m->mixedCount++] = (int16_t) v;
		m->s.played = (m->s.played + 1) & (SOUND_RING - 1);
	}
}

static uint32_t colour(uint32_t entry) {   // four bits each of red's difference, brightness and blue's difference
	int const y = (int) (entry >> 4 & 15) * 17 * 256 + 128, cr = ((int) (entry >> 8 & 15) - 8) * 16, cb = ((int) (entry & 15) - 8) * 16;
	int const rgb[3] = { (y + 359 * cr) >> 8, (y - 88 * cb - 183 * cr) >> 8, (y + 454 * cb) >> 8 };
	uint32_t out = 0;
	for (int i = 0; i < 3; i++) out = out << 8 | (uint32_t) (rgb[i] < 0 ? 0 : rgb[i] > 255 ? 255 : rgb[i]);
	return out;
}

size_t titanRunFrame(struct Titan* m, uint32_t* picture, int16_t* sound, size_t max) {
	for (m->s.line = 0; m->s.line < LINES; m->s.line++) {
		if (!m->s.line) m->s.shown = reg(m, 0x4010);
		if (m->s.line == TITAN_HEIGHT) {
			uint8_t const* const p = memAt(m, m->s.shown);
			bool const on = p && m->s.shown && (reg(m, 0xC004) & 1);
			uint32_t colours[256];
			for (unsigned i = 0; i < 256; i++) colours[i] = colour(reg(m, 0xC200 + i * 4));
			for (unsigned i = 0; i < TITAN_WIDTH * TITAN_HEIGHT; i++) picture[i] = on ? colours[p[i]] : 0;
		}
		lineRun(m);
	}
	m->s.line = 0;
	for (m->at = 0; m->at < 2; m->at++) {
		if (m->debug) fprintf(stderr, "ti: frame at %08x cpsr %08x lr %08x sp %08x\n", now(m)->cpu.r[15], now(m)->cpu.cpsr, now(m)->cpu.r[14], now(m)->cpu.r[13]);
	}
	m->at = 0;
	static unsigned frames;
	if (m->debug && getenv("TITAN_DUMP") && ++frames == (unsigned) atoi(getenv("TITAN_DUMP"))) {   // SDRAM to ./sdram
		FILE* const f = fopen("sdram", "wb");
		if (f) {
			fwrite(m->sdram, 1, m->sdramSize, f);
			fclose(f);
		}
	}
	size_t const n = max < 800 ? max : 800;
	for (size_t i = 0; i < n; i++) sound[i * 2] = sound[i * 2 + 1] = m->mixedCount ? m->mixed[i * m->mixedCount / n] : 0;
	m->mixedCount = 0;
	return n;
}
