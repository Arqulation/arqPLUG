/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "spg29x.h"

#include "../plug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The SPG29x machine (docs/notes/spg29x.md). One frame is 525 lines of 858 pixel clocks at 27 MHz
// (625 of 864 on PAL); the CPU runs four clocks to each.

enum {
	PIXEL_CLOCK = 27000000,
	CPU_PER_PIXEL = 4,
	IRQ_PPU_DMA = 16, IRQ_I2C = 39, IRQ_CSI_CAPTURE = 48, IRQ_CSI_FRAME = 51, IRQ_PPU_VBLANK = 53, IRQ_TV_VBLANK = 55, IRQ_TIMER = 56, IRQ_CD = 60, IRQ_SPU_BEAT = 62, IRQ_SPU_FIQ = 63
};

// The boot ROM's services that programs call and that only return (a "br r3" each), from the
// internal ROM's window at 0x1F000000 when no boot ROM is mapped
static const uint32_t stubs[] = { 0x024, 0x038, 0x800, 0xD40 };
enum { RETURN_STUB = 0x8003BC08 };

static inline uint32_t rd32le(const uint8_t* p) {
	return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}
static inline void wr32le(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
	p[2] = (uint8_t) (v >> 16);
	p[3] = (uint8_t) (v >> 24);
}
// A register written under a byte mask
static inline void merge(uint32_t* r, uint32_t v, uint32_t mask) {
	*r = (*r & ~mask) | (v & mask);
}

static void screenSize(struct S29* m) {
	static const unsigned w[4] = { 320, 640, 640, 640 }, h[4] = { 240, 480, 240, 480 };
	unsigned const mode = (m->s.tve >> 2) & 3;
	m->width = w[mode];
	m->height = h[mode];
}
static unsigned frameLines(const struct S29* m) {
	return (m->s.tve & 2) ? 625 : 525;
}
static unsigned lineClocks(const struct S29* m) {
	return (m->s.tve & 2) ? 864 : 858;
}

// The interrupt controller passes each raised line to the CPU once, unless masked, and keeps it
// pending for software to read until the source is acknowledged
static void intScan(struct S29* m) {
	uint64_t const due = m->s.intPending & ~m->s.intMask & ~m->s.intDelivered;
	for (unsigned v = 63; v >= 1; v--) {
		if (due & (1ull << v)) {
			m->s.intDelivered |= 1ull << v;
			scoreIrq(&m->s.cpu, v);
		}
	}
}
static void raise(struct S29* m, unsigned v) {
	m->s.intPending |= 1ull << v;
	m->s.intDelivered &= ~(1ull << v);   // each raise is a new request
	intScan(m);
}
static void lower(struct S29* m, unsigned v) {
	m->s.intPending &= ~(1ull << v);
	m->s.intDelivered &= ~(1ull << v);
}
// The pending and mask words hold vectors 63-32 and 31-0, the highest vector in bit 0
static uint32_t intWord(uint64_t bits, bool high) {
	uint32_t w = 0;
	for (unsigned k = 0; k < 32; k++) {
		unsigned const v = (high ? 31 : 63) - k;
		if (bits & (1ull << v)) w |= 1u << k;
	}
	return w;
}
static uint64_t intBits(uint64_t bits, uint32_t w, bool high) {
	for (unsigned k = 0; k < 32; k++) {
		unsigned const v = (high ? 31 : 63) - k;
		bits = (w >> k) & 1 ? bits | (1ull << v) : bits & ~(1ull << v);
	}
	return bits;
}

// APB DMA: a whole transfer at once, between memory and a peripheral register
static void dmaStart(struct S29* m, unsigned n) {
	static const uint8_t vector[4] = { 37, 36, 33, 32 };
	uint32_t* const r = m->s.dma;
	uint32_t const set = r[(0x6C / 4) + n];
	if (!(set & 0x80) || (set & 8)) {
		return;
	}
	unsigned const unit = ((set >> 4) & 3) == 0 ? 1 : ((set >> 4) & 3) == 1 ? 2 : 4;
	uint32_t a = r[(0x08 / 4) + n], p = r[(0x28 / 4) + n];
	uint32_t const end = r[(0x18 / 4) + n];
	// The flash's data register holds four bytes, and narrower units take them in turn (a program reads
	// flash a byte at a time when the memory address isn't a multiple of four)
	bool const packed = unit < 4 && (set & 4) && (p & 0x1FFFFFFF) == 0x08190010;
	uint32_t word = 0;
	unsigned lane = 0;
	for (unsigned guard = 0; a <= end && guard < 0x1000000; guard++) {
		uint32_t v;
		if (packed) {
			if (set & 1) {
				if (!lane) word = scoreRead32(m, p);
				if (unit == 1) scoreWrite8(m, a, (uint8_t) (word >> lane * 8));
				else scoreWrite16(m, a, (uint16_t) (word >> lane * 8));
			} else {
				if (!lane) word = 0xFFFFFFFF;   // bytes past the end stay unprogrammed
				v = unit == 1 ? scoreRead8(m, a) : scoreRead16(m, a);
				word &= ~((unit == 1 ? 0xFFu : 0xFFFFu) << lane * 8) | v << lane * 8;
				if (lane + unit == 4 || a + unit > end) scoreWrite32(m, p, word);
			}
			lane = (lane + unit) & 3;
			a += unit;
			continue;
		}
		if (set & 1) {
			v = unit == 1 ? scoreRead8(m, p) : unit == 2 ? scoreRead16(m, p) : scoreRead32(m, p);
			if (unit == 1) scoreWrite8(m, a, (uint8_t) v);
			else if (unit == 2) scoreWrite16(m, a, (uint16_t) v);
			else scoreWrite32(m, a, v);
		} else {
			v = unit == 1 ? scoreRead8(m, a) : unit == 2 ? scoreRead16(m, a) : scoreRead32(m, a);
			if (unit == 1) scoreWrite8(m, p, (uint8_t) v);
			else if (unit == 2) scoreWrite16(m, p, (uint16_t) v);
			else scoreWrite32(m, p, v);
		}
		a += unit;
		if (!(set & 4)) p += unit;
	}
	r[0] &= ~(1u << n);
	r[1] |= 1u << n;
	if (set & 0x40) {
		raise(m, vector[n]);
	}
}

// The blending DMA at 0x080D0000: copies, blends or fills 16-bit pixels between two pictures in RAM, all
// at once. Each picture is linear (a row as wide as the transfer) or a block inside a larger picture.
enum { IRQ_BLN = 34 };
// Its copy can also unscramble a program, a 32-bit word at a time: the word's bits fall in eight groups
// of four, and each group's four bits are replaced through a table of its own. The groups and tables
// were worked out from one program's scrambled main image, set against its plain boot loader: the two
// share library code, and the scrambled bits that flip together picked out the groups.
static const uint8_t blnGroup[8][4] = { { 0, 14, 16, 21 }, { 1, 9, 19, 27 }, { 2, 17, 20, 28 }, { 3, 10, 18, 25 }, { 4, 5, 26, 31 }, { 6, 15, 22, 30 }, { 7, 12, 13, 24 }, { 8, 11, 23, 29 } };
static const uint8_t blnTable[8][16] = {
	{  4, 14, 12,  6,  1, 11,  9,  3,  8,  2,  0, 10, 13,  7,  5, 15 },
	{ 10,  6,  2,  9,  0,  5,  1, 15, 12,  8, 14,  4,  7, 11,  3, 13 },
	{  8, 12,  9, 13,  5,  7,  1, 11,  6,  3, 15,  0, 10, 14,  4,  2 },
	{  9,  7,  1,  0,  8, 13, 15,  5, 10,  4, 12, 14,  6,  2,  3, 11 },
	{  6,  9, 10,  5,  3,  8,  7,  1, 12,  4,  2, 11, 15,  0, 13, 14 },
	{ 15,  5,  7,  1, 14,  6, 12,  0, 13,  8,  9,  4, 11,  3, 10,  2 },
	{  6, 15,  4,  9,  8,  0, 14, 10,  2, 12,  3,  1, 11,  7, 13,  5 },
	{  5, 15,  1,  0, 14, 12,  2,  9,  6,  3,  8, 11,  7, 10, 13,  4 }
};
static uint32_t blnUnscramble(uint32_t w) {
	uint32_t out = 0;
	for (unsigned g = 0; g < 8; g++) {
		unsigned c = 0;
		for (unsigned i = 0; i < 4; i++) c |= ((w >> blnGroup[g][i]) & 1) << i;
		unsigned const p = blnTable[g][c];
		for (unsigned i = 0; i < 4; i++) out |= (uint32_t) ((p >> i) & 1) << blnGroup[g][i];
	}
	return out;
}
// A pixel's address in picture A, B or D (registers +0x30, +0x40, +0x50), or 0 when a block's pixel is
// outside its picture
static uint32_t blnAt(const uint32_t* r, unsigned which, uint32_t start, unsigned width, unsigned x, unsigned y) {
	if (!(r[0x24 / 4] >> (which * 8) & 1)) {
		return start + 2 * (width * y + x);
	}
	static const uint16_t widths[8] = { 256, 320, 512, 640, 1024, 2048, 2048, 2048 };
	static const uint16_t heights[8] = { 240, 256, 480, 512, 1024, 2048, 2048, 2048 };
	uint32_t const* const b = &r[(0x30 + which * 0x10) / 4];
	unsigned const bw = widths[b[2] & 7], bh = heights[(b[2] >> 8) & 7];
	unsigned const px = x + (b[1] & 0x7FF), py = y + ((b[1] >> 16) & 0x7FF);
	return px < bw && py < bh ? (b[0] & 0x0FFFFFFF) + 2 * (bw * py + px) : 0;
}
// With control bit 2 set it changes a picture's colours instead, from B to D (the two may be the same): to YCbCr with
// bit 0 set, for a program's JPEG encoder, else back to RGB565. In YCbCr, eight pixels lie as four Y, four Cb, four Y
// and four Cr, each colour for a pair of pixels (worked out from how one program's encoder reads it). BT.601, full range
static inline uint32_t expand(uint32_t c, bool rgb565);
static uint8_t clamp8(int v) {
	return (uint8_t) (v < 0 ? 0 : v > 255 ? 255 : v);
}
static void blnColours(struct S29* m, uint32_t from, uint32_t to, unsigned pixels, bool toYcc) {
	for (unsigned at = 0; at + 8 <= pixels; at += 8, from += 16, to += 16) {
		uint8_t in[16], out[16];
		for (unsigned i = 0; i < 16; i++) in[i] = scoreRead8(m, from + i);
		for (unsigned i = 0; i < 8; i++) {
			unsigned const y = i + (i & 4), c = 4 + i / 2;
			if (toYcc) {
				uint32_t const rgb = expand((uint32_t) (in[i * 2] | in[i * 2 + 1] << 8), true);
				int const r = (int) (rgb >> 16 & 255), g = (int) (rgb >> 8 & 255), b = (int) (rgb & 255);
				out[y] = (uint8_t) ((77 * r + 150 * g + 29 * b) >> 8);
				if (!(i & 1)) {   // the pair's colour is its first pixel's
					out[c] = clamp8((128 * b - 43 * r - 85 * g) / 256 + 128);
					out[c + 8] = clamp8((128 * r - 107 * g - 21 * b) / 256 + 128);
				}
			} else {
				int const l = in[y], cb = in[c] - 128, cr = in[c + 8] - 128;
				unsigned const r = clamp8(l + 359 * cr / 256), g = clamp8(l - (88 * cb + 183 * cr) / 256), b = clamp8(l + 454 * cb / 256);
				unsigned const v = r >> 3 << 11 | g >> 2 << 5 | b >> 3;
				out[i * 2] = (uint8_t) v;
				out[i * 2 + 1] = (uint8_t) (v >> 8);
			}
		}
		for (unsigned i = 0; i < 16; i++) scoreWrite8(m, to + i, out[i]);
	}
}
static void blnRun(struct S29* m) {
	uint32_t* const r = m->s.bln;
	unsigned const op = r[0x14 / 4] & 3, width = r[0x0C / 4] & 0x7FF, height = (r[0x0C / 4] >> 16) & 0x7FF;
	bool const keyed = r[0x14 / 4] & (1u << 16), argb = r[0x28 / 4] & (1u << 8), alpha = argb && (r[0x28 / 4] & 1);
	uint32_t const a0 = r[0] & 0x0FFFFFFF, b0 = r[1] & 0x0FFFFFFF, d0 = r[2] & 0x0FFFFFFF;
	uint16_t const key = (uint16_t) r[0x20 / 4];
	unsigned const fa = r[0x1C / 4] & 0x3F, fb = (r[0x1C / 4] >> 8) & 0x3F;
	bool const subtract = r[0x14 / 4] & (1u << 8), unscramble = op == 1 && (r[0x94 / 4] & 1);
	if (r[0x14 / 4] & 4) {
		blnColours(m, b0, d0, width * height, op == 1);
		goto done;
	}
	for (unsigned y = 0; y < height; y++) {
		for (unsigned x = 0; x < width; x += unscramble ? 2 : 1) {
			uint32_t const d = blnAt(r, 2, d0, width, x, y);
			if (!d) continue;
			if (unscramble) {   // two pixels at a time, no colour key
				uint32_t const a = blnAt(r, 0, a0, width, x, y);
				scoreWrite32(m, d, blnUnscramble(a ? scoreRead32(m, a) : 0));
				continue;
			}
			uint16_t v;
			if (op == 3) {
				v = (uint16_t) r[0x10 / 4];
			} else {
				uint32_t const a = blnAt(r, 0, a0, width, x, y);
				v = a ? scoreRead16(m, a) : 0;
			}
			if (op == 2) {   // per channel, (A × fa ± B × fb) / 64, kept to the channel's bits without a clamp
				uint32_t const b = blnAt(r, 1, b0, width, x, y);
				uint16_t w = b ? scoreRead16(m, b) : 0;
				if (alpha && (v & 0x8000)) v = 0;
				if (alpha && (w & 0x8000)) w = 0;
				static const uint8_t shift[2][3] = { { 11, 5, 0 }, { 10, 5, 0 } }, bits[2][3] = { { 5, 6, 5 }, { 5, 5, 5 } };
				uint16_t out = 0;
				for (unsigned c = 0; c < 3; c++) {
					unsigned const mask = (1u << bits[argb][c]) - 1, ca = (v >> shift[argb][c]) & mask, cb = (w >> shift[argb][c]) & mask;
					int const t = ((int) (ca * fa) + (subtract ? -1 : 1) * (int) (cb * fb)) >> 6;
					out |= (uint16_t) (((unsigned) t & mask) << shift[argb][c]);
				}
				scoreWrite16(m, d, out);
				continue;
			}
			if ((keyed && v == key) || (alpha && (v & 0x8000))) {
				if (op == 3) goto done;   // a rejected fill writes nothing at all
				continue;
			}
			scoreWrite16(m, d, v);
		}
	}
done:
	r[0x14 / 4] &= ~(1u << 24);
	r[0x18 / 4] &= ~(1u << 8);
	if (r[0x18 / 4] & (1u << 16)) {
		raise(m, IRQ_BLN);
	}
}

