/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "trkfldch.h"
#include "../plug.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The frame: 262 lines of 1272 clocks at 20 MHz, 60 a second; the picture is the first 240
enum { LINES = 262, LINE_CLOCKS = 1272, VISIBLE_LINES = 240, WIDTH = 320 };

// Interrupt sources, by their handler's place in the table at the start of the ROM (2 bytes each)
enum {
	SRC_LINE20 = 10,   // the handler at 0x14
	SRC_TIMER = 12,    // at 0x18
	SRC_VBLANK = 3,    // at 0x06
};

static struct Trk* cur;
static bool vectoring;   // the 65816 is reading an interrupt's vector

static uint8_t inputs(const struct Trk* m, unsigned which);

// ---- The bus

static uint8_t ioRead(struct Trk* m, uint16_t a) {
	struct TrkState* const s = &m->s;
	unsigned const r = a & 0xFF;
	uint8_t v = s->regs[r];
	switch (r) {
	case 0x00: v = (uint8_t) s->pending; break;
	case 0x01: v = (uint8_t) (s->pending >> 8); break;
	case 0x04: v |= 0x80; break;   // the upload port is ready
	case 0x05: v |= 0x20; break;   // the DMA unit is done
	case 0x65: case 0x66: v = 0; break;   // what is left of a DMA: done at once
	case 0x70: v = inputs(m, 0); break;
	case 0x73: v = m->ports == plugNameCrc("senspid", 7) ? s->regs[r] : inputs(m, 1); break;
	case 0x77:
		v = inputs(m, 2);
		if (m->ports == plugNameCrc("senspid", 7)) {
			// A sound chip that only takes commands: picked by pin 2 low, a bit on pin 0 as pin 1 falls, and pin 4 its answer
			v = (uint8_t) ((s->regs[r] & ~0x10) | (!(s->regs[r] & 4) && !(s->regs[r] & 2) ? 0 : 0x10));
		}
		break;
	case 0x7B: v = inputs(m, 3); break;
	default: break;
	}
	if (m->debug) fprintf(stderr, "trk: io read %04x = %02x at %06x line %u\n", a, v, s->cpu.pc.d, s->line);
	return v;
}

static uint8_t busRead(struct Trk* m, uint32_t a);
static void busWrite(struct Trk* m, uint32_t a, uint8_t v);

// The DMA unit: length bytes from a 24-bit source to a 16-bit destination in bank 0, each side going on
// a byte at a time for its count plus one bytes, then on by its step
static void dmaRun(struct Trk* m) {
	uint8_t const* const d = m->s.regs + 0x60;
	uint32_t const src = (uint32_t) d[0] | (uint32_t) d[1] << 8 | (uint32_t) d[2] << 16;
	uint16_t const dst = (uint16_t) (d[3] | d[4] << 8), length = (uint16_t) (d[5] | d[6] << 8);
	uint16_t const readStep = (uint16_t) (d[7] | d[8] << 8), writeStep = (uint16_t) (d[11] | d[12] << 8);
	uint32_t ro = 0, wo = 0;
	int rleft = d[9], wleft = d[13];
	if (m->debug) fprintf(stderr, "trk: dma %06x -> %04x x%u steps %u/%u %u/%u at line %u\n", src, dst, length, readStep, d[9], writeStep, d[13], m->s.line);
	for (unsigned i = 0; i < length; i++) {
		uint8_t const v = busRead(m, (src + ro) & 0xFFFFFF);
		if (--rleft < 0) { rleft = d[9]; ro += readStep; } else ro++;
		busWrite(m, (uint16_t) (dst + wo), v);
		if (--wleft < 0) { wleft = d[13]; wo += writeStep; } else wo++;
	}
}

