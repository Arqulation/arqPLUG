/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "monkey.h"
#include "arm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The timers count a Game Boy Advance's clock; a scan line is that clock's CLOCKS_LINE, in which the CPU, at
// some 240 MHz with its memory's waits, is taken to do STEPS_CLOCK instructions a clock
enum { CLOCK = 16777216, LINES = 262, LINES_SHOWN = 240, CLOCKS_LINE = CLOCK / 60 / LINES, STEPS_CLOCK = 5, CLOCKS_SLICE = 16 };

// A read of the 16-bit flash takes some 100 ns, and a write to the SDRAM some 40, these many instructions
enum { FLASH_STEPS = 8, SDRAM_STEPS = 3 };

enum { DECODED = 1 << 16 };

static inline uint16_t half(const uint8_t* p) { return (uint16_t) (p[0] | p[1] << 8); }
static inline void setHalf(uint8_t* p, unsigned v) { p[0] = (uint8_t) v; p[1] = (uint8_t) (v >> 8); }

static bool irqLine(struct Monkey* m) {
	return (m->s.io[0x208] & 1) && (half(m->s.io + 0x200) & half(m->s.io + 0x202));
}

// The handheld's chip numbers its interrupts as a Game Boy Advance does; the others leave out the line counter's and
// the serial port's, so what comes after moves down
static bool gbaNumbers(struct Monkey* m) { return m->pads == MONKEY_PADS_OWN; }

static void irqRaise(struct Monkey* m, unsigned bits) {
	setHalf(m->s.io + 0x202, half(m->s.io + 0x202) | bits);
}

// The pads: a program toggles port 0x10000104's bit 7 and reads four lines at 0x10000105, low for a button held;
// from the second edge on that is eight groups, two pads of 16 buttons each: Right, Left, Down, Up; X, C, B, A;
// Z, Menu, Start, Y; and Rewind last. X, which the arcade games take for a coin, is on Select, and Menu on Y
static unsigned padLines(struct Monkey* m) {
	static uint16_t const wired[16] = { 8, 4, 2, 1, 0x800, 0x40, 0x20, 0x10, 0x200, 0x80, 0x400, 0x100, 0, 0, 0, 0 };
	if (m->s.padStep < 2 || m->s.padStep > 5) return 0xF;
	unsigned lines = 0xF;
	for (unsigned i = 0; i < 4; i++) if (m->buttons & wired[(m->s.padStep - 2) * 4 + i]) lines &= ~(1u << i);
	return lines;
}

// Other units have a Mega Drive's six-button pads on ports 0x10000100 and 0x10000101: bit 6 selects, and the third
// time it goes low and high again brings the four further buttons
static unsigned megaLines(struct Monkey* m) {
	unsigned const b = m->buttons, up = b & 1, down = b >> 1 & 1, left = b >> 2 & 1, right = b >> 3 & 1;
	unsigned held;
	if (m->s.sys[0x100] & 0x40) {
		held = (b >> 5 & 1) << 4 | (b >> 6 & 1) << 5;   // B, C
		if (m->s.megaStep == 6) held |= (b >> 9 & 1) | (b >> 8 & 1) << 1 | (b >> 7 & 1) << 2 | (b >> 11 & 1) << 3;   // Z, Y, X, Mode
		else held |= up | down << 1 | left << 2 | right << 3;
	} else {
		held = (b >> 4 & 1) << 4 | (b >> 10 & 1) << 5;   // A, Start
		held |= m->s.megaStep == 5 ? 0xF : up | down << 1 | 0xC;
	}
	return ~held & 0x3F;
}

// Others have a NES's on port 0x10000101: bit 3 latches, bit 0 clocks, and bits 6 and 4 are the pads' lines, low for
// a button held: A, B, Select, Start, Up, Down, Left, Right
static unsigned serialLines(struct Monkey* m) {
	static uint16_t const wired[8] = { 0x10, 0x20, 0x800, 0x400, 1, 2, 4, 8 };
	bool const held = m->s.serialStep < 8 && (m->buttons & wired[m->s.serialStep]);
	return held ? 0x10 : 0x50;
}