// Timers. Each counts at 27 MHz / (D + 1), or at 32.768 kHz, from its preload to 0xFFFF, then
// reloads and may raise the shared timer interrupt.
static void timerCount(struct S29* m, struct S29Timer* t, uint32_t ticks) {
	uint32_t const preload = t->preload & 0xFFFF, period = 0x10000 - preload;
	while (ticks) {
		uint32_t const left = 0xFFFF - (t->counter & 0xFFFF);
		if (ticks <= left) {
			t->counter += ticks;
			return;
		}
		ticks -= left + 1;
		t->counter = preload;
		if (t->ctrl1 & (1u << 27)) {
			t->ctrl1 |= 1u << 26;
			raise(m, IRQ_TIMER);
		}
		if (ticks >= period) {
			ticks %= period;   // further wraps raise nothing more than one latched interrupt
		}
	}
}
static void timersRun(struct S29* m, uint32_t clocks) {
	for (unsigned i = 0; i < 6; i++) {
		struct S29Timer* const t = &m->s.timer[i];
		if (!(t->run & 1) || !(t->ctrl1 & (1u << 31))) {
			continue;
		}
		uint32_t ticks;
		if (m->s.timerClock & (1u << (8 + i))) {
			uint64_t const r = (uint64_t) t->rest + (uint64_t) clocks * 32768;
			ticks = (uint32_t) (r / PIXEL_CLOCK);
			t->rest = (uint32_t) (r % PIXEL_CLOCK);
		} else {
			uint32_t const div = (m->s.timerClock & 0xFF) + 1, r = t->rest + clocks;
			ticks = r / div;
			t->rest = r % div;
		}
		timerCount(m, t, ticks);
	}
}

// The CD console's pads: register 0 and 1 buttons, 2 and 3 the stick, then a check value
static uint16_t padRead(struct S29* m, uint32_t port) {
	unsigned const pad = (port >> 4) & 15, reg = port & 15;
	if (pad > 1 || !m->pads) {
		return 0xFFFF;
	}
	unsigned const b = pad == 0 ? m->buttons : 0;
	uint16_t* const latch = m->s.padLatch[pad];
	switch (reg) {
	case 0:
		latch[0] = (uint16_t) (((b & PLUG_Y) ? 1 : 0) | ((b & PLUG_START) ? 2 : 0) | ((b & PLUG_SELECT) ? 4 : 0) |
		                       ((b & PLUG_L) ? 8 : 0) | ((b & PLUG_R) ? 16 : 0));
		return latch[0];
	case 1:
		latch[1] = (uint16_t) (((b & PLUG_X) ? 0x20 : 0) | ((b & PLUG_A) ? 0x40 : 0) | ((b & PLUG_B) ? 0x80 : 0));
		return latch[1];
	case 2:
		latch[2] = (b & PLUG_UP) ? 0xFF : (b & PLUG_DOWN) ? 0x00 : 0x7F;
		return latch[2];
	case 3:
		latch[3] = (b & PLUG_LEFT) ? 0xFF : (b & PLUG_RIGHT) ? 0x00 : 0x7F;
		return latch[3];
	default:
		return (uint16_t) (((latch[0] + latch[1] + latch[2] + latch[3]) << 2) | pad);
	}
}

// The light-gun units' camera on the I2C bus at 0x92: a register file, the first byte of a write
// choosing the register and the rest going into it and on (what its registers mean is still unknown)
enum { CAM_ADDRESS = 0x92 };
static bool camByte(struct S29* m, bool read, uint8_t* b) {
	struct S29State* const s = &m->s;
	if (s->camPhase == 0) {   // the address byte
		if ((*b & 0xFE) != CAM_ADDRESS) return false;
		s->camPhase = (*b & 1) ? 3 : 1;
		return true;
	}
	if (read) {
		*b = s->camReg[s->camAt++];
		return true;
	}
	if (s->camPhase == 1) {
		s->camAt = *b;
		s->camPhase = 2;
	} else {
		s->camReg[s->camAt++] = *b;
	}
	return true;
}
static void i2cByteDone(struct S29* m) {
	uint32_t* const r = m->s.i2c;
	bool const read = r[0] & 0x40;
	uint8_t b = (uint8_t) r[5];
	bool const ack = camByte(m, read, &b);
	if (read) r[6] = b;
	r[0] = (r[0] & ~0x38u) | (ack ? 0x20u : 0);
	r[1] |= 1;
	if (r[1] & 2) raise(m, IRQ_I2C);
}

static void i2cRun(struct S29* m, uint32_t clocks) {
	if (m->s.i2cWait <= 0) {
		return;
	}
	m->s.i2cWait -= (int32_t) clocks;
	if (m->s.i2cWait > 0) {
		return;
	}
	m->s.i2cWait = 0;
	if (m->i2cBytes) {
		i2cByteDone(m);
		return;
	}
	uint32_t* const r = m->s.i2c;
	if (r[0] & 0x40) {
		r[6] = padRead(m, r[4]);
	}
	r[0] |= (r[0] & 7) << 3;
	r[1] |= 1;   // done, whether or not it interrupts (some drivers poll it)
	if (r[1] & 2) {
		raise(m, IRQ_I2C);
	}
	if ((r[0] & 7) && !(r[0] & 3)) {   // repeated transfers go on until stopped
		m->s.i2cWait += (int32_t) (152 * ((r[2] & 0x3FF) + 1));
	} else {
		m->s.i2cWait = 0;
	}
}
static void i2cConfig(struct S29* m) {
	uint32_t const c = m->s.i2c[0], unit = (m->s.i2c[2] & 0x3FF) + 1;
	if (m->i2cBytes) {   // bit 2 moves a byte (bit 6 reads), bit 8 alone starts, bit 5 stops
		if (c & 0x20) {
			m->s.camPhase = 0;
			m->s.i2cWait = 0;
			m->s.i2c[1] |= 1;
		} else if (c & 4) {   // a new byte: not done until it has gone
			m->s.i2cWait = (int32_t) (152 * unit);
			m->s.i2c[1] &= ~1u;
		} else if (c & 0x100) {
			m->s.camPhase = 0;
		}
		return;
	}
	if (c & 1) {
		m->s.i2cWait = (int32_t) (152 * unit);
	} else if (c & 2) {
		m->s.i2cWait = (int32_t) (188 * unit);
	} else if (c & 4) {
		m->s.i2cWait = (int32_t) (152 * unit);
	} else if (c & 0x100) {
		m->s.i2cWait = 0;
	}
}

// The CD servo with no disc: the DSP answers what the boot ROM asks of it
static uint8_t dspRead(struct S29* m, uint32_t a) {
	switch (a) {
	case 0x079: return 0xE3;
	case 0x07B: return 0x06;
	case 0x07C: return (uint8_t) (m->s.dspResult >> 8);
	case 0x07D: return (uint8_t) m->s.dspResult;
	case 0x082: return 0x04;
	case 0x083:
		m->s.random = m->s.random * 1103515245u + 12345u;
		return (uint8_t) (m->s.random >> 16);
	case 0x34C: return 0x40;
	case 0x41F: return 0xFF;
	case 0x506: return 0x04;
	default:
		if (a >= 0x500 && a <= 0x509) {
			return m->s.dspReg[a & 15];
		}
		return 0;
	}
}
static void dspWrite(struct S29* m, uint32_t a, uint8_t v) {
	switch (a) {
	case 0x030: m->s.dspResult = v == 0x13 ? 8 : 0; break;
	case 0x032: m->s.dspResult = 0x0102; break;
	default:
		if (a >= 0x500 && a <= 0x509) {
			m->s.dspReg[a & 15] = v;
		}
		break;
	}
}

