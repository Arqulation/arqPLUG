/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "w90.h"

#include "../../arqulators/cpu/arm/arm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// An ARM7TDMI at 80 MHz does some 42 million instructions a second, loads and jumps being three clocks: in eight of 12 MHz's
enum { STEPS = 28 };

enum { IRQ_SOUND = 7, IRQ_TIMER0 = 11, IRQ_TIMER1 = 12 };

static uint8_t* memAt(struct W90* m, uint32_t a) {
	if ((a & 0x7FFFFFFF) < W90_SDRAM) return m->s.sdram + (a & (W90_SDRAM - 1));   // (bit 31: past the cache)
	if (a >= 0xFFE70000 && a < 0xFFE80000) return m->s.sram + (a - 0xFFE70000);
	return NULL;
}

static bool logged(const struct W90* m, uint32_t a) {
	static uint8_t seen[1 << 16];
	static int few = -1;
	if (!m->debug) return false;
	if (few < 0) few = getenv("W90_FEW") ? atoi(getenv("W90_FEW")) : 2;
	uint8_t* const at = &seen[(a * 2654435761u ^ m->s.cpu.r[15] * 40503u) >> 8 & 0xFFFF];
	return *at < few && ++*at;
}

static uint32_t busAligned(struct W90* m, uint32_t a, int size);
static void busWrite(struct W90* m, uint32_t a, uint32_t v, int size);

// A page of the flash, as last written
static uint8_t const* nandRow(const struct W90* m, uint32_t row) {
	row &= W90_NAND_BLOCKS * 64 - 1;
	unsigned const at = m->s.nandMap[row >> 6];
	return at ? m->s.nandPool[at - 1] + (row & 63) * W90_NAND_PAGE : m->nand + (size_t) row * W90_NAND_PAGE;
}

static uint8_t nandRead(struct W90* m) {
	struct W90State* const s = &m->s;
	static const uint8_t id[4] = { 0xAD, 0xF1, 0x80, 0x1D };
	if (s->nandCmd == 0x70) return 0xC0;   // ready, and not protected
	if (s->nandCmd == 0x90) return id[s->nandAt++ & 3];
	uint32_t const row = s->nandAddr[2] | s->nandAddr[3] << 8, col = s->nandAt++;
	return col < W90_NAND_PAGE ? nandRow(m, row)[col] : 0xFF;
}

// A block to write to: its copy in the pool, NULL with no room left
static uint8_t* nandWritable(struct W90* m, uint32_t block) {
	struct W90State* const s = &m->s;
	if (!s->nandMap[block]) {
		if (s->nandUsed >= W90_NAND_POOL) {
			if (m->debug) fprintf(stderr, "w90: no room for flash block %u\n", block);
			return NULL;
		}
		memcpy(s->nandPool[s->nandUsed], nandRow(m, block * 64), W90_NAND_BLOCK);
		s->nandMap[block] = ++s->nandUsed;
	}
	return s->nandPool[s->nandMap[block] - 1];
}

static void nandCommand(struct W90* m, uint8_t v) {
	struct W90State* const s = &m->s;
	if (v == 0x30 && logged(m, 0xC0000000 + s->nandAddr[2] * 4 + s->nandAddr[3] * 1024)) fprintf(stderr, "w90: nand page %02x%02x%02x at %02x%02x\n", s->nandAddr[4], s->nandAddr[3], s->nandAddr[2], s->nandAddr[1], s->nandAddr[0]);
	if (v == 0x30 || v == 0xE0) s->nandAt = (s->nandAddr[0] | s->nandAddr[1] << 8) & 0xFFF;
	else if (v != 0x70 && v != 0x35 && v != 0x10 && v != 0xD0) s->nandFill = 0;
	uint32_t const row = (s->nandAddr[2] | s->nandAddr[3] << 8) & (W90_NAND_BLOCKS * 64 - 1);
	if (v == 0x35) memcpy(s->nandPage, nandRow(m, row), sizeof s->nandPage);   // to be written elsewhere
	if (v == 0x80) memset(s->nandPage, 0xFF, sizeof s->nandPage);
	if (v == 0x10 || v == 0xD0) {
		if (m->debug) fprintf(stderr, "w90: flash %s %04x: %02x%02x %02x%02x spare %02x%02x%02x%02x%02x%02x at %x\n", v == 0x10 ? "write" : "erase", row, s->nandPage[0], s->nandPage[1], s->nandPage[510], s->nandPage[511], s->nandPage[2048], s->nandPage[2049], s->nandPage[2050], s->nandPage[2051], s->nandPage[2052], s->nandPage[2053], s->nandAt);
		uint8_t* const p = nandWritable(m, row >> 6);
		if (p && v == 0xD0) memset(p, 0xFF, W90_NAND_BLOCK);
		else if (p) for (unsigned i = 0; i < W90_NAND_PAGE; i++) p[(row & 63) * W90_NAND_PAGE + i] &= s->nandPage[i];
	}
	if (v == 0x90) s->nandAt = 0;
	s->nandCmd = v;
}