// One has a line for each button on ports 0x10000102 to 0x10000107, low for a button held
static unsigned wiredLines(struct Monkey* m, unsigned port) {
	static uint16_t const wired[6][8] = {
		{ [4] = 1 }, { [3] = 0x20, [4] = 0x80, [5] = 0x100 }, { [5] = 2 },
		{ [0] = 0x200, [1] = 0x40, [4] = 4, [5] = 8, [6] = 0x400, [7] = 0x40 }, { 0 }, { [3] = 0x10 },
	};
	unsigned lines = 0xFF;
	for (unsigned i = 0; i < 8; i++) if (m->buttons & wired[port][i]) lines &= ~(1u << i);
	return lines;
}

static uint8_t* memAt(struct Monkey* m, uint32_t a);

static void heard(struct Monkey* m, int left, int right) {
	if (m->mixedCount >= 4096) return;
	m->mixed[m->mixedCount][0] = (int16_t) left;
	m->mixed[m->mixedCount++][1] = (int16_t) right;
}

// The other way to play sound, a Game Boy Advance's: DMA 1 and 2 feed the two channels of signed bytes, one at
// each turn of the timer SOUNDCNT_H (0x04000082) picks for it
static void channelsRun(struct Monkey* m, unsigned timer, unsigned turns) {
	unsigned const mix = half(m->s.io + 0x82);
	bool on[2];
	for (unsigned c = 0; c < 2; c++) on[c] = (half(m->s.io + 0xC6 + c * 12) & 0xB000) == 0xB000 && (mix >> (10 + c * 4) & 1) == timer;
	if (!on[0] && !on[1]) return;
	while (turns--) {
		int side[2] = { 0, 0 };
		for (unsigned c = 0; c < 2; c++) {
			if (on[c]) {
				uint8_t const* const p = memAt(m, m->s.feed[c]++);
				m->s.channel[c] = p ? (int8_t) *p : 0;
				if (!(m->s.feed[c] & 15) && (half(m->s.io + 0xC6 + c * 12) & 0x4000)) irqRaise(m, (gbaNumbers(m) ? 0x200u : 0x80u) << c);   // a block of 16 taken
			}
			int const v = m->s.channel[c] * (mix >> (2 + c) & 1 ? 128 : 64);
			if (mix >> (9 + c * 4) & 1) side[0] += v;
			if (mix >> (8 + c * 4) & 1) side[1] += v;
		}
		heard(m, side[0], side[1]);
	}
}

static void timersRun(struct Monkey* m, uint32_t clocks) {
	static uint8_t const shift[4] = { 0, 6, 8, 10 };
	unsigned over = 0;   // how often the timer before has come round
	for (unsigned n = 0; n < 4; n++) {
		unsigned const control = half(m->s.io + 0x102 + n * 4), reload = half(m->s.io + 0x100 + n * 4);
		unsigned ticks = 0;
		if (control & 0x80) {
			if (n && (control & 4)) {
				ticks = over;
			} else {
				m->s.timerPart[n] += clocks;
				ticks = m->s.timerPart[n] >> shift[control & 3];
				m->s.timerPart[n] &= (1u << shift[control & 3]) - 1;
			}
		}
		over = 0;
		m->s.timerCount[n] += ticks;
		while (m->s.timerCount[n] > 0xFFFF) {
			m->s.timerCount[n] -= 0x10000 - reload;
			over++;
		}
		if (over && n < 2) channelsRun(m, n, over);
		if (over && (control & 0x40)) irqRaise(m, (gbaNumbers(m) ? 8u : 4u) << n);
	}
}

// Plain memory: NULL where there are registers or nothing
static uint8_t* memAt(struct Monkey* m, uint32_t a) {
	switch (a >> 24) {
	case 0x00: return a < 0x10000 ? m->s.iram + a : NULL;
	case 0x03: return m->s.wram + (a & 0xFFFF);
	case 0x05: return a < 0x05000800 ? m->s.palette + (a & 0xFFF) : NULL;
	case 0x07: return a < 0x07010000 ? m->s.oam + (a & 0xFFFF) : NULL;
	case 0x06: return m->vram + (a & (MONKEY_VRAM - 1));
	case 0x18: case 0x19: return m->sdram + (a & (m->sdramSize - 1));
	default: return NULL;
	}
}

static uint8_t* regsAt(struct Monkey* m, uint32_t a) {
	switch (a >> 24) {
	case 0x04: return (a & 0xFFFFFF) < 0x1000 ? m->s.io + (a & 0xFFF) : NULL;
	case 0x05: return (a & 0xFFFFFF) < 0x1000 ? m->s.palette + (a & 0xFFF) : NULL;
	case 0x10: return (a & 0xFFFFFF) < 0x1000 ? m->s.sys + (a & 0xFFF) : NULL;
	case 0x11:
		if ((a & 0xFFF000) == 0x1000) return m->s.mem2 + (a & 0xFFF);
		return (a & 0xFFFFFF) < 0x1000 ? m->s.mem + (a & 0xFFF) : NULL;
	default: return NULL;
	}
}