// GPIO: each port's output, output enable, pull-up and pull-down bytes, and an input byte that reads
// a driven pin as driven and an open one by its pulls (no device is on any pin yet)
struct GpioPort {
	uint16_t out, enable, up, down, in;
	uint8_t bytes;
};
static const struct GpioPort ports[] = {
	{ 0x14, 0x18, 0x1C, 0x20, 0x64, 4 }, { 0x2C, 0x2E, 0x30, 0x32, 0x6C, 2 }, { 0x34, 0x35, 0x36, 0x37, 0x70, 1 },
	{ 0x38, 0x39, 0x3A, 0x3B, 0x74, 1 }, { 0x3C, 0x3D, 0x3E, 0x3F, 0x75, 1 }, { 0x40, 0x41, 0x42, 0x43, 0x76, 1 },
	{ 0x48, 0x49, 0x4A, 0x4B, 0x78, 1 }, { 0x24, 0x26, 0x28, 0x2A, 0x68, 2 },
};
// A code pad's byte: a clear bit for each button held. Each was found by what it does in the program's
// name entry; Start is the controller's Menu and Select its Enter.
static uint8_t padCode(const struct S29* m) {
	static const uint16_t held[8] = { PLUG_RIGHT, PLUG_LEFT, PLUG_DOWN, PLUG_UP, PLUG_START, PLUG_SELECT, PLUG_A, PLUG_B };
	uint8_t code = 0xFF;
	for (unsigned i = 0; i < 8; i++) {
		if (m->buttons & held[i]) code &= (uint8_t) ~(1u << i);
	}
	return code;
}
static void padLines(struct S29* m, uint8_t was, uint8_t now) {
	if (now & ~was & 2) m->s.codePad = padCode(m);
	else if (now & ~was & 1) m->s.codePad = (uint8_t) (m->s.codePad << 1 | 1);
}
// The mat's pads: the pin each pulls low, and the buttons standing for it. The program reads them as two
// sets of eight (one a player) and a few more. The menus' four were found by what they do; the other
// pads' places on the mat are a guess. Player 2's set isn't wired to anything.
struct MatPad {
	uint16_t at;   // the input register's byte offset in the GPIO block
	uint8_t bit;
	uint16_t button;
};
static const struct MatPad matPads[] = {
	{ 0x64, 3, PLUG_LEFT | PLUG_UP }, { 0x65, 2, PLUG_RIGHT | PLUG_DOWN },   // the menus' previous and next
	{ 0x65, 1, PLUG_A | PLUG_START }, { 0x64, 2, PLUG_B },                    // their Start and Back
	{ 0x65, 3, PLUG_X }, { 0x64, 4, PLUG_Y }, { 0x64, 5, PLUG_L }, { 0x65, 0, PLUG_R },
	{ 0x133, 1, PLUG_SELECT },
};
static uint8_t matByte(const struct S29* m, uint32_t o) {
	uint8_t v = 0xFF;
	for (unsigned i = 0; i < sizeof matPads / sizeof *matPads; i++) {
		if (matPads[i].at == o && (m->buttons & matPads[i].button)) v &= (uint8_t) ~(1u << matPads[i].bit);
	}
	return v;
}
static uint8_t gpioByte(struct S29* m, uint32_t o) {
	uint8_t const* const g = m->s.gpio;
	if (m->mat && ((o >= 0x64 && o < 0x66) || o == 0x78 || (o >= 0x130 && o < 0x134) || (o >= 0x140 && o < 0x144))) {
		uint8_t v = matByte(m, o);
		if (o == 0x64) v = (uint8_t) ((v & ~1) | (g[0x14] & g[0x18] & 1));   // pin 0 isn't a pad
		return v;
	}
	for (unsigned i = 0; i < sizeof ports / sizeof *ports; i++) {
		struct GpioPort const* const p = &ports[i];
		if (o >= p->in && o < p->in + p->bytes) {
			unsigned const k = o - p->in;
			uint8_t const en = g[p->enable + k];
			uint8_t tied = i == 0 ? (uint8_t) (m->gpioLow >> (k * 8)) : i == 6 ? m->gpioLowG : 0;
			if (i == 6 && m->i2cBytes && (m->buttons & PLUG_A)) tied |= 1u << 5;   // the gun's trigger
			// The EEPROM's data line is open drain: it reads low while the chip pulls it low, even with
			// the pin's output on (the programs leave it on and write 1 to let go). The board pulls it up.
			if (i == 6 && m->codePads) return (uint8_t) ((g[p->out + k] & en & 3) | (m->s.codePad >> 7) << 2 | 8);   // the second pad idle
			if (i == 6 && m->eepromB) return (uint8_t) ((g[p->out + k] & en) | (g[p->up + k] & ~en) | (~en & 1));   // pin 0: the battery is good
			// The shift register's next button (low while held) on pin 0, and pin 4 high: the battery is good
			if (i == 2 && m->shiftPad) return (uint8_t) ((((g[p->out] & en) | (g[p->up] & ~en)) & ~1) | 0x10 | m->s.padShift >> 7);
			bool const eeprom = i == 6 && m->i2cBytes;
			// The other board that has one: data on pin 9 of the port at +0x24, clock on pin 6. Its buttons
			// pull the other pins low: 0 and 5 choose, 3 confirms, 4 goes back. The levers have two steps
			// each: pin 2 brakes and pins 1 and 2 brake harder, pin 8 drives and pins 7 and 8 drive harder.
			// The board pulls the port up. With them all low it starts its factory test.
			if (i == 7 && m->eepromB) {
				static const uint16_t held[2][8] = { { PLUG_LEFT, PLUG_L, PLUG_DOWN | PLUG_L, PLUG_A, PLUG_B, PLUG_RIGHT, 0, PLUG_R }, { PLUG_UP | PLUG_R } };
				uint8_t v = (uint8_t) ((g[0x24 + k] & en) | ~en);
				for (unsigned b = 0; b < 8; b++) {
					if (m->buttons & held[k][b] & (en >> b & 1 ? 0 : 0xFFFF)) v &= (uint8_t) ~(1u << b);
				}
				return k == 1 && !m->s.eeprom.out ? v & ~2 : v;
			}
			uint8_t const pulled = eeprom && !m->s.eeprom.out ? 1 : 0, up = eeprom ? 1 : 0;
			return (uint8_t) ((((g[p->out + k] & en) | ((g[p->up + k] | up) & ~en)) & ~(tied & ~en)) & ~pulled);
		}
	}
	return o < sizeof m->s.gpio ? g[o] : 0;
}

// The NAND controller (worked out from the boot loaders and save code: no model has one) and its
// chip. A command byte goes to +0x04, an address to +0x08 (column in the low half, page above), data
// comes four bytes at a time from +0x10 and goes in at +0x0C, and +0x18 reads ready (bit 7), idle (bit 6 clear), data
// waiting (bit 1) and the last command or address cycle sent (bit 0). Written and erased blocks are
// kept apart from the dump.
static uint8_t nandRaw(struct S29* m, uint32_t at);
static uint8_t* nandBlock(struct S29* m, uint32_t at) {
	if (!m->nandBlockBytes) {
		uint32_t const unit = m->page + (m->spare ? m->spare : 16);
		m->nandBlockBytes = unit * (m->page == 512 ? 32 : 64);
		uint64_t const total = m->spare ? m->nandSize : (uint64_t) m->nandSize / m->page * unit;
		m->nandBlockCount = (uint32_t) ((total + m->nandBlockBytes - 1) / m->nandBlockBytes);
		m->nandBlocks = calloc(m->nandBlockCount, sizeof *m->nandBlocks);
		if (!m->nandBlocks) {
			m->nandBlockCount = 0;
		}
	}
	uint32_t const b = at / m->nandBlockBytes;
	if (b >= m->nandBlockCount) {
		return NULL;
	}
	if (!m->nandBlocks[b]) {
		uint8_t* const d = malloc(m->nandBlockBytes);
		if (!d) return NULL;
		uint32_t const base = b * m->nandBlockBytes;
		for (uint32_t i = 0; i < m->nandBlockBytes; i++) d[i] = nandRaw(m, base + i);
		m->nandBlocks[b] = d;
	}
	return m->nandBlocks[b];
}
static uint8_t nandByte(struct S29* m, uint32_t at) {
	if (m->nandBlocks && at / m->nandBlockBytes < m->nandBlockCount && m->nandBlocks[at / m->nandBlockBytes]) {
		return m->nandBlocks[at / m->nandBlockBytes][at % m->nandBlockBytes];
	}
	return nandRaw(m, at);
}
// A dump whose file area was saved in logical order, with the flash translation layer's own blocks
// and every spare byte lost. The programs' layer (read from their code) splits the chip into zones of
// 1024 blocks, keeps one head block per zone at the start of the file area (marked 0x55 in spare byte
// 1; page 0 a header, pages 1-4 the zone's map: 16-bit block numbers from the zone's start, 0xFFFF
// unused), and
// holds 8 blocks per zone back for wear. The chip is shown as that layer left it, with each logical
// block in the block its map names.
enum { FTL_ZONE = 1024, FTL_SPARE_BLOCKS = 8 };
static uint32_t ftlZones(const struct S29* m) {
	return (uint32_t) (m->nandSize / (m->page + m->spare) / 32 / FTL_ZONE);
}
static uint32_t ftlFirst(const struct S29* m, uint32_t z) {   // a zone's first data block
	uint32_t const area = m->ftlStart / 32;
	return z ? z * FTL_ZONE : area + ftlZones(m);
}
static uint32_t ftlCount(const struct S29* m, uint32_t z) {   // and its logical blocks
	return (z + 1) * FTL_ZONE - ftlFirst(m, z) - FTL_SPARE_BLOCKS;
}
static uint32_t ftlRaw(struct S29* m, uint32_t at) {
	uint32_t const unit = m->page + m->spare, page = at / unit, col = at % unit;
	uint32_t const block = page / 32, pg = page % 32, area = m->ftlStart / 32, zones = ftlZones(m);
	if (block < area) {
		return 0x100 | m->nand[at];
	}
	if (block < area + zones) {   // a zone's head block
		uint32_t const z = block - area;
		if (pg > 4) return 0xFF;
		if (col >= m->page) return col - m->page == 1 ? 0x55 : 0xFF;
		if (pg == 0) return 0;
		uint32_t const e = (pg - 1) * (m->page / 2) + col / 2;
		uint32_t v = 0xFFFF;
		if (e < ftlCount(m, z)) v = ftlFirst(m, z) + e - z * FTL_ZONE;
		return (col & 1 ? v >> 8 : v) & 0xFF;
	}
	uint32_t const z = block / FTL_ZONE;
	if (z >= zones || block < ftlFirst(m, z) || block - ftlFirst(m, z) >= ftlCount(m, z) || col >= m->page) {
		return 0xFF;
	}
	uint32_t logical = block - ftlFirst(m, z);
	for (uint32_t k = 0; k < z; k++) logical += ftlCount(m, k);
	size_t const o = ((size_t) (area + logical) * 32 + pg) * unit + col;
	return o < m->nandSize ? m->nand[o] : 0xFF;
}
static uint8_t nandRaw(struct S29* m, uint32_t at) {
	if (m->spare) {
		if (m->ftlStart) {
			return at < m->nandSize ? (uint8_t) ftlRaw(m, at) : 0xFF;
		}
		return at < m->nandSize ? m->nand[at] : 0xFF;
	}
	// A dump without spares: the spare bytes the commands reach read as erased
	uint32_t const page = at / (m->page + 16), col = at % (m->page + 16);
	if (col >= m->page) {
		return 0xFF;
	}
	size_t const o = (size_t) page * m->page + col;
	return o < m->nandSize ? m->nand[o] : 0xFF;
}
static uint32_t nandUnit(const struct S29* m) {
	return m->page + (m->spare ? m->spare : 16);
}
static void nandWriteData(struct S29* m, uint32_t v) {
	struct S29State* const s = &m->s;
	if (s->nfCommand != 0x80) {
		return;
	}
	if (m->debug) {
		fprintf(stderr, "s29: nand program %08x (page %x col %x) = %08x\n", s->nfAt, s->nfAt / nandUnit(m), s->nfAt % nandUnit(m), v);
	}
	for (unsigned k = 0; k < 4; k++, s->nfAt++) {
		uint8_t* const d = nandBlock(m, s->nfAt);
		if (d) d[s->nfAt % m->nandBlockBytes] &= (uint8_t) (v >> (k * 8));   // programming only clears bits
	}
}
static uint32_t nandData(struct S29* m) {
	struct S29State* const s = &m->s;
	uint32_t v = 0;
	for (unsigned k = 0; k < 4; k++) {
		uint8_t b;
		switch (s->nfCommand) {
		case 0x70: b = 0xC0; break;   // ready, not write-protected
		case 0x90: b = s->nfIdAt < 5 ? m->nandId[s->nfIdAt] : 0; s->nfIdAt++; break;
		default: b = nandByte(m, s->nfAt++); break;
		}
		v |= (uint32_t) b << (k * 8);
	}
	return v;
}
static void nandCommand(struct S29* m, uint8_t c) {
	struct S29State* const s = &m->s;
	if (m->debug) {
		fprintf(stderr, "s29: nand command %02x at %08x r3 %08x\n", c, s->cpu.pc, s->cpu.r[3]);
	}
	switch (c) {
	case 0x00: case 0x01: case 0x50: case 0x70: case 0x90: case 0xFF:
		s->nfCommand = c;
		s->nfIdAt = 0;
		break;
	case 0x30:   // large pages: the read goes ahead at the address given
	case 0x10:   // the page program goes ahead
		break;
	case 0xD0: {   // the block erase goes ahead
		uint8_t* const d = s->nfCommand == 0x60 ? nandBlock(m, s->nfAt) : NULL;
		if (d) memset(d, 0xFF, m->nandBlockBytes);
		s->nfCommand = 0x70;
		break;
	}
	default:
		s->nfCommand = c;
		break;
	}
}
static void nandAddress(struct S29* m, uint32_t v) {
	struct S29State* const s = &m->s;
	uint32_t const unit = nandUnit(m);
	uint32_t const mode = s->nf[0] & 0xC0;
	if (m->debug) {
		fprintf(stderr, "s29: nand address %08x mode %02x command %02x at %08x r3 %08x\n", v, mode, s->nfCommand, s->cpu.pc, s->cpu.r[3]);
	}
	if (s->nfCommand == 0x60) {   // an erase: the page alone
		s->nfAt = (mode == 0x80 || m->page > 512 ? v : v >> 8) * unit;
		return;
	}
	if (m->page > 512) {   // two column bytes, then the page
		uint32_t col = s->nfAt % unit, row = s->nfAt / unit;
		if (mode == 0x40) col = v & 0xFFFF;
		else if (mode == 0x80) row = v;
		else {
			col = v & 0xFFFF;
			row = v >> 16;
		}
		s->nfAt = row * unit + col;
	} else {   // one column byte, then the page; 0x01 and 0x50 start in the second half and the spare
		uint32_t const col = (v & 0xFF) + (s->nfCommand == 0x01 ? 256 : s->nfCommand == 0x50 ? m->page : 0);
		s->nfAt = (v >> 8) * unit + col;
	}
}

// PPU DMA: words between RAM and the picture unit's own memory, all at once
static void ioWrite(struct S29* m, uint32_t a, uint32_t v, uint32_t mask);
static uint32_t ioRead(struct S29* m, uint32_t a);
static void ppuDma(struct S29* m) {
	uint32_t* const d = m->s.ppuDma;
	uint32_t const ppu = 0x08010000 + (d[1] & 0xFFFF), ram = d[2] & 0x03FFFFFF, words = (d[3] & 0xFFFF) + 1;
	for (uint32_t i = 0; i < words; i++) {
		if (d[0] & 2) {
			scoreWrite32(m, ram + i * 4, ioRead(m, ppu + i * 4));
		} else {
			ioWrite(m, ppu + i * 4, scoreRead32(m, ram + i * 4), 0xFFFFFFFF);
		}
	}
	d[0] &= ~1u;
	m->s.ppu[0x84 / 4] |= 8;
	if (m->s.ppu[0x80 / 4] & 8) {
		raise(m, IRQ_PPU_DMA);
	}
}

