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
enum { IRQ_TIMER2 = 5, IRQ_VBLANK = 7, IRQ_TIMER = 10, IRQ_DMA = 12 };

// The two timers: periods at 0xFFFFE210 and E218, controls at E220 and E221, whose bit 0 runs the timer,
// bit 1 acknowledges it, bit 2 lets it interrupt and bit 3 makes the interrupt acknowledge itself
static const uint8_t timerLevel[2] = { IRQ_TIMER, IRQ_TIMER2 };

// The canvas's window that reaches the screen: its centre
enum { CANVAS_W = 2048, CANVAS_H = 1024, WINDOW_X = 1024 - X2_WIDTH / 2, WINDOW_Y = 512 - X2_HEIGHT / 2 };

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

static inline uint8_t rd8(struct X2* m, uint32_t a) {
	if (a < X2_RAM_SIZE) {
		return m->s.ram[a];
	}
	if (a < X2_ROM_SIZE) {
		return m->rom[a]; // the ROM's low mirror, its first 64 KB under the RAM
	}
	if (a - 0x40000000u < X2_ROM_SIZE) {
		return m->rom[a - 0x40000000u];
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
	return m->board == 2 ? m->s.eeprom64.out : m->board == 1 ? m->s.eeprom.out : true;
}

static void pioLines(struct X2* m) {
	if (!m->board) {
		return;
	}
	uint32_t const out = outputs(m), latch = io32(m, 0xFFFFE208u);
	bool const sda = (out >> m->sdaPin & 1) ? (latch >> m->sdaPin & 1) : true;
	bool const scl = (out >> m->sclPin & 1) ? (latch >> m->sclPin & 1) : false;
	if (m->board == 2) {
		i2cMem64Lines(&m->s.eeprom64, scl, sda);
	} else {
		i2cMemLines(&m->s.eeprom, scl, sda);
	}
}

// What the input pins read: the pad's buttons where the board's port list puts them, active high
static uint32_t inputs(const struct X2* m) {
	uint16_t const b = m->buttons;
	uint32_t in = 0;
	if (m->board == 1) {
		// Buttons 1 and 2 at 16 and 17, the stick's up and down at 18 and 19, buttons 3 up from 0
		static const uint16_t pad[] = { PLUG_X, PLUG_Y, PLUG_L, PLUG_R, PLUG_START, PLUG_SELECT, PLUG_LEFT, PLUG_RIGHT };
		for (unsigned i = 0; i < sizeof pad / sizeof *pad; i++) {
			in |= (b & pad[i]) ? 1u << i : 0;
		}
		in |= (b & PLUG_A) ? 1u << 16 : 0;
		in |= (b & PLUG_B) ? 1u << 17 : 0;
		in |= (b & PLUG_UP) ? 1u << 18 : 0;
		in |= (b & PLUG_DOWN) ? 1u << 19 : 0;
	} else if (m->board == 2) {
		static const uint16_t pad[] = { PLUG_A, PLUG_B, PLUG_X, PLUG_Y, PLUG_L, PLUG_R, PLUG_START, PLUG_SELECT,
			PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT };
		for (unsigned i = 0; i < sizeof pad / sizeof *pad; i++) {
			in |= (b & pad[i]) ? 1u << i : 0;
		}
	}
	if (m->board) {
		in &= ~(1u << m->sdaPin | 1u << m->sclPin);
		in |= (uint32_t) eepromOut(m) << m->sdaPin;
	}
	return in;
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

// Paints one list into the canvas, the highest depth first, so the lowest depth (and for equal depths
// the first entry) ends on top
static void drawList(struct X2* m, unsigned list) {
	uint32_t const base = io16(m, 0xFFFFE400u + list * 12), count = io16(m, 0xFFFFE404u + list * 12);
	uint32_t const sizes = io16(m, 0xFFFFE608u), bases = io16(m, 0xFFFFE622u);
	for (uint32_t i = 0; i < count; i++) {
		uint32_t const lo = rd(m, base + 8 * i, 4);
		m->order[i] = (lo >> 21 & 0xFF) << 16 | i;
	}
	qsort(m->order, count, sizeof *m->order, compareDown);
	for (uint32_t k = 0; k < count; k++) {
		uint32_t const i = m->order[k] & 0xFFFF;
		uint32_t const lo = rd(m, base + 8 * i, 4), hi = rd(m, base + 8 * i + 4, 4);
		int const x = (int) (lo & 0x7FF), y = (int) (lo >> 11 & 0x3FF);
		unsigned const size = (lo >> 30 | hi << 2) & 0x3F;
		unsigned const sx = hi >> 8 & 3, sy = hi >> 14 & 3;
		uint32_t const offset = hi >> 16 & 0x3FF, which = hi >> 26 & 0x3F;
		uint32_t const desc = rd(m, sizes + 4 * size, 4);
		unsigned const w = (desc & 0xFF) + 1, h = (desc >> 8 & 0xFF) + 1, bpp = (desc >> 24 & 7) + 1;
		unsigned const bank = desc >> 27;
		uint32_t at = (rd(m, bases + 2 * which, 2) << 14) + offset * 32;
		if (!sx || !sy) {
			continue;
		}
		unsigned const perWord = 64 / bpp;
		uint32_t const pixMask = (1u << bpp) - 1;
		for (unsigned row = 0; row < h; row++) {
			uint64_t word = 0;
			unsigned left = 0;
			for (unsigned col = 0; col < w; col++) {
				if (!left) {
					word = (uint64_t) rd(m, at, 4) | (uint64_t) rd(m, at + 4, 4) << 32;
					at += 8;
					left = perWord;
				}
				unsigned const pix = (unsigned) (word & pixMask);
				word >>= bpp;
				left--;
				unsigned const index = ((bank << bpp) | pix) & 0x1FF;
				uint16_t const raw = (uint16_t) (m->s.cram[index * 4] | m->s.cram[index * 4 + 1] << 8);
				if (raw & 0x8000) {
					continue;
				}
				uint32_t const c = colour(raw);
				for (unsigned dy = 0; dy < sy; dy++) {
					int const cy = y + (int) (row * sy + dy) - WINDOW_Y;
					if (cy < 0 || cy >= X2_HEIGHT || y + (int) (row * sy + dy) >= CANVAS_H) {
						continue;
					}
					for (unsigned dx = 0; dx < sx; dx++) {
						int const cx = x + (int) (col * sx + dx) - WINDOW_X;
						if (cx >= 0 && cx < X2_WIDTH && x + (int) (col * sx + dx) < CANVAS_W) {
							m->screen[cy * X2_WIDTH + cx] = c;
						}
					}
				}
			}
		}
	}
}

static void clearCanvas(struct X2* m) {
	uint32_t const c = colour(io16(m, 0xFFFFE60Eu));
	for (size_t i = 0; i < X2_WIDTH * X2_HEIGHT; i++) {
		m->screen[i] = c;
	}
}

// ---- The I/O registers ----

static uint8_t ioRead(struct X2* m, uint32_t a) {
	switch (a) {
	// Bits 0 and 2 while the DMA runs, bit 1 while its interrupt waits to be acknowledged
	case 0xFFFFE010u: return (uint8_t) ((m->s.dmaAt ? 5 : 0) | (m->s.active >> IRQ_DMA & 1 ? 2 : 0));
	case 0xFFFFE208u: case 0xFFFFE209u: case 0xFFFFE20Au: case 0xFFFFE20Bu: {
		uint32_t const out = outputs(m);
		uint32_t const v = (inputs(m) & ~out) | (io32(m, 0xFFFFE208u) & out);
		return (uint8_t) (v >> 8 * (a & 3));
	}
	case 0xFFFFE238u: return 0;
	case 0xFFFFE239u: return 2; // ready to send, nothing received
	case 0xFFFFE60Au: return 0x40;
	case 0xFFFFE60Bu: return 0x02;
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
	} else if (!s->timerAt[t]) {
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
	uint64_t const due[] = { s->dmaAt, s->timerAt[0], s->timerAt[1] };
	for (unsigned i = 0; i < 3; i++) {
		at = due[i] && due[i] < at ? due[i] : at;
	}
	return at;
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
	if (touches(a, size, 0xFFFFE238u) && m->debug) {
		uint8_t const c = s->io[0x238];
		if (c && c != '\r') {
			fputc(c, stderr);
		}
	}
	if (touches(a, size, 0xFFFFE408u)) {
		drawList(m, 0);
	}
	if (touches(a, size, 0xFFFFE414u)) {
		drawList(m, 1);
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

static uint32_t sub(struct X2Cpu* c, uint32_t a, uint32_t b) {
	uint32_t const r = a - b;
	setNZ(c, r, (a < b ? F_C : 0) | (((a ^ b) & (a ^ r)) >> 31 ? F_V : 0));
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
	case 0x06: r[ra] = sext(w & 0x3FFFFF, 22); break;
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
	case 0x26: sub(c, r[ra], k14); break;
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
	case 0x84: r[ra] = sub(c, r[rb], r[rc]); break;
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
	case 0xB4: {
		uint64_t const p = (uint64_t) r[ra] * r[rb];
		c->hr[0] = (uint32_t) p;
		c->hr[1] = (uint32_t) (p >> 32);
		break;
	}
	case 0xB6: {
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
	case 0xC8: r[ra] = c->hr[u6]; break;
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
		// The even opcode of each pair clears the flag and the odd one sets it, as MAME's core runs them
		static const uint32_t flag[4] = { F_C, F_Z, F_N, F_V };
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

bool x2Init(struct X2* m, const uint8_t* rom, uint32_t size, uint32_t portsName) {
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
		m->sdaPin = 16;
		m->sclPin = 17;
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
	s->active = 0;
	s->dmaAt = s->timerAt[0] = s->timerAt[1] = 0;
	s->cpu.pc = 0x40000000u;
	s->cpu.hr[4] = 0;
	s->cpu.wait = false;
	s->cpu.eiDelay = 0;
	clearCanvas(m);
}

void x2Buttons(struct X2* m, uint16_t buttons) {
	m->buttons = buttons;
}

size_t x2RunFrame(struct X2* m, uint32_t* picture, int16_t* sound, size_t max) {
	struct X2State* const s = &m->s;
	struct X2Cpu* const c = &s->cpu;
	// 98 MHz over 60 frames, the remainder carried in sixtieths
	uint32_t const total = X2_CLOCK + s->frameRest;
	uint64_t const end = s->clock + total / 60;
	s->frameRest = total % 60;
	while (s->clock < end) {
		if (s->dmaAt && s->clock >= s->dmaAt) {
			s->dmaAt = 0;
			if (s->io[0x00C] & 4) {
				irqRaise(m, IRQ_DMA); // 7 asks for the interrupt, 3 doesn't
			}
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
	// The vblank: show what was painted, clear the canvas to the background and tell the program
	memcpy(picture, m->screen, sizeof m->screen);
	clearCanvas(m);
	irqRaise(m, IRQ_VBLANK);
	// No sound: nothing is known of its hardware
	size_t const frames = X2_SOUND_RATE / 60 < max ? X2_SOUND_RATE / 60 : max;
	memset(sound, 0, frames * 2 * sizeof *sound);
	return frames;
}

void x2Loaded(struct X2* m) {
	i2cMemLoaded(&m->s.eeprom);
	i2cMem64Loaded(&m->s.eeprom64);
	clearCanvas(m);
}

uint8_t* x2Eeprom(struct X2* m, size_t* size) {
	if (m->board == 1) {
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