static void ioWrite(struct Trk* m, uint16_t a, uint8_t v) {
	struct TrkState* const s = &m->s;
	unsigned const r = a & 0xFF;
	if (m->debug) fprintf(stderr, "trk: io write %04x = %02x at %06x line %u\n", a, v, s->cpu.pc.d, s->line);
	switch (r) {
	case 0x00: s->pending &= (uint16_t) ~v; break;          // a handler writes its bit to acknowledge it
	case 0x01: s->pending &= (uint16_t) ~(v << 8); break;
	case 0x73:
		if (m->ports == plugNameCrc("senspid", 7)) {   // its mat's latch on pin 2 and clock on pin 0
			if (s->regs[r] & ~v & 4) s->serialAt = 0;
			else if (s->regs[r] & ~v & 1) s->serialAt++;
			break;
		}
		s->regs[r] = v;
		if (v == 3) s->serialAt = 0;
		else s->serialAt++;
		return;
	default: break;
	}
	s->regs[r] = v;
	if (r == 0x65) dmaRun(m);
}

static uint8_t busRead(struct Trk* m, uint32_t a) {
	if (vectoring && (a & 0xFFFFE0) == 0x00FFE0) {
		unsigned const o = a & 0x1F;
		// NMI's vector is the handler of the source being taken
		if ((o & ~1u) == 0x0A || (o & ~1u) == 0x1A) {
			unsigned const at = m->s.source * 2u + (o & 1);
			return at < m->romSize ? m->rom[at] : 0;
		}
		return o < m->romSize ? m->rom[o] : 0;
	}
	if (a < 0x8000) {
		if (a < 0x4000) return m->s.ram[a];
		if (a >= 0x6800 && a < 0x6D00) return m->s.sprites[a - 0x6800];
		if (a >= 0x7000 && a < 0x7300) return m->s.palette[a - 0x7000];
		if (a >= 0x7800 && a < 0x7900) return ioRead(m, (uint16_t) a);
		if (m->debug) fprintf(stderr, "trk: unmapped read %06x at %06x\n", a, m->s.cpu.pc.d);
		return 0;
	}
	uint32_t const o = a - 0x8000;
	return o < m->romSize ? m->rom[o] : 0;
}

static void busWrite(struct Trk* m, uint32_t a, uint8_t v) {
	if (a >= 0x8000) return;
	if (a < 0x4000) m->s.ram[a] = v;
	else if (a >= 0x6800 && a < 0x6D00) m->s.sprites[a - 0x6800] = v;
	else if (a >= 0x7000 && a < 0x7300) m->s.palette[a - 0x7000] = v;
	else if (a >= 0x7800 && a < 0x7900) ioWrite(m, (uint16_t) a, v);
	else if (m->debug) fprintf(stderr, "trk: unmapped write %06x = %02x at %06x\n", a, v, m->s.cpu.pc.d);
}

// ---- Time

static void raise(struct Trk* m, unsigned source) {
	m->s.pending |= (uint16_t) (1u << source);
	m->s.source = (uint8_t) source;
	m->s.nmiPending = true;
}

static void startLine(struct Trk* m) {
	struct TrkState* const s = &m->s;
	if (s->line == VISIBLE_LINES) raise(m, SRC_VBLANK);
	if (s->line == 20) raise(m, SRC_LINE20);
	if (s->line >= 80 && s->line < 120 && !(s->line & 1)) raise(m, SRC_TIMER);
}

static inline void tick(struct Trk* m) {
	if (++m->s.clock >= LINE_CLOCKS) {
		m->s.clock = 0;
		if (++m->s.line >= LINES) m->s.line = 0;
		startLine(m);
	}
}

// ---- The 65816

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef int16_t s16;
typedef int8_t s8;
typedef uint64_t u64;
#define Reg16 TrkReg16
#define Reg24 TrkReg24
#define R (cur->s.cpu)
static inline u8 read(u32 a) {
	tick(cur);
	return busRead(cur, a & 0xFFFFFF);
}
static inline void write(u32 a, u8 v) {
	tick(cur);
	busWrite(cur, a & 0xFFFFFF, v);
}
static inline void idle(void) {
	tick(cur);
}
static inline void lastCycle(void) {
}
static inline bool interruptPending(void) {
	return cur->s.nmiPending;
}
#include "w65816.inc"