// Registers, as 32-bit words at aligned addresses (after the 0x1FFFFFFF mask)
static uint32_t ioReadInner(struct S29* m, uint32_t a);
static unsigned ioLogFrame = ~0u;   // debug runs: every access in this frame is printed
static uint32_t ioLogLo = 1, ioLogHi = 0;   // and every access in this range
#define IO_LOGGED(m, a) ((m)->s.frame == ioLogFrame || ((a) >= ioLogLo && (a) <= ioLogHi))
static uint32_t ioRead(struct S29* m, uint32_t a) {
	uint32_t const v = ioReadInner(m, a);
	if (IO_LOGGED(m, a)) fprintf(stderr, "s29: io read %08x = %08x at %08x frame %u\n", a, v, m->s.cpu.pc, m->s.frame);
	return v;
}
// The sound unit's registers by their byte offset from 0x08050000, as the SPG2xx block's (sound.c)
// numbers them: channel registers, phase registers, then the block's own, with the copies for
// channels 16 and up 0x20 on. -1 where there is none.
static int soundIndex(uint32_t o) {
	if (o < 0x600) return (int) (o / 4);
	if (o >= 0x800 && o < 0xE00) return (int) (0x200 + (o - 0x800) / 4);
	if (o >= 0x1000 && o < 0x1080) return (int) (0x400 + (o - 0x1000) / 4);
	if (o >= 0x1400 && o < 0x1480) return (int) (0x420 + (o - 0x1400) / 4);
	return -1;
}
// The phase registers hold their 19 bits in one word, where the SPG2xx splits them into a high
// register and a low one 4 on
static bool soundWide(int i) {
	return i >= 0x200 && i < 0x400 && (i & 15) < 3;
}
// The soft channel: a ring of offset-binary 16-bit samples (left and right pairs when stereo) that software
// refills a half at a time, at one sample every +0x1064 27 MHz ticks while control (+0x1034) bit 12
// is set. Its own registers: +0x1080/+0x1084 the ring's address, +0x1088 its control (size in bits
// 1-0 and 3, stereo in bit 2, interrupt enable bit 14, status bit 15), +0x10B0 where it is.
enum { SOFT_BASE_LOW = 0, SOFT_BASE_HIGH = 1, SOFT_CONTROL = 2, SOFT_AT = 0x0C, SOFT_ON = 1u << 12 };
static unsigned softSize(const struct S29* m) {
	uint32_t const c = m->s.soft[SOFT_CONTROL];
	return 256u << ((c & 3) | (c >> 3 & 1) << 2);
}
static void softStep(struct S29* m) {
	uint32_t* const r = m->s.soft;
	uint32_t const base = (r[SOFT_BASE_HIGH] << 16 | (r[SOFT_BASE_LOW] & 0xFFFF)) & (m->ramSize - 1);
	bool const stereo = r[SOFT_CONTROL] & 4;
	unsigned const size = softSize(m), at = r[SOFT_AT] % size;
	for (unsigned k = 0; k < 2; k++) {
		uint32_t const a = (base + at * (stereo ? 4 : 2) + (stereo ? k * 2 : 0)) & (m->ramSize - 1);
		m->s.softOut[k] = (int16_t) ((m->ram[a] | m->ram[(a + 1) & (m->ramSize - 1)] << 8) ^ 0x8000);   // offset binary
	}
	unsigned const next = (at + 1) % size;
	r[SOFT_AT] = next;
	if ((next == 0 || next == size / 2) && (r[SOFT_CONTROL] & 0x4000)) r[SOFT_CONTROL] |= 0x8000;
}
static void soundTick(struct S29* m) {
	if (s29SoundRead(m, 0x400 + 0x0D) & SOFT_ON) {
		uint32_t const period = s29SoundRead(m, 0x400 + 0x19);
		for (m->s.softClock += 384; period && m->s.softClock >= period; m->s.softClock -= period) {
			softStep(m);
		}
	} else {
		m->s.softOut[0] = m->s.softOut[1] = 0;
	}
	s29SoundSample(m);
}

static uint32_t soundGet(struct S29* m, uint32_t o) {
	if (o >= 0x1080 && o < 0x1100) return m->s.soft[(o - 0x1080) / 4];
	int const i = soundIndex(o);
	if (i < 0) return 0;
	if (soundWide(i)) return (uint32_t) (s29SoundRead(m, (unsigned) i) & 7) << 16 | s29SoundRead(m, (unsigned) i + 4);
	return s29SoundRead(m, (unsigned) i);
}
static void soundPut(struct S29* m, uint32_t o, uint32_t v) {
	if (o >= 0x1080 && o < 0x1100) {
		unsigned const r = (o - 0x1080) / 4;
		if (r == SOFT_CONTROL) v = (v & 0x7FFF) | (m->s.soft[r] & ~v & 0x8000);   // 1 clears the status
		m->s.soft[r] = v & 0xFFFF;
		return;
	}
	if (o == 0x1034 && (v & SOFT_ON) && !(s29SoundRead(m, 0x400 + 0x0D) & SOFT_ON)) {
		m->s.soft[SOFT_AT] = 0;
		m->s.softClock = 0;
	}
	int const i = soundIndex(o);
	if (i < 0) return;
	if (soundWide(i)) {
		s29SoundWrite(m, (unsigned) i, (uint16_t) (v >> 16 & 7));
		s29SoundWrite(m, (unsigned) i + 4, (uint16_t) v);
	} else {
		s29SoundWrite(m, (unsigned) i, (uint16_t) v);
	}
}
static void soundLines(struct S29* m) {
	bool const irq = s29SoundIrq(&m->s.sound);
	bool const fiq = s29SoundFiq(&m->s.sound) || (m->s.soft[SOFT_CONTROL] & 0xC000) == 0xC000;
	if (irq != ((m->s.intPending >> IRQ_SPU_BEAT) & 1)) irq ? raise(m, IRQ_SPU_BEAT) : lower(m, IRQ_SPU_BEAT);
	if (fiq != ((m->s.intPending >> IRQ_SPU_FIQ) & 1)) fiq ? raise(m, IRQ_SPU_FIQ) : lower(m, IRQ_SPU_FIQ);
}

static uint32_t ioReadInner(struct S29* m, uint32_t a) {
	struct S29State* const s = &m->s;
	if (a >= 0x08050000 && a < 0x08052000) return soundGet(m, a & 0x1FFF);
	if (a >= 0x08010000 && a < 0x08020000) {
		uint32_t const o = a & 0xFFFF;
		if (o < 0x100) {
			if (o == 0x94) {
				return s->ppu[0x90 / 4] + s->line;
			}
			return s->ppu[o / 4];
		}
		if (o >= 0x1000 && o < 0x1800) return s->charPalette[(o - 0x1000) / 4];
		if (o >= 0x1800 && o < 0x2000) return s->spritePalette[(o - 0x1800) / 4];
		if (o >= 0x2000 && o < 0x2800) return s->hOffset[(o - 0x2000) / 4];
		if (o >= 0x3000 && o < 0x3800) return s->vOffset[(o - 0x3000) / 4];
		if (o >= 0x4000 && o < 0x5000) return s->spriteRam[(o - 0x4000) / 4];
		if (o >= 0x250 && o < 0x260) return s->ppuDma[(o - 0x250) / 4];
		return 0;
	}
	if (a >= 0x08200000 && a < 0x08200150) {
		uint32_t const o = a & 0x1FF;
		return (uint32_t) gpioByte(m, o) | (uint32_t) gpioByte(m, o + 1) << 8 | (uint32_t) gpioByte(m, o + 2) << 16 |
		       (uint32_t) gpioByte(m, o + 3) << 24;
	}
	if (a >= 0x08150000 && a < 0x08150020) {   // the UART: always ready to send
		return (a & 0x1F) == 0x10 ? 0x80 : 0;
	}
	if (a >= 0x08000000 && a < 0x08000100) {   // the camera interface
		return s->csi[(a & 0xFF) / 4];
	}
	if (a >= 0x08110000 && a < 0x08110040) {   // SPI: each byte goes at once and nothing answers
		switch (a & 0x3F) {
		case 0x0C: return 0xFF;
		case 0x14: return 7;   // sent, received, idle (bits 0 and 2 are what the programs wait on)
		}
		return s->spi[(a & 0x3F) / 4];
	}
	if (a >= 0x08180000 && a < 0x08180020) {
		return s->sd[(a & 0x1F) / 4];
	}
	if (a >= 0x08190000 && a < 0x08190040) {
		switch (a & 0x3F) {
		case 0x10: return m->nand ? nandData(m) : 0;
		case 0x18: return 0x83;
		case 0x2C: return 0;   // the ECC found nothing to correct
		}
		return s->nf[(a & 0x3F) / 4];
	}
	if (a >= 0x1F000000 && a < 0x1F001000) {
		for (unsigned i = 0; i < sizeof stubs / sizeof *stubs; i++) {
			if ((a & 0xFFF) == stubs[i]) return RETURN_STUB;
		}
		return 0;
	}
	if (a >= 0x080A0000 && a < 0x080A0028) {
		switch (a & 0x3F) {
		case 0x00: return intWord(s->intPending, false);
		case 0x04: return intWord(s->intPending, true);
		case 0x20: return intWord(s->intMask, false);
		case 0x24: return intWord(s->intMask, true);
		}
		return 0;
	}
	if (a >= 0x08080000 && a < 0x08080088) {
		return s->dma[(a & 0xFF) / 4];
	}
	if (a >= 0x080D0000 && a < 0x080D00A0) {
		return s->bln[(a & 0xFF) / 4];
	}
	switch (a) {
	case 0x08030000: return s->tve;
	case 0x08030040: return s->tveIrq[0];
	case 0x08030044: return s->tveIrq[1];
	case 0x08070000: case 0x08070004: case 0x08070008: return s->fbStart[(a & 15) / 4];
	case 0x0807006C: return 1;
	default:
		if (a == 0x0809002C) return s->blanked;
		// A program steps these once a frame, each its own count to 3
		if (a == 0x08090020) return s->bufSelect;
		if (a == 0x08090018 || a == 0x08090024) return s->otherBuffers[a == 0x08090024];
		if (a == 0x08040000) return s->lcd;
		if (a >= 0x08070000 && a < 0x08070100) return s->miu[(a & 0xFF) / 4];
		break;
	case 0x08210018: return s->csiClock;
	case 0x082100E4: return s->timerClock;
	}
	if (a >= 0x08060000 && a < 0x08060080) {
		uint32_t const o = a & 0x7F;
		if (o == 0x08) return s->cd[2];
		if (o == 0x0C || o == 0x54) return 0;
		return s->cd[o / 4];
	}
	if (a >= 0x08130020 && a < 0x0813003C) {
		return s->i2c[(a - 0x08130020) / 4];
	}
	if (a >= 0x08160000 && a < 0x08166000) {
		struct S29Timer* const t = &s->timer[(a >> 12) & 7];
		switch (a & 0xFFF) {
		case 0x00: return t->ctrl1;
		case 0x04: return t->ctrl2;
		case 0x08: return t->preload;
		case 0x0C: return t->ccp;
		case 0x10: return t->counter & 0xFFFF;
		}
	}
	if (m->debug) {
		fprintf(stderr, "s29: read %08x at %08x\n", a, s->cpu.pc);
	}
	return 0;
}