static uint32_t get(const uint8_t* p, int size) {
	return size == 4 ? (uint32_t) (p[0] | p[1] << 8 | p[2] << 16) | (uint32_t) p[3] << 24 : size == 2 ? half(p) : *p;
}

static void put(uint8_t* p, uint32_t v, int size) {
	for (int i = 0; i < size; i++) p[i] = (uint8_t) (v >> (8 * i));
}

// MONKEY_DEBUG: each register access told the first three times its address and code place come together
static void tell(struct Monkey* m, char const* what, int size, uint32_t a, uint32_t v) {
	if (a - m->s.cpu.r[15] < 16) return;   // code where there is none
	static uint32_t seen[1 << 16][2];
	uint32_t const pc = m->s.cpu.r[15], key = (a ^ pc * 2654435761u) | 1;
	uint32_t i = (key * 2654435761u) >> 16;
	for (int n = 0; n < 64 && seen[i][0] && seen[i][0] != key; n++) i = (i + 1) & 0xFFFF;
	if (seen[i][0] != key) seen[i][0] = key, seen[i][1] = 0;
	if (seen[i][1]++ < 3) fprintf(stderr, "mk: %s%d %08x = %08x at %08x\n", what, size * 8, a, v, pc);
}

// A window of 32 MB; a 64 MB flash's top address line is port 0x10000107's bit 0, high (the upper half) from power on
static inline uint32_t romAt(struct Monkey* m, uint32_t a) {
	if (!m->halves) return a & 0x3FFFFFF;
	return (a & 0x1FFFFFF) | (m->s.sys[0x107] & 1 ? 32u << 20 : 0);
}

static uint32_t word(struct Monkey* m, uint32_t a) {
	uint8_t const* const p = memAt(m, a & ~3u);
	return p ? get(p, 4) : 0;
}

// The MMU: sections, and large and small pages (no faults: an address without an entry stays as it is)
static uint32_t translate(struct Monkey* m, uint32_t a) {
	uint32_t const first = word(m, (m->s.ttb & ~0x3FFFu) + (a >> 20) * 4);
	if ((first & 3) == 2) return (first & 0xFFF00000) | (a & 0xFFFFF);
	if ((first & 3) != 1) return a;
	uint32_t const second = word(m, (first & ~0x3FFu) + (a >> 12 & 0xFF) * 4);
	if ((second & 3) == 1) return (second & 0xFFFF0000) | (a & 0xFFFF);
	if ((second & 3) == 2) return (second & 0xFFFFF000) | (a & 0xFFF);
	return a;
}

static void pagesForget(struct Monkey* m) {
	memset(m->page, 0, sizeof m->page);
	m->codePage = 0;
}

static inline uint32_t mapped(struct Monkey* m, uint32_t a) {
	uint32_t* const e = m->page[a >> 12 & 0xFF];
	if (e[0] != (a & ~0xFFFu) + 1) {
		e[0] = (a & ~0xFFFu) + 1;
		e[1] = translate(m, a & ~0xFFFu);
	}
	return e[1] | (a & 0xFFF);
}