static void cpuStep(struct Trk* m) {
	if (R.stp) {
		idle();
		return;
	}
	if (m->s.nmiPending) {
		m->s.nmiPending = false;
		R.wai = false;
		R.vector = R.e ? 0xfffa : 0xffea;
		vectoring = true;
		interrupt();
		vectoring = false;
		return;
	}
	if (R.wai) {
		idle();
		return;
	}
	instruction();
}
#undef R
#undef PC
#undef A
#undef X
#undef Y
#undef Z
#undef S
#undef D
#undef B
#undef CF
#undef ZF
#undef IF
#undef DF
#undef XF
#undef MF
#undef VF
#undef NF
#undef EF
#undef U
#undef V
#undef W

// ---- Inputs

// Each board's buttons on the input ports at 0x7870, 0x7873, 0x7877 and 0x787B, low while held
struct TrkPad {
	const char* ports;
	uint16_t bits[4][8];
};
static const struct TrkPad pads[] = {
	{ "trkfldch", { { 0, 0, 0, 0, PLUG_RIGHT, PLUG_LEFT, PLUG_A, 0 } } },
	{ "konsb", { { PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, 0, 0, PLUG_A, 0 } } },
	{ "my1stddr", { { 0, PLUG_A, PLUG_RIGHT, PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_B, 0 } } },
	{ "abl4play", { { PLUG_START, PLUG_SELECT, PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, PLUG_A, PLUG_B } } },   // players 2-4 unplugged
	{ "shtscore", { { PLUG_START, PLUG_SELECT | PLUG_DOWN, 0, PLUG_A | PLUG_B } } },   // start, move down the menu, kick
};

static uint8_t inputs(const struct Trk* m, unsigned which) {
	if (m->ports == plugNameCrc("lexi", 4)) {
		// A serial pad: bit n of its word on each read, n counted by writes to 0x7873 (3 starts again)
		static const uint16_t bits[18] = { [3] = PLUG_A, [5] = PLUG_B, [7] = PLUG_X, [9] = PLUG_Y, [11] = PLUG_UP, [13] = PLUG_DOWN, [15] = PLUG_LEFT, [17] = PLUG_RIGHT };
		unsigned const n = m->s.serialAt;
		return which == 0 ? (uint8_t) (n < 18 && (m->buttons & bits[n]) ? 0 : 1) : 0xFF;
	}
	if (m->ports == plugNameCrc("senspid", 7)) {
		static const uint16_t bits[8] = { PLUG_A, PLUG_B, PLUG_SELECT, PLUG_START, PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT };
		unsigned const n = m->s.serialAt - 1u;   // one on each clock after the latch
		return which == 0 && n < 8 && (m->buttons & bits[n]) ? 0xFE : 0xFF;
	}
	for (size_t i = 0; i < sizeof pads / sizeof *pads; i++) {
		if (plugNameCrc(pads[i].ports, strlen(pads[i].ports)) != m->ports) continue;
		uint8_t v = 0xFF;
		for (int b = 0; b < 8; b++) {
			if (pads[i].bits[which][b] && (m->buttons & pads[i].bits[which][b])) v &= (uint8_t) ~(1u << b);
		}
		return v;
	}
	return 0xFF;
}

// ---- The picture

static void colours(struct Trk* m) {
	for (int i = 0; i < 256; i++) {
		double const u = m->s.palette[i] - 128.0, y = m->s.palette[0x100 + i], v = m->s.palette[0x200 + i] - 128.0;
		double c[3] = { y + 1.402 * v, y - 0.344 * u - 0.714 * v, y + 1.772 * u };
		uint32_t rgb = 0;
		for (int k = 0; k < 3; k++) {
			int const x = c[k] < 0 ? 0 : c[k] > 255 ? 255 : (int) c[k];
			rgb = rgb << 8 | (uint32_t) x;
		}
		m->colours[i] = rgb;
	}
}