static void ioWriteInner(struct S29* m, uint32_t a, uint32_t v, uint32_t mask);
static void ioWrite(struct S29* m, uint32_t a, uint32_t v, uint32_t mask) {
	if (IO_LOGGED(m, a)) fprintf(stderr, "s29: io write %08x = %08x/%08x at %08x frame %u\n", a, v, mask, m->s.cpu.pc, m->s.frame);
	ioWriteInner(m, a, v, mask);
}
static void ioWriteInner(struct S29* m, uint32_t a, uint32_t v, uint32_t mask) {
	if (a >= 0x08050000 && a < 0x08052000) {
		uint32_t const o = a & 0x1FFC;
		soundPut(m, o, (soundGet(m, o) & ~mask) | (v & mask));
		soundLines(m);
		return;
	}
	struct S29State* const s = &m->s;
	if (a >= 0x08010000 && a < 0x08020000) {
		uint32_t const o = a & 0xFFFF;
		if (o < 0x100) {
			if (o == 0x84) {
				if (mask & 0xFF) {
					s->ppu[0x84 / 4] &= ~v;
					if (!(s->ppu[0x84 / 4] & s->ppu[0x80 / 4] & 7)) lower(m, IRQ_PPU_VBLANK);
				}
				return;
			}
			merge(&s->ppu[o / 4], v, mask);
			if (o == 0x80) {
				s->ppu[0x84 / 4] &= s->ppu[0x80 / 4];
			}
			return;
		}
		if (o >= 0x1000 && o < 0x1800) merge(&s->charPalette[(o - 0x1000) / 4], v, mask);
		else if (o >= 0x1800 && o < 0x2000) merge(&s->spritePalette[(o - 0x1800) / 4], v, mask);
		else if (o >= 0x2000 && o < 0x2800) merge(&s->hOffset[(o - 0x2000) / 4], v, mask);
		else if (o >= 0x3000 && o < 0x3800) merge(&s->vOffset[(o - 0x3000) / 4], v, mask);
		else if (o >= 0x4000 && o < 0x5000) merge(&s->spriteRam[(o - 0x4000) / 4], v, mask);
		else if (o >= 0x250 && o < 0x260) {
			merge(&s->ppuDma[(o - 0x250) / 4], v, mask);
			if (o == 0x250 && (mask & 1)) {
				if (v & 1) {
					ppuDma(m);
				} else {
					s->ppu[0x84 / 4] &= ~8u;
					lower(m, IRQ_PPU_DMA);
				}
			}
		}
		return;
	}
	if (a >= 0x08200000 && a < 0x08200150) {
		uint8_t const was = s->gpio[0x48], was34 = s->gpio[0x34];
		for (unsigned k = 0; k < 4; k++) {
			if (mask & (0xFFu << (k * 8))) s->gpio[(a & 0x1FF) + k] = (uint8_t) (v >> (k * 8));
		}
		if (m->codePads) padLines(m, was, s->gpio[0x48]);
		if (m->shiftPad && (a & 0x1FC) == 0x34) {
			// The first button out is the program's bit 7. Each was found by what it does in the menus: A
			// confirms and B goes back; what Start and Select stand for isn't known
			static const uint16_t held[8] = { PLUG_RIGHT, PLUG_LEFT, PLUG_DOWN, PLUG_UP, PLUG_START, PLUG_B, PLUG_SELECT, PLUG_A };
			if (s->gpio[0x34] & 4) {
				s->padShift = 0xFF;
				for (unsigned b = 0; b < 8; b++) {
					if (m->buttons & held[b]) s->padShift &= (uint8_t) ~(1u << b);
				}
			} else if (s->gpio[0x34] & ~was34 & 2) {
				s->padShift = (uint8_t) (s->padShift << 1 | 1);
			}
		}
		if (m->eepromB && (a & 0x1FC) == 0x24) {
			i2cMemLines(&s->eeprom, !(s->gpio[0x26] & 0x40) || (s->gpio[0x24] & 0x40), !(s->gpio[0x27] & 2) || (s->gpio[0x25] & 2));
		}
		if (m->i2cBytes && (a & 0x1FC) == 0x48) {   // an open-drain line: high unless driven low
			uint8_t const out = s->gpio[0x48], en = s->gpio[0x49];
			i2cMemLines(&s->eeprom, !(en & 2) || (out & 2), !(en & 1) || (out & 1));
		}
		return;
	}
	if (a >= 0x08150000 && a < 0x08150020) {
		if ((a & 0x1F) == 0 && m->debug) {   // debug runs print what is sent, a line at a time
			static char line[256];
			static unsigned used;
			char const c = (char) (v & 0xFF);
			if (c == '\n' || c == '\r' || used == sizeof line - 1) {
				if (used) fprintf(stderr, "s29: uart: %.*s\n", (int) used, line);
				used = 0;
			}
			if (c != '\n' && c != '\r') line[used++] = c;
		}
		return;
	}
	if (a >= 0x08190000 && a < 0x08190040) {
		unsigned const i = (a & 0x3F) / 4;
		merge(&s->nf[i], v, mask);
		if (m->nand && i == 1) nandCommand(m, (uint8_t) s->nf[1]);
		else if (m->nand && i == 2) nandAddress(m, s->nf[2]);
		else if (m->nand && i == 3) nandWriteData(m, v);   // data to program goes in at +0x0C
		return;
	}
	if (a >= 0x08110000 && a < 0x08110040) {
		merge(&s->spi[(a & 0x3F) / 4], v, mask);
		return;
	}
	if (a >= 0x08000000 && a < 0x08000100) {   // the camera interface: +0x2C asks for a frame
		unsigned const i = (a & 0xFF) / 4;
		if (i == 0x7C / 4) {   // status: writing a bit acknowledges it (bit 2: a frame has come in)
			s->csi[i] &= ~(v & mask);
			if (!(s->csi[i] & s->csi[0x80 / 4])) lower(m, IRQ_CSI_FRAME);
			if (!(s->csi[i] & s->csi[0x78 / 4] & 2)) lower(m, IRQ_CSI_CAPTURE);
			return;
		}
		merge(&s->csi[i], v, mask);
		if (i == 0x2C / 4 && (v & mask & 1)) s->csiCapture = true;
		return;
	}
	if (a >= 0x08180000 && a < 0x08180020) {   // SD with no card: every command times out
		unsigned const i = (a & 0x1F) / 4;
		if (i == 5) return;
		merge(&s->sd[i], v, mask);
		if (i == 2 && (s->sd[2] & 0x80)) {
			s->sd[5] |= (1u << 2) | (1u << 9);
		}
		return;
	}
	if (a >= 0x080A0000 && a < 0x080A0028) {
		switch (a & 0x3F) {
		case 0x00: s->intPending = intBits(s->intPending, (intWord(s->intPending, false) & ~mask) | (v & mask), false); break;
		case 0x04: s->intPending = intBits(s->intPending, (intWord(s->intPending, true) & ~mask) | (v & mask), true); break;
		case 0x20: s->intMask = intBits(s->intMask, (intWord(s->intMask, false) & ~mask) | (v & mask), false); intScan(m); break;
		case 0x24: s->intMask = intBits(s->intMask, (intWord(s->intMask, true) & ~mask) | (v & mask), true); intScan(m); break;
		}
		return;
	}
	if (a >= 0x080D0000 && a < 0x080D00A0) {
		unsigned const i = (a & 0xFF) / 4;
		if (i == 0x18 / 4) {   // IRQ control: bit 24 written as 1 clears the status and lowers the line
			merge(&s->bln[i], v & ~(1u << 24), mask & ~(1u << 24));
			if (v & mask & (1u << 24)) {
				s->bln[i] &= ~(1u << 8);
				lower(m, IRQ_BLN);
			}
			return;
		}
		merge(&s->bln[i], v, mask);
		if (i == 0x14 / 4 && (s->bln[i] & (1u << 24))) blnRun(m);
		return;
	}
	if (a >= 0x08080000 && a < 0x08080088) {
		unsigned const i = (a & 0xFF) / 4;
		static const uint8_t vector[4] = { 37, 36, 33, 32 };
		if (i == 1) {   // done bits: a 1 clears
			for (unsigned n = 0; n < 4; n++) {
				if (v & mask & (1u << n)) {
					s->dma[1] &= ~(1u << n);
					lower(m, vector[n]);
				}
			}
		} else if (i == 0x7C / 4) {
			for (unsigned n = 0; n < 4; n++) {
				if (v & mask & (1u << n)) {
					s->dma[0] &= ~(1u << n);
					s->dma[1] &= ~(1u << n);
					lower(m, vector[n]);
					for (unsigned r = 0x08; r <= 0x6C; r += 0x10) s->dma[r / 4 + n] = 0;
				}
			}
		} else {
			merge(&s->dma[i], v, mask);
			if (i >= 0x6C / 4 && i < 0x7C / 4 && (s->dma[i] & 0x80) && !(s->dma[0] & (1u << (i - 0x6C / 4)))) {
				s->dma[0] |= 1u << (i - 0x6C / 4);
				dmaStart(m, i - 0x6C / 4);
			}
		}
		return;
	}
	switch (a) {
	case 0x08030040: merge(&s->tveIrq[0], v, mask & 3); return;
	case 0x08030044:
		if (v & mask & 1) {
			s->tveIrq[1] &= ~1u;
			lower(m, IRQ_TV_VBLANK);
		}
		return;
	case 0x08030000:
		merge(&s->tve, v, mask & 0xFFFF);
		screenSize(m);
		return;
	case 0x0803000C: merge(&s->fade, v, mask & 0xFF); return;
	case 0x08070000: case 0x08070004: case 0x08070008: merge(&s->fbStart[(a & 15) / 4], v, mask); return;
	case 0x0809002C: merge(&s->blanked, v, mask); return;
	case 0x08090020: merge(&s->bufSelect, v, mask & 3); return;
	case 0x08090018: case 0x08090024: merge(&s->otherBuffers[a == 0x08090024], v, mask & 3); return;
	case 0x08040000: merge(&s->lcd, v, mask); return;
	default:
		if (a >= 0x08070000 && a < 0x08070100) {
			merge(&s->miu[(a & 0xFF) / 4], v, mask);
			return;
		}
		break;
	case 0x08210018: merge(&s->csiClock, v, mask); return;
	case 0x082100E4: merge(&s->timerClock, v, mask & 0xFFFF); return;
	}
	if (a >= 0x0821006C && a <= 0x08210080) {
		struct S29Timer* const t = &s->timer[(a - 0x0821006C) / 4];
		t->run = (uint8_t) (v & 1);
		if (v & 2) {
			t->counter = t->preload & 0xFFFF;
		}
		return;
	}
	if (a >= 0x08060000 && a < 0x08060080) {
		uint32_t const o = a & 0x7F;
		if (o == 0x0C) {
			if (mask & 0xFF) {
				uint32_t const at = s->cd[1] & 0xFFFF;
				if (v & 1) {
					s->cd[2] = dspRead(m, at);
				} else {
					dspWrite(m, at, (uint8_t) s->cd[2]);
				}
			}
			return;
		}
		merge(&s->cd[o / 4], v, mask);
		return;
	}
	if (a >= 0x08130020 && a < 0x0813003C) {
		unsigned const i = (a - 0x08130020) / 4;
		if (i == 1) {
			merge(&s->i2c[1], v, mask & 2);
			if (mask & 0xFF) {
				s->i2c[1] &= ~1u;
				lower(m, IRQ_I2C);
			}
			return;
		}
		merge(&s->i2c[i], v, mask);
		if (i == 0) {
			i2cConfig(m);
		}
		return;
	}
	if (a >= 0x08160000 && a < 0x08166000) {
		struct S29Timer* const t = &s->timer[(a >> 12) & 7];
		switch (a & 0xFFF) {
		case 0x00:
			merge(&t->ctrl1, v, mask);
			if (mask & 0xFF000000) {
				t->ctrl1 &= ~(1u << 26);
				lower(m, IRQ_TIMER);
			}
			return;
		case 0x04: merge(&t->ctrl2, v, mask); return;
		case 0x08:
			merge(&t->preload, v, mask);
			t->counter = t->preload & 0xFFFF;
			return;
		case 0x0C: merge(&t->ccp, v, mask); return;
		case 0x10:
			merge(&t->up, v, mask);
			t->counter = t->up & 0xFFFF;
			return;
		}
	}
	if (m->debug) {
		fprintf(stderr, "s29: write %08x = %08x/%08x at %08x\n", a, v, mask, s->cpu.pc);
	}
}

// The bus
static inline uint8_t* memAt(struct S29* m, uint32_t a, bool write) {
	if (a < 0x08000000) {
		// The CPU's local memory lies over the RAM where the program put it, while cache control bit 3
		// is on. Its size is taken as 8 KB: one program uses 0x1200 bytes of it
		if (!((a ^ m->s.cpu.cr[SCORE_LDMPFN]) & 0x1FFFE000) && (m->s.cpu.cr[SCORE_CCR] & 8)) {
			return m->s.ldm + (a & 0x1FFF);
		}
		return m->ram + (a & (m->ramSize - 1));
	}
	if (a >= 0x0A000000 && a < 0x0A004000) {
		return m->s.sram + (a & 0x3FFF);
	}
	if (write) {
		return NULL;
	}
	if (a >= 0x0B000000 && a < 0x0B008000 && m->internal) {
		return (uint8_t*) m->internal + ((a & 0x7FFF) % m->internalSize);
	}
	if (a >= 0x10000000 && m->bios) {
		return (uint8_t*) m->bios + ((a & 0xFFFFF) % m->biosSize);
	}
	return NULL;
}