// The panel takes the usual commands: a window of columns (2A) and rows (2B), then its pixels (2C), 5:6:5, high byte first
static void panelCommand(struct W90State* s, uint8_t v) {
	s->panelCmd = v;
	s->panelFill = 0;
	if (v == 0x29) s->panelOn = true;
	if (v == 0x28) s->panelOn = false;
	if (v == 0x2C) s->panelX = s->panelX0, s->panelY = s->panelY0;
}

static void panelData(struct W90State* s, uint8_t v) {
	if (s->panelCmd == 0x2C) {
		if (!(s->panelFill ^= 1)) {
			if (s->panelX < W90_WIDTH && s->panelY < W90_HEIGHT) s->panel[s->panelY * W90_WIDTH + s->panelX] = (uint16_t) (s->panelHigh << 8 | v);
			if (s->panelX++ >= s->panelX1) {
				s->panelX = s->panelX0;
				if (s->panelY++ >= s->panelY1) s->panelY = s->panelY0;
			}
		}
		s->panelHigh = v;
		return;
	}
	if (s->panelCmd == 0x36) s->panelTurn = v;
	if (s->panelCmd != 0x2A && s->panelCmd != 0x2B) return;
	if (s->panelFill < 4) s->panelArg[s->panelFill++] = v;
	if (s->panelFill != 4) return;
	uint16_t const from = (uint16_t) (s->panelArg[0] << 8 | s->panelArg[1]), to = (uint16_t) (s->panelArg[2] << 8 | s->panelArg[3]);
	if (s->panelCmd == 0x2A) s->panelX0 = from, s->panelX1 = to;
	else s->panelY0 = from, s->panelY1 = to;
}

static uint8_t busAnswer(struct W90State* s) {
	uint8_t const v = s->busDevice == 0xDC ? s->sensor[s->busReg] : 0;
	s->busReg++;
	return v;
}

// The bus: a byte, high bit first, then the other side's answer (low: taken)
static void busLines(struct W90State* s, bool data, bool clock) {
	if (clock && s->busClock && data != s->busData) {   // the data moving with the clock high: a start, or a stop
		s->busOn = !data;
		s->busSending = false;
		s->busBits = s->busCount = 0;
		s->busOut = 1;
	} else if (s->busOn && clock && !s->busClock) {
		if (s->busBits < 8) s->busByte = (uint8_t) (s->busByte << 1 | data);
		else if (s->busSending && data) s->busOn = false;   // no more, please
		s->busBits++;
	} else if (s->busOn && !clock && s->busClock) {
		if (s->busBits == 8) {
			s->busOut = 1;
			if (!s->busSending) {
				uint8_t const v = s->busByte;
				if (s->busCount == 0) s->busDevice = v;
				else if (s->busCount == 1) s->busReg = v;
				else if (s->busDevice == 0xDC) s->sensor[s->busReg++] = v;
				if (s->busCount < 3) s->busCount++;
				s->busOut = (s->busDevice & 0xFE) != 0xDC && (s->busDevice & 0xFE) != 0xB0;
			}
		} else if (s->busBits >= 9) {
			s->busBits = 0;
			s->busOut = 1;
			if (s->busCount == 1 && (s->busDevice & 1)) s->busSending = true, s->busDevice &= 0xFE;
			if (s->busSending) s->busByte = busAnswer(s);
		}
		if (s->busSending && s->busBits < 8) s->busOut = s->busByte >> (7 - s->busBits) & 1;
	}
	s->busData = data;
	s->busClock = clock;
}