static uint32_t busRead(struct Monkey* m, uint32_t a, int size) {
	a &= ~(uint32_t) (size - 1);
	if (m->s.control & 1) a = mapped(m, a);
	uint8_t const* p = memAt(m, a);
	if (p) return get(p, size);
	if (a >> 26 == 2) {
		m->waits += size == 4 ? 2 * FLASH_STEPS : FLASH_STEPS;
		uint32_t const at = romAt(m, a);
		return at + 4 <= m->romSize ? get(m->rom + at, size) : 0xFFFFFFFF;
	}
	p = regsAt(m, a);
	uint32_t v = p ? get(p, size) : 0;
	if (a >> 24 == 4 && (a & 0xFFFFFC) == 4) {   // the picture's place: DISPSTAT, VCOUNT
		uint32_t const w = (get(m->s.io + 4, 4) & 0xFF38) | (m->s.line >= LINES_SHOWN) | m->s.hblank << 1 | (uint32_t) m->s.line << 16 | (uint32_t) (m->s.line >= LINES_SHOWN) << 27;
		v = w >> (8 * (a & 3)) & (size == 4 ? ~0u : (1u << (8 * size)) - 1);
	}
	if (a >> 4 == 0x0400010 && !(a & 2)) v = m->s.timerCount[a >> 2 & 3] & 0xFFFF;
	if ((a & ~3u) == 0x04000868) {   // an analogue input: busy, then its 8 bits (nothing's wired to one)
		uint32_t const w = m->s.adcBusy ? 0x80FF : 0xFF;
		m->s.adcBusy = false;
		m->touched = true;
		v = w >> (8 * (a & 3)) & (size == 4 ? ~0u : (1u << (8 * size)) - 1);
	}


	if (a == 0x10000524) v = (v & ~1u) | (m->s.serialBusy > 0);
	if (((a & ~3u) == 0x04000130 || (a & ~1u) == 0x10000100) && m->pads == MONKEY_PADS_OWN) {   // on one model or the other
		static uint16_t const wired[10] = { 0x10, 0x20, 0x800, 0x400, 8, 4, 1, 2, 0x200, 0x100 };
		uint32_t w = 0xFFFF;
		for (unsigned i = 0; i < 10; i++) if (m->buttons & wired[i]) w &= ~(1u << i);
		v = w >> (8 * (a & 3)) & (size == 1 ? 0xFF : 0xFFFF);
	}
	if (a == 0x10000100 && m->pads == MONKEY_PADS_MEGA) v = (v & 0xC0) | megaLines(m);
	if (a == 0x10000101 && m->pads == MONKEY_PADS_MEGA) v |= 0x3F;   // the second pad: not there
	if (a == 0x10000101 && m->pads == MONKEY_PADS_SERIAL) v = (v & 0xAF) | serialLines(m);
	if (a >= 0x10000102 && a <= 0x10000107 && m->pads == MONKEY_PADS_WIRED) {
		static uint8_t const inputs[6] = { 0x10, 0x38, 0x20, 0xF3, 0, 8 };
		uint8_t const in = inputs[a - 0x10000102];
		v = (v & ~(uint32_t) in) | (wiredLines(m, a - 0x10000102) & in);
	}
	if (a == 0x10000105 && m->pads == MONKEY_PADS_SCANNED) v = (v & 0xF0) | padLines(m);
	if (m->debug) tell(m, "r", size, a, v);
	return v;
}