uint32_t scoreRead32(void* bus, uint32_t a) {
	struct S29* const m = bus;
	a &= 0x1FFFFFFF;
	uint8_t const* const p = memAt(m, a, false);
	return p ? rd32le(p) : ioRead(m, a);
}
uint16_t scoreRead16(void* bus, uint32_t a) {
	struct S29* const m = bus;
	a &= 0x1FFFFFFF;
	uint8_t const* const p = memAt(m, a, false);
	return p ? (uint16_t) (p[0] | p[1] << 8) : (uint16_t) (ioRead(m, a & ~3u) >> ((a & 2) * 8));
}
uint8_t scoreRead8(void* bus, uint32_t a) {
	struct S29* const m = bus;
	a &= 0x1FFFFFFF;
	uint8_t const* const p = memAt(m, a, false);
	return p ? *p : (uint8_t) (ioRead(m, a & ~3u) >> ((a & 3) * 8));
}
void scoreWrite32(void* bus, uint32_t a, uint32_t v) {
	struct S29* const m = bus;
	a &= 0x1FFFFFFF;
	uint8_t* const p = memAt(m, a, true);
	if (p) wr32le(p, v);
	else ioWrite(m, a, v, 0xFFFFFFFF);
}
void scoreWrite16(void* bus, uint32_t a, uint16_t v) {
	struct S29* const m = bus;
	a &= 0x1FFFFFFF;
	uint8_t* const p = memAt(m, a, true);
	if (p) {
		p[0] = (uint8_t) v;
		p[1] = (uint8_t) (v >> 8);
	} else {
		unsigned const sh = (a & 2) * 8;
		ioWrite(m, a & ~3u, (uint32_t) v << sh, 0xFFFFu << sh);
	}
}
void scoreWrite8(void* bus, uint32_t a, uint8_t v) {
	struct S29* const m = bus;
	a &= 0x1FFFFFFF;
	uint8_t* const p = memAt(m, a, true);
	if (p) {
		*p = v;
	} else {
		unsigned const sh = (a & 3) * 8;
		ioWrite(m, a & ~3u, (uint32_t) v << sh, 0xFFu << sh);
	}
}

// Video. The picture unit reads its maps and graphics from RAM a 32-bit word at a time.
static inline uint32_t vram32(struct S29* m, uint32_t a) {
	return scoreRead32(m, a & ~3u);
}
static inline uint32_t expand(uint32_t c, bool rgb565) {
	uint32_t r, g, b;
	if (rgb565) {
		r = (c >> 11) & 31;
		g = (c >> 5) & 63;
		b = c & 31;
		g = (g << 2) | (g >> 4);
	} else {
		r = (c >> 10) & 31;
		g = (c >> 5) & 31;
		b = c & 31;
		g = (g << 3) | (g >> 2);
	}
	r = (r << 3) | (r >> 2);
	b = (b << 3) | (b >> 2);
	return r << 16 | g << 8 | b;
}
// Puts colour c at (x, y), mixed with what is there at destination weight b of 63 when b isn't 0
static inline void plot(struct S29* m, int x, int y, uint32_t c, unsigned b) {
	if (x < 0 || y < 0 || x >= (int) m->width || y >= (int) m->height) {
		return;
	}
	uint32_t* const d = &m->screen[y * m->width + x];
	if (b) {
		bool const sub = m->s.ppu[0x0C / 4] & 1;
		uint32_t out = 0;
		for (unsigned sh = 0; sh < 24; sh += 8) {
			int const dc = (int) ((*d >> sh) & 0xFF), sc = (int) ((c >> sh) & 0xFF);
			int v = sub ? dc * (int) b / 63 - sc * (63 - (int) b) / 63 : dc * (int) b / 63 + sc * (63 - (int) b) / 63;
			v = v < 0 ? 0 : v > 255 ? 255 : v;
			out |= (uint32_t) v << sh;
		}
		c = out;
	}
	*d = c;
}
// A 16-bit colour from a layer; false when it is see-through
static inline bool layerColour(struct S29* m, uint32_t c, bool rgb565, uint32_t* out) {
	if (rgb565) {
		uint32_t const key = m->s.ppu[0x10 / 4];
		if ((key & 0x10000) && (c & 0xFFFF) == (key & 0xFFFF)) {
			return false;
		}
	} else if (c & 0x8000) {
		return false;
	}
	*out = expand(c, rgb565);
	return true;
}

static void drawLayer(struct S29* m, unsigned n) {
	uint32_t const* const r = &m->s.ppu[(0x20 + n * 0x1C) / 4];
	uint32_t const attr = r[2], ctrl = r[3], nptr = r[4], level = r[6] & 0xFF;
	uint32_t const buf = m->s.ppu[(0xA0 + n * 12) / 4];
	int const sx = (int) ((r[0] & 0x3FF) ^ 0x200) - 0x200, sy = (int) ((r[1] & 0x1FF) ^ 0x100) - 0x100;
	bool const rgb565 = ctrl & (1u << 12), single = ctrl & 4;
	unsigned const blend = (ctrl & (1u << 8)) ? level : 0;
	int const w = (int) m->width, h = (int) m->height;
	uint32_t colour;
	// A bitmap: a row table of halfword offsets, to 16-bit colours when control bit 7 or 12 is set
	// (emu293's notes), else to palette pixels as the sprites have them
	bool const direct = ctrl & (1u << 7 | 1u << 12);
	if ((ctrl & 1) && !direct) {
		unsigned const bits = ((attr & 3) + 1) * 2, bank = ((attr >> 8) & 31) * 16;
		for (int y = 0; y < h; y++) {
			int const v = y + sy;
			if (v < 0) continue;
			uint32_t const row = buf + vram32(m, nptr + (single ? 0 : (uint32_t) v) * 4) * 2;
			for (int x = 0; x < w; x++) {
				int const u = x + sx;
				if (u < 0) continue;
				unsigned pen = 0;
				for (unsigned k = 0; k < bits; k += 2) {
					uint32_t const at = (uint32_t) u * bits + k, a = row + at / 8;
					pen = pen << 2 | ((vram32(m, a) >> ((a & 3) * 8 + 6 - at % 8)) & 3);
				}
				uint32_t const c = m->s.charPalette[(bank + pen) & 0x1FF] & 0xFFFF;
				if (layerColour(m, c, false, &colour)) plot(m, x, y, colour, blend);
			}
		}
		return;
	}
	if (ctrl & 1) {
		for (int y = 0; y < h; y++) {
			int const v = y + sy;
			if (v < 0) continue;
			uint32_t const row = buf + vram32(m, nptr + (single ? 0 : (uint32_t) v) * 4) * 2;
			for (int x = 0; x < w; x++) {
				int const u = x + sx;
				if (u < 0) continue;
				uint32_t const word = vram32(m, row + (uint32_t) u * 2);
				uint32_t const c = (u & 1) ? word >> 16 : word & 0xFFFF;
				if (layerColour(m, c, rgb565, &colour)) plot(m, x, y, colour, blend);
			}
		}
		return;
	}
	unsigned const bpp = ((attr & 3) + 1) * 2, tw = 8u << ((attr >> 4) & 3), th = 8u << ((attr >> 6) & 3);
	unsigned const bank = ((attr >> 8) & 31) * 16;
	// The map is as wide and as high as the next powers of two past the picture, and wraps round both ways
	// when it scrolls (one program leaves a layer at line 255 to show it from the top)
	unsigned const mapWidth = m->width > 512 ? 1024 : 512, mapHeight = m->height > 256 ? 512 : 256, perRow = mapWidth / tw;
	uint32_t const tileBytes = tw * th * bpp / 8, rowBytes = tw * bpp / 8;
	for (int y = 0; y < h; y++) {
		unsigned const v = (unsigned) (y + sy) & (mapHeight - 1);
		unsigned const mapRow = single ? 0 : v / th, cy = v % th;
		for (int x = 0; x < w; x++) {
			unsigned const u = (unsigned) (x + sx) & (mapWidth - 1);
			unsigned const col = u / tw, cx = u % tw;
			uint32_t const at = nptr + (mapRow * perRow + col) * 2;
			uint32_t const mw = vram32(m, at);
			uint32_t const tile = (at & 2) ? mw >> 16 : mw & 0xFFFF;
			uint32_t const bit = cx * bpp;
			uint32_t const from = buf + tile * tileBytes + cy * rowBytes;
			unsigned pen = 0;
			for (unsigned k = 0; k < bpp; k += 2) {   // a bitstream, most significant first, as the sprites are
				uint32_t const a = from + (bit + k) / 8;
				pen = pen << 2 | ((vram32(m, a) >> ((a & 3) * 8 + 6 - (bit + k) % 8)) & 3);
			}
			uint32_t const c = m->s.charPalette[(bank + pen) & 0x1FF] & 0xFFFF;
			if (layerColour(m, c, rgb565, &colour)) plot(m, x, y, colour, blend);
		}
	}
}

enum { SPRITES = 512 };   // what sprite RAM holds
// A sprite (layout from MAME's notes, with emu293's notes for what MAME lacks: direct colour, the
// bitstream packing at every depth, the wrap points and the blend direction). Rotation and zoom
// (word 0 bits 31..28) are not drawn yet.
static void drawSprite(struct S29* m, unsigned i) {
	uint32_t const w0 = m->s.spriteRam[i * 2], w1 = m->s.spriteRam[i * 2 + 1];
	uint32_t const number = w0 & 0xFFFF;
	if (!number) {   // picture 0 isn't drawn: one program gives it to every sprite it parks off the screen,
		return;       // some at an x that wraps back onto it
	}
	// One program writes x as a signed 16-bit number, past both ends of the ten bits used here, so the high
	// bits alone don't mean direct colour. Its sprites always name a palette depth; the program that does
	// use direct colour leaves that field 0. Inferred from those two programs, not from documentation.
	bool const direct = (w0 & (1u << 26)) && !(w1 & 3), rgb565 = direct && (w0 & (1u << 27));
	unsigned const bpp = direct ? 16 : ((w1 & 3) + 1) * 2, sw = 8u << ((w1 >> 4) & 3), sh = 8u << ((w1 >> 6) & 3);
	unsigned const bank = ((w1 >> 8) & 31) * 16;
	bool const fx = w1 & 4, fy = w1 & 8;
	unsigned const blend = (w1 & 0x8000) ? w1 >> 26 : 0;   // the destination's weight
	int x = (int) ((w0 >> 16) & 0x3FF), y = (int) ((w1 >> 16) & 0x3FF);
	// They wrap round where the layers' maps do: one program has its left column at 511 and its top row at 247
	int const across = m->width > 512 ? 1024 : 512, down = m->height > 256 ? 512 : 256;
	x &= across - 1;
	y &= down - 1;
	if (x > across - (int) sw) x -= across;
	if (y > down - (int) sh) y -= down;
	uint32_t const base = m->s.ppu[0xD0 / 4] + number * (sw * sh * bpp / 8);
	for (unsigned py = 0; py < sh; py++) {
		for (unsigned px = 0; px < sw; px++) {
			uint32_t const bit = (py * sw + px) * bpp;
			uint32_t colour;
			if (direct) {   // little-endian halfwords
				uint32_t const a = base + bit / 8, word = vram32(m, a);
				if (!layerColour(m, (a & 2) ? word >> 16 : word & 0xFFFF, rgb565, &colour)) continue;
			} else {   // a bitstream, most significant bit of each byte first
				unsigned pen = 0;
				for (unsigned k = 0; k < bpp; k++) {
					uint32_t const at = bit + k, a = base + at / 8;
					pen = pen << 1 | ((vram32(m, a) >> ((a & 3) * 8 + 7 - at % 8)) & 1);
				}
				uint32_t const c = m->s.spritePalette[(bank + pen) & 0x1FF] & 0xFFFF;
				if (c & 0x8000) continue;
				colour = expand(c, false);
			}
			plot(m, x + (int) (fx ? sw - 1 - px : px), y + (int) (fy ? sh - 1 - py : py), colour, blend);
		}
	}
}

static void render(struct S29* m) {
	size_t const n = (size_t) m->width * m->height;
	memset(m->screen, 0, n * sizeof *m->screen);
	// TVE control bit 11 is on while a program plays a movie, and off when it goes back to the PPU with
	// the same buffer selected (seen in one program; what the bit is called isn't known)
	bool const movieOut = m->s.tve & 0x800;
	// A buffer the PPU itself draws into (+0xC4 on) holds its picture, which is drawn straight to the screen here
	uint32_t const shown = m->s.bufSelect < 3 ? m->s.fbStart[m->s.bufSelect] : 0;
	bool const drawn = shown && (shown == m->s.ppu[0xC4 / 4] || shown == m->s.ppu[0xC8 / 4] || shown == m->s.ppu[0xCC / 4]);
	if (m->s.bufSelect < 3 && (movieOut || (shown && !drawn))) {   // the TV encoder's own RGB565 frame
		uint32_t start = m->s.fbStart[m->s.bufSelect];
		// With none set, it shows the video decoder's frames, whose three buffers are elsewhere
		static const uint8_t movie[3] = { 0x44, 0x48, 0x64 };
		if (!start) start = m->s.miu[movie[m->s.bufSelect] / 4];
		bool const interlaced = m->s.tve & 1;
		for (unsigned y = 0; y < m->height; y++) {
			unsigned const sy = interlaced ? y : y & ~1u;
			for (unsigned x = 0; x < m->width; x++) {
				uint32_t const a = start + (sy * m->width + x) * 2;
				uint32_t const word = vram32(m, a);
				m->screen[y * m->width + x] = expand((a & 2) ? word >> 16 : word & 0xFFFF, true);
			}
		}
	} else if (m->s.ppu[0] & (1u << 12)) {
		for (unsigned depth = 0; depth < 4; depth++) {
			for (unsigned l = 0; l < 3; l++) {
				uint32_t const* const r = &m->s.ppu[(0x20 + l * 0x1C) / 4];
				if ((r[3] & 8) && ((r[2] >> 13) & 3) == depth) {
					drawLayer(m, l);
				}
			}
			if (m->s.ppu[1] & 1) {
				// Sprites 0 to count - 1: all of them from power-on (two programs never set it), none at 0
				unsigned const count = m->s.ppu[2] == SPRITES ? SPRITES : m->s.ppu[2] & 0x1FF;
				for (unsigned i = 0; i < count; i++) {
					if (((m->s.spriteRam[i * 2 + 1] >> 13) & 3) == depth) {
						drawSprite(m, i);
					}
				}
			}
		}
	}
	// The fade is the TV encoder's: a handheld's own LCD shows the picture as it is
	uint32_t const fade = m->s.lcd & 1 ? 0 : m->s.fade & 0xFF;
	if (fade) {
		for (size_t i = 0; i < n; i++) {
			uint32_t const c = m->screen[i];
			m->screen[i] = (((c >> 16) & 0xFF) * (255 - fade) / 255) << 16 | (((c >> 8) & 0xFF) * (255 - fade) / 255) << 8 |
			               ((c & 0xFF) * (255 - fade) / 255);
		}
	}
}