// A port's pins (its registers: what it drives, the pulls, the levels, and the pins)
static uint32_t pinsRead(struct W90* m, uint32_t port) {
	uint32_t const drive = *w90RegAt(m, port), out = *w90RegAt(m, port + 8);
	uint32_t v = (out & drive) | (0xFFFF & ~drive);
	if (port == 0xFFF84020) {
		for (unsigned r = 0; r < 5; r++) {   // the key matrix: a row (pins 5-9) driven low takes its keys' columns (2-4) down
			if (drive >> (5 + r) & ~out >> (5 + r) & 1) v &= ~((m->keys >> (3 * r) & 7) << 2);
		}
		if (!m->s.busOut) v &= ~0x400u;
	}
	return v;
}

static uint32_t ioRead(struct W90* m, uint32_t a, int size) {
	if (a >> 28 == 0xC) return (a & 15) == 0 ? nandRead(m) : 0;
	uint32_t v = *w90RegAt(m, a);
	uint32_t const active = m->s.irqLines & m->s.irqMask;
	switch (a & ~3u) {
	case 0xFFF02004: v = 0; break;   // the cache's command: done at once
	case 0xFFF8400C: case 0xFFF8401C: case 0xFFF8402C: case 0xFFF8403C: v = pinsRead(m, a & ~15u); break;
	case 0xFFF81010: case 0xFFF81014:
		v = m->s.timerCount[(a >> 2) & 1];
		if (m->s.waitAt == m->s.cpu.r[15]) m->s.wait = 8;   // round a loop that only waits for it: let it move
		m->s.waitAt = m->s.cpu.r[15];
		return v;
	case 0xFFF81018: v = m->s.timerDone; break;
	case 0xFFF83100: v = m->s.irqLines; break;
	case 0xFFF83108: v = active; break;
	case 0xFFF8310C: case 0xFFF83110: v = active ? (uint32_t) __builtin_ctz(active) : 0; break;
	case 0xFFF83114: v = m->s.irqMask; break;
	default: break;
	}
	v >>= (a & 3) * 8;
	if (size < 4) v &= size == 2 ? 0xFFFF : 0xFF;
	m->s.waitAt = 0;
	if (logged(m, a)) fprintf(stderr, "w90: read%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
	return v;
}

// The two channels that copy memory, at FFF03000 and FFF03020: control, source, destination and a count of units (control
// bits 12-13: a byte, a halfword or a word). Bit 0 lets it, bit 16 starts it, and bit 18 says it's done
static void copyRun(struct W90* m, uint32_t base) {
	uint32_t* const c = w90RegAt(m, base);
	uint32_t const unit = 1u << (*c >> 12 & 3), way = *c >> 4 & 3, fixed = *c >> 6 & 3;
	uint32_t from = *w90RegAt(m, base + 4), to = *w90RegAt(m, base + 8), n = *w90RegAt(m, base + 12) & 0xFFFFFF;
	if (m->debug) fprintf(stderr, "w90: copy %08x: %08x to %08x, %x of %u\n", *c, from, to, n, unit);
	if (*c & 0x200) n *= 4;   // bursts of four
	for (; n && unit < 8; n--) {
		busWrite(m, to, busAligned(m, from & ~(unit - 1), (int) unit), (int) unit);
		if (!(fixed & 2)) from += way & 2 ? 0u - unit : unit;
		if (!(fixed & 1)) to += way & 1 ? 0u - unit : unit;
	}
	*c = (*c & ~0x10000u) | 0x40000;
}

static void ioWrite(struct W90* m, uint32_t a, uint32_t v, int size) {
	struct W90State* const s = &m->s;
	if (a >> 28 == 0xC) {
		if ((a & 15) == 4) nandCommand(m, (uint8_t) v);
		else if ((a & 15) == 8) {
			unsigned const at = s->nandCmd == 0x60 ? 2 + s->nandFill : s->nandFill;
			if (at < 5) s->nandAddr[at] = (uint8_t) v, s->nandFill++;
			s->nandAt = (s->nandAddr[0] | s->nandAddr[1] << 8) & 0xFFF;
		} else if ((a & 15) == 0 && (s->nandCmd == 0x80 || s->nandCmd == 0x85) && s->nandAt < W90_NAND_PAGE) {
			s->nandPage[s->nandAt++] = (uint8_t) v;
		}
		return;
	}
	if ((a & 0xFFFF0000) == 0x50000000) {   // the panel's two ports: a command, and its data
		if (a & 0xC000) panelData(s, (uint8_t) v);
		else panelCommand(s, (uint8_t) v);
		return;
	}
	m->s.waitAt = 0;
	if (logged(m, a)) fprintf(stderr, "w90: write%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
	uint32_t* const r = w90RegAt(m, a);
	uint32_t const was = *r;
	if (size < 4) {
		uint32_t const mask = (size == 2 ? 0xFFFFu : 0xFFu) << (a & 3) * 8;
		v = (*r & ~mask) | (v << (a & 3) * 8 & mask);
	}
	*r = v;
	switch (a & ~3u) {
	case 0xFFF81000: case 0xFFF81004: if (v >> 30 & 1) s->timerCount[(a >> 2) & 1] = *w90RegAt(m, a + 8); break;
	case 0xFFF81008: case 0xFFF8100C: s->timerCount[(a >> 2) & 1] = v; break;
	case 0xFFF0A00C:   // halves played: written 0 to clear
		*r = (*r & ~3u) | (was & v & 3);
		if (!(*r & 3)) s->irqLines &= ~(1u << IRQ_SOUND);
		break;
	case 0xFFF84020: case 0xFFF84028: {
		uint32_t const drive = *w90RegAt(m, 0xFFF84020), out = *w90RegAt(m, 0xFFF84028), lines = out | ~drive;
		busLines(s, lines >> 10 & 1, lines >> 11 & 1);
		break;
	}
	case 0xFFF04000: if (v & 1) w90Compose(m, v); break;
	case 0xFFF07008: *r = v & was; break;   // the camera's
	case 0xFFF06008:   // the frame's status: the same way
		*r = (*r & ~7u) | (was & v & 7);
		break;
	case 0xFFF0A000:
		if (!(v & 1)) s->soundAt = 0;
		break;
	case 0xFFF81018:
		s->timerDone &= ~v;
		if (v & 1) s->irqLines &= ~(1u << IRQ_TIMER0);
		if (v & 2) s->irqLines &= ~(1u << IRQ_TIMER1);
		break;
	case 0xFFF03000: case 0xFFF03020: if ((v & 0x10001) == 0x10001) copyRun(m, a & ~3u); break;
	case 0xFFF83120: s->irqMask |= v; break;
	case 0xFFF83124: s->irqMask &= ~v; break;
	default: break;
	}
}

static uint32_t busAligned(struct W90* m, uint32_t a, int size) {
	uint8_t const* const p = memAt(m, a);
	// The chip's own ROM, which isn't in the dump. The program calls it by SWI for a sprite's scale worked out for the
	// graphics, which here take it from the scale itself: a return will do
	if (a >> 28 == 6) return 0xE1B0F00E;   // movs pc, lr
	if (!p) return ioRead(m, a, size);
	if (size == 4) {
		uint32_t v;
		memcpy(&v, p, 4);
		return v;
	}
	return size == 2 ? (uint32_t) (p[0] | p[1] << 8) : *p;
}

// An ARM7 turns a word (or halfword) at an odd address round, so that the byte asked for comes lowest
static uint32_t busRead(struct W90* m, uint32_t a, int size) {
	unsigned const by = (a & (uint32_t) (size - 1)) * 8;
	uint32_t const v = busAligned(m, a & ~(uint32_t) (size - 1), size);
	return by ? v >> by | v << (32 - by) : v;
}

static void busWrite(struct W90* m, uint32_t a, uint32_t v, int size) {
	a &= ~(uint32_t) (size - 1);
	uint8_t* const p = memAt(m, a);
	if (!p) ioWrite(m, a, v, size);
	else memcpy(p, &v, (size_t) size);
}

static bool irqLine(const struct W90* m) {
	return m->s.irqLines & m->s.irqMask;
}

enum { W90_DECODED = 1 << 14 };
static struct Inst decoded[W90_DECODED];   // instructions as last decoded, by address

#define ARM_CTX struct W90*
#define ARM_CPU_TYPE struct W90Cpu
#define ARM_CPU(m) (&(m)->s.cpu)
#define ARM(name) w90_##name
#define ARM_READ(m, address, size, seq) busRead(m, address, size)
#define ARM_WRITE(m, address, value, size, seq) busWrite(m, address, value, size)
#define ARM_FETCH(m, address, thumb) busRead(m, address, (thumb) ? 2 : 4)
#define ARM_IDLE(m) ((void) 0)
#define ARM_CODE16(m, address) busRead(m, address, 2)
#define ARM_CODE32(m, address) busRead(m, address, 4)
#define ARM_JUMPED(m, pc) ((void) 0)
#define ARM_FETCH_NEEDED(m, pc, thumb) true
#define ARM_BLOCK_ADDRESS(m, address) ((address) & ~3u)
#define ARM_IRQ_LINE(m) irqLine(m)
#define ARM_IRQ_TAKEN(m, pc) ((void) 0)
#define ARM_STEP_HOOK(m) ((void) 0)
#define ARM_STEP_TRAP(m, pc) ((void) 0)
#define ARM_DECODED(m, address) (&decoded[(address) >> 1 & (W90_DECODED - 1)])
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../arqulators/cpu/arm/arm-psr.inc"
#include "../../arqulators/cpu/arm/arm-flags.inc"
#include "../../arqulators/cpu/arm/arm-decode.inc"
#include "../../arqulators/cpu/arm/arm-step.inc"
#include "../../arqulators/cpu/arm/arm-run.inc"
#pragma GCC diagnostic pop

// The timers count a 12 MHz crystal down, divided by the control's low byte plus 1
static void timersRun(struct W90* m, uint32_t clocks) {
	for (unsigned t = 0; t < 2; t++) {
		uint32_t const c = *w90RegAt(m, 0xFFF81000 + 4 * t), from = *w90RegAt(m, 0xFFF81008 + 4 * t);
		if (!(c >> 30 & 1) || !from) continue;
		uint32_t const by = (c & 0xFF) + 1;
		m->s.timerPart[t] += clocks;
		for (; m->s.timerPart[t] >= by; m->s.timerPart[t] -= by) {
			if (m->s.timerCount[t] > 1) {
				m->s.timerCount[t]--;
				continue;
			}
			m->s.timerCount[t] = from;
			m->s.timerDone |= 1u << t;
			if (c >> 29 & 1) m->s.irqLines |= 1u << (IRQ_TIMER0 + t);
		}
	}
}

// The sound: a buffer (FFF0A010) played round to its end (FFF0A018), with an interrupt past its half (FFF0A014) and at the end
static void soundRun(struct W90* m, uint32_t clocks) {
	struct W90State* const s = &m->s;
	s->soundOut += clocks * W90_SOUND_TWICE;
	bool const on = *w90RegAt(m, 0xFFF0A000) & 1;
	uint32_t* const status = w90RegAt(m, 0xFFF0A00C);
	uint32_t const from = *w90RegAt(m, 0xFFF0A010), half = *w90RegAt(m, 0xFFF0A014), end = *w90RegAt(m, 0xFFF0A018);
	uint32_t const by = (*w90RegAt(m, 0xFFF00014) & 0x3FF) + 1;
	if (on && end > from) {
		s->soundPart += clocks;
		if (s->soundPart * 4 >= 25 * by) {   // (12288 a second asked for with 157: 1.92 MHz divided)
			s->soundPart = (s->soundPart * 4 - 25 * by) / 4;
			s->soundLast = (int16_t) busAligned(m, from + s->soundAt, 2);
			s->soundAt += 2;
			if (from + s->soundAt == half) *status |= 1;
			if (from + s->soundAt >= end) *status |= 2, s->soundAt = 0;
			if (*status & (*status >> 16) & 3) s->irqLines |= 1u << IRQ_SOUND;
		}
	}
	while (s->soundOut >= 24000000) {
		s->soundOut -= 24000000;
		if (m->soundFrames < m->soundMax) {
			m->sound[m->soundFrames * 2] = m->sound[m->soundFrames * 2 + 1] = on ? s->soundLast : 0;
			m->soundFrames++;
		}
	}
}

bool w90Init(struct W90* m, uint8_t const* nand, size_t nandSize) {
	memset(m, 0, sizeof *m);
	if (!nand || nandSize != (size_t) W90_NAND_BLOCKS * W90_NAND_BLOCK) return false;
	m->nand = nand;
	m->nandSize = nandSize;
	m->debug = getenv("W90_DEBUG") != NULL;
	w90Reset(m);
	return true;
}

void w90Reset(struct W90* m) {
	memset(&m->s, 0, sizeof m->s);
	// The chip's own ROM reads the first block's program into its RAM and starts it with where it was
	for (unsigned p = 0; p < 8; p++) memcpy(m->s.sram + 0xA000 + p * 2048, m->nand + p * W90_NAND_PAGE, 2048);
	m->s.busOut = m->s.busData = m->s.busClock = 1;
	w90_cpuWriteCpsr(m, PSR_I | PSR_F | MODE_SUPERVISOR);
	m->s.cpu.irqMasked = true;
	w90_stepReset(m);
	m->s.cpu.r[15] = 0xFFE7A000;
	w90_stepReload(m);
}

static uint32_t rgb(uint32_t r, uint32_t g, uint32_t b) {   // of 31, 63 and 31
	return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

// The picture: the panel as the program filled it, or once the display unit runs, what that last drew
static void draw(struct W90* m, uint32_t* picture) {
	for (unsigned i = 0; i < W90_WIDTH * W90_HEIGHT; i++) {
		uint32_t const c = m->s.composed ? m->s.shown[i] : m->s.panelOn ? m->s.panel[i] : 0;
		picture[i] = m->s.composed ? rgb(c >> 10 & 31, (c >> 5 & 31) * 63 / 31, c & 31) : rgb(c >> 11, c >> 5 & 63, c & 31);
	}
}

// The camera's frame: what the sensor sends (FFF07020) made smaller by FFF07024's fractions, the next going where it's told by
// then. Nothing is in front of it: a plain grey picture, lighter towards the top
static void cameraFrame(struct W90* m) {
	if (!(*w90RegAt(m, 0xFFF07000) & 1)) return;
	uint32_t const size = *w90RegAt(m, 0xFFF07020), scale = *w90RegAt(m, 0xFFF07024);
	uint32_t const acrossBy = scale & 0xFF, downBy = scale >> 16 & 0xFF, to = *w90RegAt(m, 0xFFF0700C);
	uint32_t const wide = (size & 0xFFFF) * (scale >> 8 & 0xFF) / (acrossBy ? acrossBy : 1), high = (size >> 16) * (scale >> 24) / (downBy ? downBy : 1);
	*w90RegAt(m, 0xFFF07010) = to;
	*w90RegAt(m, 0xFFF07008) |= 1;
	if (wide > 640 || high > 480) return;
	for (uint32_t y = 0; y < high; y++) {
		uint32_t const luma = 200 - 120 * y / high, g = luma >> 3;
		// Made smaller for the screen it is 1:5:5:5; whole, to be kept as a photo, brightness and colour in turn
		uint32_t const v = acrossBy > 1 ? g << 10 | g << 5 | g : 0x8000 | luma;
		for (uint32_t x = 0; x < wide; x++) busWrite(m, to + (y * wide + x) * 2, v, 2);
	}
}

// The keys: up, menu, down, left, right, the shutter, choose, and three that belong to the camera
void w90Buttons(struct W90* m, uint16_t buttons) {
	static const uint8_t keys[12] = { 0, 3, 6, 9, 13, 2, 12, 14, 1, 7, 2, 12 };   // from PLUG_UP on (src/plug.h)
	m->keys = 0;
	for (unsigned i = 0; i < 12; i++) if (buttons >> i & 1) m->keys |= 1u << keys[i];
}

size_t w90RunFrame(struct W90* m, uint32_t* picture, int16_t* sound, size_t max) {
	static uint32_t* hist;
	static uint32_t stopAt, stops;
	if (m->debug && !hist) {
		hist = calloc(1 << 20, sizeof *hist);
		stopAt = getenv("W90_STOP") ? (uint32_t) strtoul(getenv("W90_STOP"), NULL, 0) : ~0u;
	}
	m->sound = sound;
	m->soundFrames = 0;
	m->soundMax = max;
	for (unsigned i = 0; i < 200000 / 8; i++) {   // 12 MHz at 60 frames a second, eight of its clocks at a time
		if (m->s.wait) m->s.wait--;
		for (unsigned k = 0; k < STEPS && !m->s.wait; k++) {
			if (hist) {
				uint32_t const pc = m->s.cpu.r[15];
				hist[pc >> 4 & 0xFFFFF]++;
				// The last jumps, for when it runs off
				static uint32_t from[256], to[256], last;
				static unsigned jumps;
				if (pc - last + 0x80 > 0x100) from[jumps & 255] = last - 4, to[jumps++ & 255] = pc - 4;
				last = pc;
				if ((!memAt(m, pc) && pc >> 28 != 6) || (pc - 4 == stopAt && !stops)) {
					fprintf(stderr, "w90: frame %u at %08x, jumps", m->frames, pc);
					for (unsigned j = 0; j < 256; j++) fprintf(stderr, " %x>%x", from[(jumps + j) & 255], to[(jumps + j) & 255]);
					fprintf(stderr, "\n");
					if (!memAt(m, pc) && pc >> 28 != 6) exit(3);
				}
				if (pc - 4 == stopAt && stops++ < 40) {
					fprintf(stderr, "w90: stop frame %u regs", m->frames);
					for (int r = 0; r < 16; r++) fprintf(stderr, " %08x", m->s.cpu.r[r]);
					fprintf(stderr, " cpsr %08x banks", m->s.cpu.cpsr);
					for (int r = 0; r < 6; r++) fprintf(stderr, " %08x", m->s.cpu.bank[r][0]);
					fprintf(stderr, " stack");
					for (int r = 0; r < 16; r++) fprintf(stderr, " %08x", busRead(m, m->s.cpu.r[13] + 4 * r, 4));
					fprintf(stderr, "\n");
				}
			}
			w90_stepInstruction(m);
		}
		timersRun(m, 8);
		soundRun(m, 8);
	}
	*w90RegAt(m, 0xFFF06008) |= 6;   // a picture done
	*w90RegAt(m, 0xFFF04008) |= 0x1000;
	cameraFrame(m);
	m->frames++;
	if (m->debug && m->frames % 60 == 0) {
		fprintf(stderr, "w90: frame %u pc %08x cpsr %08x lr %08x hot", m->frames, m->s.cpu.r[15], m->s.cpu.cpsr, m->s.cpu.r[14]);
		for (int k = 0; k < 14; k++) {
			uint32_t best = 0, at = 0;
			for (uint32_t j = 0; j < 1u << 20; j++) if (hist[j] > best) best = hist[j], at = j;
			fprintf(stderr, " %05x0:%u", at, best);
			hist[at] = 0;
		}
		fprintf(stderr, "\n");
		memset(hist, 0, (1u << 20) * sizeof *hist);
	}
	draw(m, picture);
	if (m->debug && m->frames % 300 == 0) {
		fprintf(stderr, "w90: display");
		for (uint32_t a = 0xFFF04000; a < 0xFFF04100; a += 4) if (*w90RegAt(m, a)) fprintf(stderr, " %02x:%x", a & 0xFF, *w90RegAt(m, a));
		fprintf(stderr, "\n");
	}
	return m->soundFrames;
}