static void busWrite(struct Monkey* m, uint32_t a, uint32_t v, int size) {
	a &= ~(uint32_t) (size - 1);
	if (m->s.control & 1) a = mapped(m, a);
	m->touched = true;
	uint8_t* p = memAt(m, a);
	if (m->debug) {   // MONKEY_WATCH=from:to: writes there
		static uint32_t from = 1, to;
		if (from == 1) {
			char const* const w = getenv("MONKEY_WATCH");
			from = w ? (uint32_t) strtoul(w, NULL, 16) : 0;
			to = w && strchr(w, ':') ? (uint32_t) strtoul(strchr(w, ':') + 1, NULL, 16) : 0;
		}
		if (v && a >= from && a < to) tell(m, "watch", size, a & ~0xFFFu, v);
	}
	if (p) {
		if (a >> 25 == 0x18 >> 1) m->waits += SDRAM_STEPS;
		put(p, v, size);
		return;
	}
	if (m->debug) tell(m, "w", size, a, v & (size == 4 ? ~0u : (1u << (8 * size)) - 1));
	p = regsAt(m, a);
	if (!p) return;
	if (a >> 24 == 4 && (a & 0xFFFFFC) == 0x200) {   // the interrupts raised are cleared by ones
		for (int i = 0; i < size; i++) {
			if ((a + i) & 2) p[i] &= (uint8_t) ~(v >> (8 * i));
			else p[i] = (uint8_t) (v >> (8 * i));
		}
		return;
	}
	if (a == 0x11001044 && size == 2) {   // the card slot's answers, cleared by ones
		setHalf(p, half(p) & ~v);
		return;
	}
	uint8_t const before = *p, control[2] = { m->s.io[0xC7], m->s.io[0xD3] };
	put(p, v, size);
	if (a == 0x10000520) m->s.serialBusy = CLOCK / 11520;   // the serial port, 115,200 bits a second
	if (a >= 0x10000100 && a < 0x10000120) m->codePage = 0;
	if (a == 0x10000104 && ((before ^ v) & 0x80)) {
		m->s.padStep = m->s.padIdle > CLOCK / 400 ? 1 : m->s.padStep + 1;
		m->s.padIdle = 0;
	}
	if (a == 0x10000100 && ((before ^ v) & 0x40)) {
		m->s.megaStep = m->s.megaIdle > CLOCK / 700 ? !(v & 0x40) : m->s.megaStep + 1;
		m->s.megaIdle = 0;
	}
	if (a == 0x10000101) {
		if (v & 8) m->s.serialStep = 0;
		else if ((v & ~before & 1) && m->s.serialStep < 8) m->s.serialStep++;
	}
	if (a >> 4 == 0x0400010 && size == 2 && (a & 2) && (v & 0x80) && !(before & 0x80)) {
		m->s.timerCount[a >> 2 & 3] = half(p - 2);
		m->s.timerPart[a >> 2 & 3] = 0;
	}
	if (a >= 0x10000604 && a <= 0x10000610 && size == 4) {   // the DAC: two samples a side, 24 bits each
		m->s.dac[(a - 0x10000604) >> 2] = (int16_t) (v >> 8);
		for (int i = 0; a == 0x10000610 && i < 2; i++) heard(m, m->s.dac[i], m->s.dac[2 + i]);
	}
	for (unsigned c = 0; c < 2; c++) {   // a DMA switched on starts from its source register
		uint32_t const top = 0x040000C7 + c * 12;
		if (a <= top && a + (unsigned) size > top && (v >> (8 * (size - 1)) & 0x80) && !(control[c] & 0x80)) m->s.feed[c] = get(m->s.io + 0xBC + c * 12, 4);
	}
	if ((a & ~3u) == 0x04000864) m->s.adcBusy = true;
	if (a == 0x1100102E && (v & 0x8000)) setHalf(m->s.mem2 + 0x44, half(m->s.mem2 + 0x44) | 0x100);   // a command: no card answers
	if (a >= 0x10000000 && a < 0x10000014) m->s.clockSet = true;
	if ((a & ~3u) == 0x1100080C) m->s.mem[0x80C] &= ~1;   // a memory command, done at once
}

static uint32_t codeRead(struct Monkey* m, uint32_t a, int size) {
	if ((a & ~0xFFFu) + 1 != m->codePage) {
		uint32_t const at = m->s.control & 1 ? mapped(m, a & ~0xFFFu) : a & ~0xFFFu, inRom = romAt(m, at);
		uint8_t const* const p = at >> 26 == 2 ? (inRom + 0x1000 <= m->romSize ? m->rom + inRom : NULL) : memAt(m, at);
		if (!p) return busRead(m, a, size);
		m->codePage = (a & ~0xFFFu) + 1;
		m->code = p;
	}
	return get(m->code + (a & 0xFFF), size);
}

static bool cp15Read(struct Monkey* m, uint32_t opcode, uint32_t* value) {
	if ((opcode >> 8 & 0xF) != 15) return false;
	unsigned const crn = opcode >> 16 & 0xF;
	if (crn == 7 && (opcode >> 5 & 7) == 3) {   // clean the cache's next line: the Z flag for all clean
		*value = 1u << 30;
		return true;
	}
	*value = crn == 0 ? 0x41069265 : crn == 1 ? m->s.control : crn == 2 ? m->s.ttb : 0;
	return true;
}

static bool cp15Write(struct Monkey* m, uint32_t opcode, uint32_t value) {
	if ((opcode >> 8 & 0xF) != 15) return false;
	unsigned const crn = opcode >> 16 & 0xF, crm = opcode & 0xF, op2 = opcode >> 5 & 7;
	if (m->debug) fprintf(stderr, "mk: mcr c%u c%u %u = %08x at %08x\n", crn, crm, op2, value, m->s.cpu.r[15]);
	if (crn == 1) m->s.control = value;
	if (crn == 2) m->s.ttb = value;
	if (crn == 1 || crn == 2 || crn == 8) pagesForget(m);
	m->touched = true;
	if (crn == 7 && crm == 0 && op2 == 4) {   // sleep till an interrupt
		m->s.cpu.halted = !m->s.clockSet;
		m->s.clockSet = false;
	}
	return true;
}