// What the gun's infrared camera sees: 128 x 96 brightness values of 16 bits (the programs' own code
// clears its border and takes above 0x640 as lit; spots smaller than about 7 x 7 are passed over),
// dark but for the two lamps beside the screen. They
// sit in the middle of the view when the gun points at the middle of the screen and move against the
// aim. How far, and how the lamps look, is a guess to be tuned against the programs' calibration.
enum { CAM_W = 128, CAM_H = 96, CAM_LIT = 0x0FE0, CAM_REACH_X = 40, CAM_REACH_Y = 30, CAM_GAP = 12, CAM_LAMP_R = 3 };
static void camFrame(struct S29* m) {
	uint32_t const at = m->s.csi[0x20 / 4] & (m->ramSize - 1);
	if (at + CAM_W * CAM_H * 2 > m->ramSize) return;
	uint8_t* const p = m->ram + at;
	memset(p, 0, CAM_W * CAM_H * 2);
	int const cx = CAM_W / 2 - m->aim[0] * CAM_REACH_X / 32768, cy = CAM_H / 2 - m->aim[1] * CAM_REACH_Y / 32768;
	for (int lamp = 0; lamp < 2; lamp++) {
		int const lx = cx + (lamp * 2 - 1) * CAM_GAP;
		for (int y = cy - CAM_LAMP_R; y <= cy + CAM_LAMP_R; y++) {
			for (int x = lx - CAM_LAMP_R; x <= lx + CAM_LAMP_R; x++) {
				if (x < 1 || y < 1 || x >= CAM_W - 1 || y >= CAM_H - 1) continue;
				p[(y * CAM_W + x) * 2] = (uint8_t) CAM_LIT;
				p[(y * CAM_W + x) * 2 + 1] = (uint8_t) (CAM_LIT >> 8);
			}
		}
	}
}

// What an ordinary camera sees: sky, grass and a smiling face that the stick moves about, in RGB565. Control bit 19
// scales it to the size in +0x38, for the viewfinder; else it is the sensor's own 640 by 480, as a photo is taken
static uint32_t sceneColour(const struct S29* m, int x, int y, int w, int h) {
	int const r = h / 4, dx = x - w / 2 - m->aim[0] * (w / 2 - r) / 32768, dy = y - h / 2 - m->aim[1] * (h / 2 - r) / 32768;
	int const away = dx * dx + dy * dy, eye = (dx < 0 ? -dx : dx) - r * 3 / 8;
	if (away <= r * r) {
		bool const eyes = eye * eye * 4 + (dy + r / 4) * (dy + r / 4) <= r * r / 36;
		bool const smile = dy > r / 5 && away <= r * r * 4 / 9 && away >= r * r * 11 / 36;
		return eyes || smile || away >= r * r * 15 / 16 ? 0x402010 : 0xF8D040;
	}
	return y > h * 2 / 3 ? 0x309830 : 0x4090E0 + (uint32_t) (y * 90 / h) * 0x010100;
}

static void cameraView(struct S29* m) {
	uint32_t const* const r = m->s.csi;
	bool const scaled = r[0] & 1u << 19;
	unsigned const w = scaled ? r[0x38 / 4] & 0x7FE : 640, h = scaled ? r[0x38 / 4] >> 16 & 0x7FF : 480;
	uint32_t const at = r[0x20 / 4] & (m->ramSize - 1) & ~1u;
	if (!(r[0] & m->s.csiClock & 1) || !w || !h || w > 640 || h > 480 || at + w * h * 2 > m->ramSize) {
		return;
	}
	uint8_t* p = m->ram + at;
	for (unsigned y = 0; y < h; y++) {
		for (unsigned x = 0; x < w; x++, p += 2) {
			uint32_t const c = sceneColour(m, (int) x, (int) y, (int) w, (int) h);
			uint32_t const v = (c >> 19 & 31) << 11 | (c >> 10 & 63) << 5 | (c >> 3 & 31);
			p[0] = (uint8_t) v;
			p[1] = (uint8_t) (v >> 8);
		}
	}
}

unsigned s29RunFrame(struct S29* m, uint32_t* picture, int16_t* sound, unsigned soundMax) {
	m->sound = sound;
	m->soundFrames = 0;
	m->soundMax = soundMax;
	unsigned const lines = frameLines(m), clocks = lineClocks(m);
	for (unsigned line = 0; line < lines; line++) {
		m->s.line = line;
		if (line == 0) {
			if (!m->i2cBytes) {
				cameraView(m);
			}
			if (m->s.csiCapture) {   // the frame asked for has come in
				m->s.csiCapture = false;
				if (m->i2cBytes) camFrame(m);
				m->s.csi[0x2C / 4] &= ~1u;
				m->s.csi[0x7C / 4] |= 4;
				if (m->s.csi[0x80 / 4] & 4) raise(m, IRQ_CSI_FRAME);
				if (m->s.csi[0x78 / 4] & 2) {   // a still's own end
					m->s.csi[0x7C / 4] |= 2;
					raise(m, IRQ_CSI_CAPTURE);
				}
			}
			if (m->s.ppu[0x80 / 4] & 2) {
				m->s.ppu[0x84 / 4] |= 2;
				raise(m, IRQ_PPU_VBLANK);
			}
			if (m->s.tveIrq[0] & 2) {
				m->s.tveIrq[1] |= 1;
				raise(m, IRQ_TV_VBLANK);
			}
		}
		if (line == m->height) {
			// Programs change the fade and swap buffers when they find this set, then write 0: taken as
			// a mark each vertical blank leaves
			m->s.blanked = 1;
			render(m);
			if (m->s.ppu[0x80 / 4] & 1) {
				m->s.ppu[0x84 / 4] |= 1;
				raise(m, IRQ_PPU_VBLANK);
			}
			if (m->s.tveIrq[0] & 1) {
				m->s.tveIrq[1] |= 1;
				raise(m, IRQ_TV_VBLANK);
			}
		}
		scoreRun(&m->s.cpu, m, (int) (clocks * CPU_PER_PIXEL));
		timersRun(m, clocks);
		i2cRun(m, clocks);
		for (m->s.soundClock += clocks; m->s.soundClock >= 384; m->s.soundClock -= 384) {
			soundTick(m);
		}
		soundLines(m);
	}
	m->s.frame++;
	if (m->debug && getenv("SPG29X_EEPROM")) {
		FILE* const f = fopen(getenv("SPG29X_EEPROM"), "wb");
		if (f) {
			fwrite(m->s.eeprom.data, 1, sizeof m->s.eeprom.data, f);
			fclose(f);
		}
	}
	if (m->debug && getenv("SPG29X_DUMP") && m->s.frame == strtoul(getenv("SPG29X_DUMP_AT") ? getenv("SPG29X_DUMP_AT") : "100", NULL, 10)) {
		FILE* const f = fopen(getenv("SPG29X_DUMP"), "wb");
		if (f) {
			fwrite(m->ram, 1, m->ramSize, f);
			fclose(f);
		}
		fprintf(stderr, "s29: pc %08x psr %08x cr %08x cr3 %08x pending %016llx mask %016llx\n", m->s.cpu.pc, m->s.cpu.cr[0],
		        m->s.cpu.cr[1], m->s.cpu.cr[3], (unsigned long long) m->s.cpu.pending, (unsigned long long) m->s.intMask);
		fprintf(stderr, "s29: tve %08x buf %u fb %08x %08x %08x ppu0 %08x layers %08x %08x %08x sprites %08x\n", m->s.tve,
		        m->s.bufSelect, m->s.fbStart[0], m->s.fbStart[1], m->s.fbStart[2], m->s.ppu[0], m->s.ppu[0x2C / 4],
		        m->s.ppu[0x48 / 4], m->s.ppu[0x64 / 4], m->s.ppu[1]);
		for (unsigned i = 0; i < 0x100 / 4; i++) {
			if (m->s.ppu[i]) fprintf(stderr, "s29: ppu %02x = %08x\n", i * 4, m->s.ppu[i]);
		}
		fprintf(stderr, "s29: fade %08x\n", m->s.fade);
		fprintf(stderr, "s29: eeprom");
		for (unsigned i = 0; i < 32; i++) fprintf(stderr, " %02x", m->s.eeprom.data[i]);
		fprintf(stderr, "\n");
		for (unsigned i = 0; i < 32; i++) {
			fprintf(stderr, "r%u=%08x%s", i, m->s.cpu.r[i], i % 8 == 7 ? "\n" : " ");
		}
		for (unsigned i = 0; i < 64; i++) {
			unsigned const k = (scoreJumpAt + i) & 63;
			fprintf(stderr, "jump %08x -> %08x\n", scoreJumps[k][0], scoreJumps[k][1]);
		}
	}
	memcpy(picture, m->screen, (size_t) m->width * m->height * sizeof *picture);
	return m->soundFrames;
}

void s29Buttons(struct S29* m, unsigned buttons, const int16_t* stick) {
	m->buttons = buttons;
	m->aim[0] = stick[0];
	m->aim[1] = stick[1];
}

void s29Reset(struct S29* m) {
	memcpy(m->eepromKept, m->s.eeprom.data, sizeof m->eepromKept);   // the EEPROM keeps what it holds
	memset(&m->s, 0, sizeof m->s);
	memset(m->ram, 0, m->ramSize);
	m->s.bufSelect = 3;
	m->s.ppu[2] = SPRITES;
	m->s.tve = 1u << 2;   // VGA until the program says
	m->s.random = 1;
	s29SoundReset(&m->s.sound);
	i2cMemReset(&m->s.eeprom, m->eepromB ? m->eepromB : 2048);
	memcpy(m->s.eeprom.data, m->eepromKept, sizeof m->s.eeprom.data);
	m->s.sd[5] = 0x0000000C;
	m->s.sd[6] = 0x02000954;
	screenSize(m);
	scoreReset(&m->s.cpu, 0x9F000000);
	m->s.cpu.cr[29] = 0x20000000;
	if (m->copies) {
		uint32_t const at = m->load & (m->ramSize - 1);
		uint32_t const n = m->length < m->ramSize - at ? m->length : m->ramSize - at;
		memcpy(m->ram + at, m->program, n);
		m->s.cpu.pc = m->entry;
		m->s.cpu.r[0] = m->stack;
		wr32le(m->ram + 0xFFFFF8, 0x12345678);   // what the boot ROM leaves after a load
	}
	memset(m->screen, 0, sizeof m->screen);
}

// A boot header: a magic word ending F7, then the load address, end and entry
static bool bootHeader(const uint8_t* p, size_t size, size_t at, uint32_t* load, uint32_t* end, uint32_t* entry) {
	if (at + 12 > size) {
		return false;
	}
	*load = rd32le(p + at);
	*end = rd32le(p + at + 4);
	*entry = rd32le(p + at + 8);
	return (*load >> 24) == 0xA0 && *end > *load && *end - *load <= S29_RAM && (*entry >> 24) == 0xA0;
}