// A pixel of a tile: bpp/2 16-bit little-endian words a row for each 8 pixels, word k holding bits 2k+1
// and 2k of each pixel, the leftmost in its top two bits
static unsigned tilePixel(struct Trk* m, uint32_t at, unsigned bpp, unsigned width, unsigned x, unsigned y) {
	unsigned const words = bpp / 2, groups = width / 8;
	uint32_t const row = at + (uint32_t) (y * groups * words * 2);
	unsigned value = 0;
	for (unsigned k = 0; k < words; k++) {
		uint32_t const w = row + (uint32_t) ((k * groups + x / 8) * 2);
		uint16_t const word = (uint16_t) (busRead(m, w & 0xFFFFFF) | busRead(m, (w + 1) & 0xFFFFFF) << 8);
		value |= (unsigned) (word >> (14 - 2 * (x & 7)) & 3) << (2 * k);
	}
	return value;
}

// A scroll register pair: the high byte a tile, bits 7-5 of the low byte the pixel within it
static unsigned scrollOf(const uint8_t* r) {
	return (unsigned) r[1] * 8 + (r[0] >> 5);
}

// The map is 41 by 30 tiles, and wraps both ways. Layer 0's screen is cut into three bands of tile rows,
// each with its own horizontal scroll: rows above the register at +0 use +6, rows from there to the one
// at +1 use +8, and rows from the one at +1 to the one at +2 use +10 (a split-screen race uses the first
// two, a whole-screen event the third). Its vertical scroll is at +0x10. Layer 1 scrolls (by +8 and
// +0x10) only inside its window: rows +1 to +2, columns +4 to +5.
static void drawLayer(struct Trk* m, uint8_t* pens, unsigned which) {
	struct TrkState* const s = &m->s;
	uint8_t const* const r = s->regs + (which ? 0x32 : 0x20);
	bool const deep = s->regs[0x10] & 1;   // 8 bits a pixel, else 6
	unsigned const bpp = deep ? 8 : 6, tileBytes = deep ? 64 : 48;
	uint32_t const map = (uint32_t) s->regs[0x54 + which] << 8;
	uint32_t const bank = s->regs[which ? 0x13 : 0x11];
	unsigned const ys = scrollOf(r + 0x10);
	for (unsigned py = 0; py < VISIBLE_LINES; py++) {
		unsigned const row = py / 8;
		unsigned xs = 0, yy = py;
		if (!which) {
			if (row < r[0]) xs = scrollOf(r + 6);
			else if (row < r[1]) xs = scrollOf(r + 8);
			else if (row < r[2]) xs = scrollOf(r + 10);
			yy = py + ys;
		}
		for (unsigned px = 0; px < WIDTH; px++) {
			unsigned x = px + xs, y = yy;
			if (which && row >= r[1] && row < r[2] && px / 8 >= r[4] && px / 8 < r[5]) {
				x = px + scrollOf(r + 8);
				y = py + ys;
			}
			x %= 41 * 8;
			y %= 30 * 8;
			uint32_t const e = map + ((y / 8) * 41 + x / 8) * 2;
			uint16_t const t = (uint16_t) (busRead(m, e) | busRead(m, e + 1) << 8);
			bool const flip = t & 0x8000;
			uint32_t const at = (bank * 0x2000 + (t & 0x1FFF)) * tileBytes;
			unsigned const c = tilePixel(m, at, bpp, 8, flip ? 7 - (x & 7) : x & 7, y & 7);
			if (c) pens[py * WIDTH + px] = (uint8_t) ((deep ? 0 : (t >> 13 & 3) * 64) + c);
		}
	}
}