#define ARM_V5TE 1
#define ARM_COPROCESSOR 1
#define ARM_CTX struct Monkey*
#define ARM_CPU_TYPE struct MonkeyCpu
#define ARM_CPU(m) (&(m)->s.cpu)
#define ARM(name) monkey_##name
#define ARM_READ(m, address, size, seq) busRead(m, address, size)
#define ARM_WRITE(m, address, value, size, seq) busWrite(m, address, value, size)
#define ARM_FETCH(m, address, thumb) codeRead(m, address, (thumb) ? 2 : 4)
#define ARM_IDLE(m) ((void) 0)
#define ARM_CODE16(m, address) codeRead(m, address, 2)
#define ARM_CODE32(m, address) codeRead(m, address, 4)
#define ARM_JUMPED(m, pc) ((void) 0)
#define ARM_FETCH_NEEDED(m, pc, thumb) true
#define ARM_BLOCK_ADDRESS(m, address) ((address) & ~3u)
#define ARM_IRQ_LINE(m) irqLine(m)
#define ARM_IRQ_TAKEN(m, pc) ((void) 0)
#define ARM_DECODED(m, address) (&(m)->decoded[(address) >> 1 & (DECODED - 1)])
#define ARM_STEP_HOOK(m) ((void) 0)
#define ARM_STEP_TRAP(m, pc) ((void) 0)
// The vectors are at 0, where the flash answers until the program has its own in RAM there
#define ARM_VECTOR_BASE(m) (get((m)->s.iram + 0x18, 4) ? 0u : 0x08000000u)
#define ARM_CP_READ cp15Read
#define ARM_CP_WRITE cp15Write
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "arm-psr.inc"
#include "arm-flags.inc"
#include "arm-decode.inc"
#include "arm-step.inc"
#include "arm-run.inc"
#pragma GCC diagnostic pop

bool monkeyInit(struct Monkey* m, const uint8_t* rom, uint32_t romSize, enum MonkeyPads pads) {
	memset(m, 0, sizeof *m);
	m->rom = rom;
	m->romSize = romSize;
	m->pads = pads;
	m->halves = romSize == 64 << 20 && rom[romSize / 2 + 3] == 0xEA;   // a reset vector in the upper half
	m->sdramSize = m->halves ? 32 << 20 : 16 << 20;
	m->sdram = calloc(1, m->sdramSize);
	m->vram = calloc(1, MONKEY_VRAM);
	m->decoded = calloc(DECODED, sizeof *m->decoded);
	m->width = 320;
	m->height = 240;
	m->debug = getenv("MONKEY_DEBUG") != NULL;
	if (m->sdram && m->vram && m->decoded) {
		for (int i = 0; i < DECODED; i++) m->decoded[i].address = ~0u;
		return true;
	}
	monkeyFree(m);
	return false;
}

void monkeyFree(struct Monkey* m) {
	free(m->sdram);
	free(m->vram);
	free(m->decoded);
	m->decoded = NULL;
	m->sdram = m->vram = NULL;
}

void monkeyReset(struct Monkey* m) {
	memset(&m->s, 0, sizeof m->s);
	memset(m->s.sys + 0x100, 0xFF, 8);   // a port line given a 1 floats high and can be read; given a 0 it is pulled low
	if (gbaNumbers(m)) {   // the chip's own interrupt routine: to the program's, whose address is at 0x03007FFC
		static uint32_t const code[7] = {
			0xE92D500F,   // push {r0-r3, r12, lr}
			0xE59F000C,   // ldr r0, the last word
			0xE1A0E00F,   // mov lr, pc
			0xE590F000,   // ldr pc, [r0]
			0xE8BD500F,   // pop {r0-r3, r12, lr}
			0xE25EF004,   // subs pc, lr, #4
			0x03007FFC,
		};
		put(m->s.iram + 0x18, 0xEA000008, 4);   // b 0x40
		for (unsigned i = 0; i < 7; i++) put(m->s.iram + 0x40 + i * 4, code[i], 4);
	}
	pagesForget(m);
	memset(m->sdram, 0, m->sdramSize);
	memset(m->vram, 0, MONKEY_VRAM);
	m->s.cpu.mode = MODE_SUPERVISOR;
	m->s.cpu.cpsr = MODE_SUPERVISOR | PSR_I | PSR_F;
	m->s.cpu.r[15] = 0x08000000 + 4;
	monkey_stepReset(m);
}