// A NAND's page data, as its own loader reads it
static const uint8_t* nandPage(const struct S29* m, uint32_t page) {
	size_t const o = (size_t) page * (m->page + m->spare);
	return o + m->page <= m->nandSize ? m->nand + o : NULL;
}
static bool nandBad(const struct S29* m, uint32_t block, uint32_t pages) {
	if (!m->spare) {
		return false;
	}
	const uint8_t* const p = nandPage(m, block * pages);
	return !p || (p[m->page] != 0xFF && p[m->page + 5] != 0xFF);
}
// The second stage the boot loaders find: a header page (load, end, entry, then the program's first
// block and its length in blocks, at offsets that differ between loaders) and the program from the
// start of its block, its blocks in order with bad ones passed over. Found by the jump table that
// starts every program.
static bool nandBoot(struct S29* m) {
	uint32_t const pages = m->page == 512 ? 32 : 64, blockBytes = pages * m->page;
	for (uint32_t pg = 0; pg < 0x100; pg++) {
		const uint8_t* const h = nandPage(m, pg);
		if (!h) break;
		uint32_t const load = rd32le(h), end = rd32le(h + 4), entry = rd32le(h + 8);
		if ((load & 0xFF0001FF) != 0xA00001FC || end <= load || end - load > S29_RAM || (entry >> 24) != 0xA0) {
			continue;
		}
		for (unsigned f = 0x0C; f <= 0x18; f += 4) {
			uint32_t const first = rd32le(h + f);
			if (!first || first >= 0x1000 || first * pages <= pg) continue;
			const uint8_t* const p = nandPage(m, first * pages);
			if (!p || rd32le(p) != rd32le(p + 4) || rd32le(p) == 0 || rd32le(p) == 0xFFFFFFFF) continue;
			uint32_t const length = end - load + 1;
			free(m->image);
			m->image = malloc(length + blockBytes);
			if (!m->image) return false;
			uint32_t done = 0;
			for (uint32_t b = first; done < length && b < 0x10000; b++) {
				if (nandBad(m, b, pages)) continue;
				for (uint32_t i = 0; i < pages && done < length; i++) {
					const uint8_t* const d = nandPage(m, b * pages + i);
					if (!d) break;
					memcpy(m->image + done, d, m->page);
					done += m->page;
				}
			}
			m->program = m->image;
			m->length = length < done ? length : done;
			m->load = load;
			m->entry = entry;
			m->copies = true;
			return true;
		}
	}
	return false;
}

static void semihostPrint(const char* text, uint32_t length) {
	fprintf(stderr, "s29: host: %.*s\n", (int) length, text);
}

// The spare area's error-correcting code, as the units' own loaders use it: for each 256 bytes, 16 line
// parity bits then 6 column parity bits (inverted), at +13 for the first half of each 512 bytes and +8
// for the second. It says which bit of a half is wrong when one is. Checked against a dump: 98.7% of
// its halves match, and nearly all the rest are one bit out, one of them in its program.
static uint32_t nandEcc(const uint8_t* d, const uint8_t* table) {   // table: each byte's parity (bit 3) and column (bits 2-0)
	unsigned line = 0, lineNot = 0, sum = 0;
	for (unsigned i = 0; i < 256; i++) {
		uint8_t const t = table[d[i]];
		sum ^= t;
		if (t & 8) {
			line ^= i;
			lineNot ^= ~i & 0xFF;
		}
	}
	unsigned const col = sum & 7, colNot = sum & 8 ? ~sum & 7 : col;
	uint32_t ecc = 0;
	for (unsigned k = 0; k < 8; k++) ecc |= (uint32_t) ((line >> k & 1) << 1 | (lineNot >> k & 1)) << (2 * k);
	for (unsigned k = 0; k < 3; k++) ecc |= (uint32_t) (((col >> k & 1) << 1 | (colNot >> k & 1)) ^ 3) << (16 + 2 * k);
	return ecc;
}
static void nandCorrect(uint8_t* nand, size_t pages, size_t page, size_t spare, bool debug) {
	uint8_t table[256];
	for (unsigned v = 0; v < 256; v++) {
		uint8_t t = 0;
		for (unsigned k = 0; k < 8; k++) {
			if (v >> k & 1) t ^= (uint8_t) (8 | k);
		}
		table[v] = t;
	}
	// First a sample from all through the dump, to see that it has this code; then every page
	size_t const step = pages / 1024 ? pages / 1024 : 1;
	unsigned long checked = 0, right = 0, fixed = 0;
	for (int pass = 0; pass < 2; pass++) {
		if (pass && (checked < 64 || right * 10 < checked * 9)) return;
		for (size_t i = 0; i < pages; i += pass ? 1 : step) {
			uint8_t* const p = nand + i * (page + spare);
			for (size_t h = 0; h < page / 256; h++) {
				uint8_t const* const e = p + page + (h / 2) * 16 + (h & 1 ? 8 : 13);
				if ((e[0] & e[1] & e[2]) == 0xFF) continue;   // never written
				uint32_t const d = nandEcc(p + h * 256, table) ^ (e[0] | (uint32_t) e[1] << 8 | (uint32_t) (e[2] & 0x3F) << 16);
				if (!pass) {
					checked++;
					right += !d;
				} else if (d && ((d ^ d >> 1) & 0x155555) == 0x155555) {   // one of each pair: a single bit
					unsigned at = 0, bit = 0;
					for (unsigned k = 0; k < 8; k++) at |= (d >> (2 * k + 1) & 1) << k;
					for (unsigned k = 0; k < 3; k++) bit |= (d >> (17 + 2 * k) & 1) << k;
					p[h * 256 + at] ^= (uint8_t) (1u << bit);
					fixed++;
				}
			}
		}
	}
	if (debug) fprintf(stderr, "s29: nand: %lu bits corrected\n", fixed);
}

static const struct S29* watchMachine;
static void watchText(uint32_t a, char text[64]) {
	uint32_t const at = a & 0x1FFFFFF;
	unsigned n = 0;
	if ((a >> 28) == 0xA && at + 64 < watchMachine->ramSize) {
		while (n < 63 && watchMachine->ram[at + n] >= 32 && watchMachine->ram[at + n] < 127) {
			text[n] = (char) watchMachine->ram[at + n];
			n++;
		}
	}
	text[n] = 0;
}
static void watched(const struct Score* c, uint32_t from) {   // SPG29X_CALLS=address,...: who jumps there, with what
	char text[2][64];
	watchText(c->r[4], text[0]);
	watchText(c->r[5], text[1]);
	fprintf(stderr, "s29: call %08x from %08x r4 %08x r5 %08x r6 %08x r7 %08x \"%s\" \"%s\"\n", c->pc, from, c->r[4], c->r[5], c->r[6], c->r[7], text[0], text[1]);
}

bool s29Init(struct S29* m, const uint8_t* bios, size_t biosSize, uint8_t* nand, size_t nandSize,
             const uint8_t* extrom, size_t extromSize, const uint8_t* internal, size_t internalSize,
             const uint8_t* eeprom, size_t eepromSize) {
	memset(m, 0, sizeof *m);
	m->debug = getenv("SPG29X_DEBUG") != NULL;
	scoreTrace = getenv("SPG29X_DUMP") != NULL;
	if (m->debug) scoreSemihostOut = semihostPrint;
	if (m->debug && getenv("SPG29X_IOLOG")) ioLogFrame = (unsigned) strtoul(getenv("SPG29X_IOLOG"), NULL, 0);
	if (m->debug && getenv("SPG29X_CALLS")) {
		char* at = getenv("SPG29X_CALLS");
		for (unsigned i = 0; i < 4 && *at; i++) {
			scoreWatch[i] = (uint32_t) strtoul(at, &at, 16);
			if (*at == ',') at++;
		}
		watchMachine = m;
		scoreWatched = watched;
	}
	if (m->debug && getenv("SPG29X_IORANGE")) {   // lo:hi
		char* end;
		ioLogLo = (uint32_t) strtoul(getenv("SPG29X_IORANGE"), &end, 16);
		ioLogHi = *end == ':' ? (uint32_t) strtoul(end + 1, NULL, 16) : ioLogLo;
	}
	m->ram = malloc(S29_RAM);
	m->ramSize = 0x1000000;
	if (!m->ram) {
		return false;
	}
	m->internal = internal && internalSize ? internal : NULL;
	m->internalSize = internalSize;
	uint32_t load = 0, end = 0, entry = 0;
	bool firstStage = false;
	if (bios && biosSize <= 0x100000) {   // the CD console: a boot ROM at the reset address
		m->bios = bios;
		m->biosSize = biosSize;
		m->pads = true;
	} else if (bios) {   // a bare program image, laid out as the boot headers place theirs
		m->program = bios;
		m->ramSize = S29_RAM;   // its program keeps buffers in the second 16 MB
		m->nand = bios;   // it is also what its loader reads through the NAND controller
		m->nandSize = biosSize;
		m->codePads = true;   // the one 32 MB board has two pads of its own kind
		m->page = 512;
		m->spare = 0;
		memcpy(m->nandId, "\xEC\x75\xA5\xBD\x00", 5);   // a 32 MB small-page part
		m->load = 0xA00001FC;
		m->length = (uint32_t) (biosSize < S29_RAM - 0x1FC ? biosSize : S29_RAM - 0x1FC);
		m->entry = 0xA0001000;
		m->copies = true;
		firstStage = true;
	} else if (nand) {   // NAND with a spare area after each page
		size_t const page = nandSize == 0x4200000 ? 0x200 : 0x800, spare = page / 32, pages = nandSize / (page + spare);
		m->nand = nand;
		m->nandSize = nandSize;
		m->page = (uint32_t) page;
		m->spare = (uint32_t) spare;
		// The ID of a part of the dump's size (small pages: 64 MB; large: 128 MB or 512 MB)
		memcpy(m->nandId, page == 0x200 ? "\xAD\x76\x00\x00\x00" : nandSize == 0x8400000 ? "\xAD\xF1\x80\x1D\x00" : "\xAD\xDC\x80\x95\x00", 5);
		nandCorrect(nand, pages, page, spare, m->debug);
		m->image = malloc(pages * page);
		if (!m->image) {
			free(m->ram);
			return false;
		}
		for (size_t i = 0; i < pages; i++) {
			memcpy(m->image + i * page, nand + i * (page + spare), page);
		}
		size_t const size = pages * page, body = page == 0x200 ? 0x10000 : 0x80000;
		// A dump with every spare byte erased lost them: the small-page sets' file areas start at 4 MB
		bool blank = true;
		for (size_t i = 0; i < pages && blank; i++) {
			for (size_t k = 0; k < spare; k++) blank = blank && nand[i * (page + spare) + page + k] == 0xFF;
		}
		if (blank && page == 0x200 && !getenv("SPG29X_NOFTL")) {
			// These are the light-gun units, aiming with an infrared camera on the I2C bus and the camera
			// interface, without the radio board for a second gun: its sense pins (port A pins 8 and 9)
			// read low. The trigger is pin 5 of port I, held low when pulled.
			m->gpioLow = 0x300;
			m->i2cBytes = true;
			if (getenv("SPG29X_NOCAM")) m->gpioLowG = 0x0D;
			m->ftlStart = 0x2000;
		}
		if (bootHeader(m->image, size, 0x0C, &load, &end, &entry) || bootHeader(m->image, size, 0x08, &load, &end, &entry)) {
			m->program = m->image + body;
			m->length = end - load + 1;
		} else {   // no header: the program from the start, as the others lay theirs out
			load = 0xA00001FC;
			entry = 0xA0001000;
			m->program = m->image;
			m->length = 0x100000;
			firstStage = true;
		}
		if (m->program + m->length > m->image + size) {
			m->length = (uint32_t) (m->image + size - m->program);
		}
		m->load = load;
		m->entry = entry;
		m->copies = true;
	}
	if (firstStage) {   // the loader at the start of the flash: start its second stage straight away
		nandBoot(m);
	}
	if (extrom && !m->copies && bootHeader(extrom, extromSize, 0x0C, &load, &end, &entry)) {   // SPI or parallel flash
		m->program = extrom + 0x20;
		m->length = end - load;
		m->stack = end;   // the header's end is also the program's first stack pointer
		if (0x20 + (size_t) m->length > extromSize) {
			m->length = (uint32_t) (extromSize - 0x20);
		}
		m->load = load;
		m->entry = entry;
		m->copies = true;
	}
	memset(m->s.eeprom.data, 0xFF, sizeof m->s.eeprom.data);   // a blank chip
	if (eeprom && eepromSize && eepromSize <= sizeof m->s.eeprom.data) {   // or the set's dump of it
		m->eepromB = (uint16_t) eepromSize;
		memcpy(m->s.eeprom.data, eeprom, eepromSize);
	}
	m->shiftPad = m->nandSize == 0x8400000 && !m->eepromB;
	m->mat = m->nandSize == 0x21000000;   // the one board with a 512 MB flash   // the one board with a 128 MB flash and no save chip
	if (m->debug && getenv("SPG29X_EEPROM")) {   // debug runs can keep it in a file
		FILE* const f = fopen(getenv("SPG29X_EEPROM"), "rb");
		if (f) {
			if (fread(m->s.eeprom.data, 1, sizeof m->s.eeprom.data, f)) {}
			fclose(f);
		}
	}
	s29Reset(m);
	return true;
}

void s29Free(struct S29* m) {
	for (uint32_t i = 0; i < m->nandBlockCount; i++) free(m->nandBlocks[i]);
	free(m->nandBlocks);
	m->nandBlocks = NULL;
	m->nandBlockCount = m->nandBlockBytes = 0;
	free(m->ram);
	free(m->image);
	m->ram = NULL;
	m->image = NULL;
}

void s29Loaded(struct S29* m) {
	screenSize(m);
}