static void drawSprites(struct Trk* m, uint8_t* pens, unsigned priority) {
	struct TrkState* const s = &m->s;
	bool const deep = s->regs[0x10] & 1;
	unsigned const bpp = deep ? 8 : 6, tileBytes = deep ? 256 : 192;
	uint32_t const bank = s->regs[0x15];
	for (int i = 0x500 - 5; i >= 0; i -= 5) {
		uint8_t const* const e = s->sprites + i;
		if ((e[4] >> 5 & 1) != priority) continue;
		unsigned tile = e[2] | (e[4] & 4 ? 0x100 : 0) | (e[0] & 4 ? 0x200 : 0) | (e[0] & 8 ? 0x400 : 0);
		int const x = (e[3] | (e[4] & 1) << 8) - 16;
		int const y = (e[1] | (e[0] & 1) << 8) - 0x100 - 16;
		bool const flipX = e[4] & 0x10, flipY = e[4] & 8;
		unsigned const scale = e[4] & 2 ? 2 : 1;
		unsigned const pal = deep ? 0 : (e[0] >> 4 & 3) * 64;
		uint32_t const at = (bank * 0x800 + tile) * tileBytes;
		for (unsigned yy = 0; yy < 16 * scale; yy++) {
			int const py = y + (int) yy;
			if (py < 0 || py >= VISIBLE_LINES) continue;
			unsigned const ty = flipY ? 15 - yy / scale : yy / scale;
			for (unsigned xx = 0; xx < 16 * scale; xx++) {
				int const px = x + (int) xx;
				if (px < 0 || px >= WIDTH) continue;
				unsigned const tx = flipX ? 15 - xx / scale : xx / scale;
				unsigned const c = tilePixel(m, at, bpp, 16, tx, ty);
				if (c) pens[py * WIDTH + px] = (uint8_t) (pal + c);
			}
		}
	}
}

static void draw(struct Trk* m, uint32_t* picture) {
	static uint8_t pens[WIDTH * VISIBLE_LINES];
	memset(pens, 0, sizeof pens);
	colours(m);
	drawLayer(m, pens, 0);
	drawSprites(m, pens, 0);
	if (m->s.regs[0x10] & 0x10) drawLayer(m, pens, 1);
	drawSprites(m, pens, 1);
	for (unsigned i = 0; i < WIDTH * VISIBLE_LINES; i++) picture[i] = m->colours[pens[i]];
}

// ---- The machine

bool trkInit(struct Trk* m, const uint8_t* rom, uint32_t size, uint32_t ports) {
	memset(m, 0, sizeof *m);
	m->rom = rom;
	m->romSize = size;
	m->ports = ports;
	m->debug = getenv("TRK_DEBUG") != NULL;
	return true;
}

void trkReset(struct Trk* m) {
	memset(&m->s, 0, sizeof m->s);
	cur = m;
	w65816Power();
	// The DMA unit's steps start at one byte, and the windows wide open (the programs set them only after
	// using them otherwise)
	m->s.regs[0x67] = 1;
	m->s.regs[0x6B] = 1;
	for (int w = 0; w < 2; w++) {
		m->s.regs[0x20 + w * 0x12 + 2] = 0x1E;
		m->s.regs[0x20 + w * 0x12 + 3] = 0x1E;
		m->s.regs[0x20 + w * 0x12 + 5] = 0x28;
	}
	vectoring = true;
	m->s.cpu.vector = 0xfffc;
	interrupt();
	vectoring = false;
}

void trkButtons(struct Trk* m, uint16_t buttons) {
	m->buttons = buttons;
}

size_t trkRunFrame(struct Trk* m, uint32_t* picture, int16_t* sound, size_t max) {
	cur = m;
	// To the line counter's wrapping
	uint16_t last = m->s.line;
	for (;;) {
		cpuStep(m);
		if (m->s.line < last) break;
		last = m->s.line;
	}
	draw(m, picture);
	size_t const n = max < 800 ? max : 800;
	memset(sound, 0, n * 2 * sizeof *sound);
	return n;
}

void trkLoaded(struct Trk* m) {
	cur = m;
	m->s.clock %= LINE_CLOCKS;
	m->s.line %= LINES;
	m->s.source &= 15;
}