void monkeyLoaded(struct Monkey* m) {
	monkey_Loaded(m);
	bool* const flags[] = { &m->s.hblank, &m->s.adcBusy, &m->s.clockSet, &m->s.cpu.halted };
	for (unsigned i = 0; i < sizeof flags / sizeof *flags; i++) {
		unsigned char b;
		memcpy(&b, flags[i], 1);
		*flags[i] = b != 0;
	}
	for (unsigned n = 0; n < 4; n++) {
		m->s.timerCount[n] &= 0xFFFF;
		m->s.timerPart[n] &= 0x3FF;
	}
	pagesForget(m);
	m->mixedCount = 0;
}

size_t monkeyRunFrame(struct Monkey* m, uint32_t* picture, int16_t* sound, size_t max) {
	static uint32_t* hist;
	static uint32_t printAt;   // MONKEY_PRINT=address: the text and the first arguments each time its print routine runs
	if (m->debug && !printAt) printAt = getenv("MONKEY_PRINT") ? (uint32_t) strtoul(getenv("MONKEY_PRINT"), NULL, 16) + 4 : 1;
	if (m->debug && !hist && getenv("MONKEY_HIST")) hist = calloc(1 << 22, sizeof *hist);
	for (unsigned line = 0; line < LINES; line++) {
		m->s.line = line;
		m->s.hblank = false;
		if (line == LINES_SHOWN && (m->s.io[4] & 8)) irqRaise(m, 1);
		for (int clocks = 0; clocks < CLOCKS_LINE; clocks += CLOCKS_SLICE) {
			uint32_t turn[17] = { 0 };   // the registers at the last jump back
			m->touched = true;
			for (int i = 0; i < CLOCKS_SLICE * STEPS_CLOCK; i++) {
				if (m->s.cpu.halted) {
					if (!(half(m->s.io + 0x200) & half(m->s.io + 0x202))) break;
					m->s.cpu.halted = false;
				}
				if (m->debug && m->s.cpu.r[15] == printAt) {
					char text[120];
					for (unsigned k = 0; k < sizeof text; k++) text[k] = (char) busRead(m, m->s.cpu.r[0] + k, 1);
					text[sizeof text - 1] = 0;
					fprintf(stderr, "mk: print \"%s\" %x %x %x %x from %x\n", text, m->s.cpu.r[0], m->s.cpu.r[1], m->s.cpu.r[2], m->s.cpu.r[3], m->s.cpu.r[14]);
				}
				if (m->debug) {   // the last jumps before the program starts over
					static uint32_t from[32][2], at, last;
					uint32_t const pc = m->s.cpu.r[15];
					if (pc != last + 4 && pc != last + 2) {
						from[at++ & 31][0] = last;
						from[(at - 1) & 31][1] = pc;
						if (pc == 0x08000004) {
							fprintf(stderr, "mk: over");
							for (unsigned k = 0; k < 32; k++) fprintf(stderr, " %x>%x", from[(at + k) & 31][0], from[(at + k) & 31][1]);
							fprintf(stderr, " r0 %x r1 %x r2 %x r3 %x sp %x\n", m->s.cpu.r[0], m->s.cpu.r[1], m->s.cpu.r[2], m->s.cpu.r[3], m->s.cpu.r[13]);
						}
					}
					last = pc;
				}
				if (hist) hist[m->s.cpu.r[15] >> 2 & 0x3FFFFF]++;
				uint32_t const from = m->s.cpu.r[15];
				monkey_stepInstruction(m);
				i += m->waits;
				m->waits = 0;
				if (m->s.cpu.r[15] < from) {   // a loop that comes back with nothing changed waits: on to the next slice
					if (!m->touched && turn[16] == m->s.cpu.cpsr && !memcmp(turn, m->s.cpu.r, 16 * sizeof *turn) && !irqLine(m)) break;
					memcpy(turn, m->s.cpu.r, 16 * sizeof *turn);
					turn[16] = m->s.cpu.cpsr;
					m->touched = false;
				}
			}
			timersRun(m, CLOCKS_SLICE);
			if (!m->s.hblank && clocks >= CLOCKS_LINE * 3 / 4) {
				m->s.hblank = true;
				if (m->s.io[4] & 0x10) irqRaise(m, 2);
			}
			m->s.serialBusy -= m->s.serialBusy < CLOCKS_SLICE ? m->s.serialBusy : CLOCKS_SLICE;
			m->s.padIdle += CLOCKS_SLICE;
			m->s.megaIdle += CLOCKS_SLICE;
		}
	}
	if (m->debug) {
		int loudest = 0;
		for (unsigned k = 0; k < m->mixedCount; k++) if (abs(m->mixed[k][0]) > loudest) loudest = abs(m->mixed[k][0]);
		fprintf(stderr, "mk: %u sounds up to %d, ring %x %x\n", (unsigned) m->mixedCount, loudest, get(m->s.oam + 8, 4), get(m->s.oam + 12, 4));
		fprintf(stderr, "mk: frame at %08x cpsr %08x lr %08x sp %08x\n", m->s.cpu.r[15], m->s.cpu.cpsr, m->s.cpu.r[14], m->s.cpu.r[13]);
		for (int k = 0; hist && k < 6; k++) {
			uint32_t at = 0;
			for (uint32_t j = 0; j < 1u << 22; j++) if (hist[j] > hist[at]) at = j;
			fprintf(stderr, "mk: hot %07x %u\n", at << 2, hist[at]);
			hist[at] = 0;
		}
		if (hist) memset(hist, 0, sizeof *hist << 22);
	}
	// The frame buffer, at 0x05000864's low half times 512 KB
	// 0x05000830's low bits: 1 for 16 bits a pixel, 3 for 8 through the palette, 0 for YCbCr, two pixels sharing
	// their colour (Cb, Y, Cr, Y); its size in 0x0500084C (eight pixels a count) and 0x05000824
	uint32_t const base = (uint32_t) half(m->s.palette + 0x864) << 19;
	unsigned const format = m->s.palette[0x830] & 3;
	bool const indexed = format == 3;
	m->width = (half(m->s.palette + 0x84C) + 1) * 8;
	m->height = half(m->s.palette + 0x824) + 1;
	if (m->s.palette[0x84D]) {   // an LCD's own modes: both sizes in the one register, eight pixels a count across, four down
		m->width = (m->s.palette[0x84C] + 1) * 8;
		m->height = (m->s.palette[0x84D] + 1) * 4;
	}
	if (m->width > MONKEY_WIDTH) m->width = MONKEY_WIDTH;
	if (m->height > MONKEY_HEIGHT) m->height = MONKEY_HEIGHT;
	for (unsigned y = 0; y < m->height; y++) {
		for (unsigned x = 0; x < m->width; x++) {
			uint32_t const at = y * m->width + x;
			uint8_t const* p = memAt(m, base + (indexed ? at : at * 2));
			if (p && !(format & 1)) {
				uint8_t const* const pair = memAt(m, base + (at & ~1u) * 2);
				int const l = 298 * (p[1] - 16) + 128, cb = pair[0] - 128, cr = pair[2] - 128;
				int const rgb[3] = { (l + 409 * cr) >> 8, (l - 100 * cb - 208 * cr) >> 8, (l + 516 * cb) >> 8 };
				uint32_t out = 0;
				for (int i = 0; i < 3; i++) out = out << 8 | (uint32_t) (rgb[i] < 0 ? 0 : rgb[i] > 255 ? 255 : rgb[i]);
				picture[at] = out;
				continue;
			}
			if (p && indexed) {
				uint8_t const* const entry = m->s.palette + *p * 4;   // red, green, blue, nothing
				picture[at] = (uint32_t) (entry[0] << 16 | entry[1] << 8 | entry[2]);
				continue;
			}
			unsigned const c = p ? half(p) : 0, r = c & 31, g = c >> 5 & 31, b = c >> 10 & 31;
			picture[y * m->width + x] = (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
		}
	}
	static unsigned frames;
	if (m->debug && getenv("MONKEY_DUMP") && ++frames == (unsigned) atoi(getenv("MONKEY_DUMP"))) {   // SDRAM to ./sdram
		FILE* const f = fopen("sdram", "wb");
		if (f) {
			fwrite(m->sdram, 1, m->sdramSize, f);
			fwrite(m->s.palette, 1, sizeof m->s.palette, f);
			fwrite(m->s.io, 1, sizeof m->s.io, f);
			fwrite(m->s.oam, 1, 0x1000, f);
			fclose(f);
		}
	}
	size_t const n = max < 800 ? max : 800;
	for (size_t i = 0; i < n; i++) {   // from the program's own rate
		size_t const k = m->mixedCount ? i * m->mixedCount / n : 0;
		if (m->mixedCount) memcpy(m->s.heard, m->mixed[k], sizeof m->s.heard);
		memcpy(sound + i * 2, m->s.heard, sizeof m->s.heard);
	}
	m->mixedCount = 0;
	return n;
}
