/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gparm.h"

#include <stdio.h>
#include <string.h>

// The chip's JPEG decoder (D0700000, interrupt 23) and picture scaler (D0600000, interrupt 22). The program
// parses a file's header itself and gives the decoder the tables, in the form of the standard's annex F: for
// each code length the lowest code and the place of its value. Out come Y, U and V in planes of
// their own, or for the scaler a YUYV picture. With its line FIFO on, the decoder stops each time that many
// lines are written, going round a buffer of twice as many, till the program lets it on, and the scaler takes
// them from there the same way.
//
// The work is done when a step starts, and its interrupt comes after about the time the chip would take: a bus cycle a
// pixel, not measured. Not here: progressive files, and the two units going on
// by themselves when linked.
//
// It compresses too, with the same tables, from planes or YUYV: only the scan and the end marker, as the program
// writes the header. How many bytes that made is at +0x23F4.

enum {
	J_QUANT = 0xD0700000, J_RESTART = 0xD0701220, J_WIDTH = 0xD07012C4, J_HEIGHT = 0xD07012CC,
	J_Y = 0xD0702380, J_READ = 0xD070238C, J_CLIP = 0xD0702390, J_MARKERS = 0xD07023A4, J_CTRL = 0xD07023C0,
	J_LENGTH = 0xD07023C4, J_DATA = 0xD07023CC, J_FIFO = 0xD07023D4, J_RESET = 0xD07023DC, J_IRQ_ON = 0xD07023E0, J_IRQ = 0xD07023E4, J_PACKED = 0xD07023F4,
	J_CODES = 0xD0703000, J_AC_VALUES = 0xD0704000,
	S_CTRL = 0xD0600000, S_OUTSIDE = 0xD0600004, S_IRQ = 0xD060007C,
};
enum { IRQ_PACKED = 1, IRQ_DONE = 2, IRQ_FIFO = 4, IRQ_EMPTY = 8 };
enum { CTRL_SCALER = 0x2000 };   // its picture is for the scaler: YUYV in one piece, not three planes

// The blocks of Y across and down in a unit of the scan, and of U and of V, by the control register's mode
struct Sampling { uint16_t mode; uint8_t yh, yv, ch, cv; };
static struct Sampling const samplings[] = {
	{ 0x000, 1, 1, 1, 1 }, { 0x010, 2, 1, 1, 1 }, { 0x020, 2, 2, 1, 1 }, { 0x030, 4, 1, 1, 1 }, { 0x040, 1, 1, 0, 0 }, { 0x050, 1, 2, 1, 1 },
	{ 0x060, 1, 4, 1, 1 }, { 0x120, 2, 2, 2, 1 }, { 0x220, 2, 2, 1, 2 }, { 0x130, 4, 1, 2, 1 }, { 0x260, 1, 4, 1, 2 },
};

static struct Sampling const* sampling(uint32_t ctrl) {
	for (unsigned i = 0; i < sizeof samplings / sizeof *samplings; i++) if (samplings[i].mode == (ctrl & 0x3F0)) return &samplings[i];
	return samplings;
}

static void irqUpdate(struct GpArm* m) {
	gpArmIrq(m, 23, (*gpArmReg(m, J_IRQ) & *gpArmReg(m, J_IRQ_ON)) != 0);
	gpArmIrq(m, 22, (*gpArmReg(m, S_IRQ) & 1) && (*gpArmReg(m, S_CTRL) & 0x800));
}

// The picture's size in whole units
uint32_t gpArmJpegSize(struct GpArm* m, bool height) {
	struct Sampling const* const s = sampling(*gpArmReg(m, J_CTRL));
	uint32_t const n = (height ? s->yv : s->yh) * 8u;
	return ((*gpArmReg(m, height ? J_HEIGHT : J_WIDTH) & 0x1FFF) + n - 1) / n * n;
}

struct Codes {
	uint16_t low[17];
	uint8_t first[18];
	uint8_t values[256];
};

struct Decoder {
	struct GpArm* m;
	struct GpArmJpeg* j;
	struct Codes codes[4];         // DC of Y, DC of U and V, AC of Y, AC of U and V
	uint16_t quant[2][64];
	bool empty;                    // it ran out of data
};

static void codesRead(struct Decoder* d, struct Codes* c, uint32_t low, uint32_t values, unsigned n) {
	for (unsigned i = 0; i < 16; i++) {
		c->low[i + 1] = (uint16_t) *gpArmReg(d->m, low + i * 4);
		c->first[i + 1] = (uint8_t) *gpArmReg(d->m, low + 0x40 + i * 4);
	}
	c->first[17] = (uint8_t) n;
	memset(c->values, 0, sizeof c->values);
	for (unsigned i = 0; i < n; i++) c->values[i] = (uint8_t) *gpArmReg(d->m, values + i * 4);
}

static bool dataAt(struct Decoder* d, uint32_t i, uint8_t* b) {
	struct GpArmJpeg* const j = d->j;
	if (i < j->kept) {
		*b = j->keep[i];
		return true;
	}
	i -= j->kept;
	if (i >= j->length) return false;
	uint32_t const a = j->from + i;
	*b = GPARM_IN_SDRAM(a) ? d->m->sdram[a & (GPARM_SDRAM - 1)] : 0;
	return true;
}

// At least n bits in hand, 0s past a marker
static void bitsNeed(struct Decoder* d, unsigned n) {
	struct GpArmJpeg* const j = d->j;
	while (j->place.bits < n) {
		uint8_t b = 0, next = 0;
		if (!dataAt(d, j->place.at, &b)) {
			d->empty = true;
		} else if (b != 0xFF) {
			j->place.at++;
		} else if (!dataAt(d, j->place.at + 1, &next)) {
			d->empty = true;
		} else if (next == 0) {
			j->place.at += 2;
		} else {
			b = 0;
		}
		j->place.held = j->place.held << 8 | b;
		j->place.bits += 8;
	}
}

static unsigned bitsTake(struct Decoder* d, unsigned n) {
	if (!n) return 0;
	bitsNeed(d, n);
	d->j->place.bits -= n;
	return (unsigned) (d->j->place.held >> d->j->place.bits) & ((1u << n) - 1);
}

static uint8_t codeRead(struct Decoder* d, const struct Codes* c) {
	unsigned code = 0;
	for (unsigned n = 1; n <= 16; n++) {
		code = code << 1 | bitsTake(d, 1);
		unsigned const count = c->first[n + 1] > c->first[n] ? c->first[n + 1] - c->first[n] : 0;
		if (code >= c->low[n] && code - c->low[n] < count) return c->values[(c->first[n] + code - c->low[n]) & 0xFF];
	}
	return 0;
}

static int valueRead(struct Decoder* d, unsigned n) {
	if (!n) return 0;
	int const v = (int) bitsTake(d, n);
	return v < 1 << (n - 1) ? v - (1 << n) + 1 : v;
}

// A row or column of the inverse transform: half the cosines, in 8192nds
static void transform(const int32_t* in, unsigned step, int64_t* out) {
	static int16_t const c[8] = { 2896, 4017, 3784, 3406, 2896, 2276, 1567, 799 };
	for (unsigned x = 0; x < 8; x++) {
		int64_t sum = (int64_t) in[0] * c[0];
		for (unsigned u = 1; u < 8; u++) {
			if (!in[u * step]) continue;
			unsigned const angle = (2 * x + 1) * u & 31;   // in 16ths of a half turn
			unsigned const back = angle > 16 ? 32 - angle : angle;
			if (back != 8) sum += (int64_t) in[u * step] * (back < 8 ? c[back] : -c[16 - back]);
		}
		out[x] = sum;
	}
}

static uint8_t const zigzag[64] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static void blockRead(struct Decoder* d, unsigned plane, uint8_t out[64]) {
	unsigned const colour = plane != 0;
	int32_t f[64] = { 0 };
	d->j->place.dc[plane] = (int16_t) (d->j->place.dc[plane] + valueRead(d, codeRead(d, &d->codes[colour]) & 15));
	f[0] = d->j->place.dc[plane] * d->quant[colour][0];
	for (unsigned k = 1; k < 64 && !d->empty; k++) {
		uint8_t const rs = codeRead(d, &d->codes[2 + colour]);
		unsigned const run = rs >> 4, size = rs & 15;
		if (!size) {
			if (run != 15) break;
			k += 15;
			continue;
		}
		k += run;
		int const v = valueRead(d, size);
		if (k < 64) f[zigzag[k]] = v * d->quant[colour][zigzag[k]];
	}
	int32_t half[64];
	for (unsigned y = 0; y < 8; y++) {
		int64_t row[8];
		transform(f + y * 8, 1, row);
		for (unsigned x = 0; x < 8; x++) half[y * 8 + x] = (int32_t) ((row[x] + 128) >> 8);
	}
	for (unsigned x = 0; x < 8; x++) {
		int64_t column[8];
		transform(half + x, 8, column);
		for (unsigned y = 0; y < 8; y++) {
			int64_t const v = ((column[y] + (1 << 17)) >> 18) + 128;
			out[y * 8 + x] = (uint8_t) (v < 0 ? 0 : v > 255 ? 255 : v);
		}
	}
}

// To the next restart marker, false if the data ends first
static bool restartFind(struct Decoder* d) {
	struct GpArmJpeg* const j = d->j;
	j->place.bits = 0;
	for (uint32_t i = j->place.at;; i++) {
		uint8_t a, b;
		if (!dataAt(d, i, &a) || !dataAt(d, i + 1, &b)) return false;
		if (a != 0xFF || b == 0 || b == 0xFF) continue;
		if ((b & 0xF8) == 0xD0) {
			j->place.at = i + 2;
			++*gpArmReg(d->m, J_MARKERS);
		} else {
			j->place.at = i;
		}
		memset(j->place.dc, 0, sizeof j->place.dc);
		return true;
	}
}

static uint8_t get8(const struct GpArm* m, uint32_t a) {
	return GPARM_IN_SDRAM(a) ? m->sdram[a & (GPARM_SDRAM - 1)] : 0;
}

static void put8(struct GpArm* m, uint32_t a, unsigned v) {
	if (!GPARM_IN_SDRAM(a)) return;
	gpArmWrote(m, a, 1);
	m->sdram[a & (GPARM_SDRAM - 1)] = (uint8_t) v;
}

// The tables as the program loaded them
static void tablesRead(struct Decoder* d) {
	for (unsigned t = 0; t < 2; t++) {
		codesRead(d, &d->codes[t], J_CODES + t * 0x100, J_CODES + 0x80 + t * 0x100, 12);
		codesRead(d, &d->codes[2 + t], J_CODES + 0x200 + t * 0x80, J_AC_VALUES + t * 0x400, 162);
		for (unsigned i = 0; i < 64; i++) d->quant[t][i] = (uint16_t) *gpArmReg(d->m, J_QUANT + t * 0x100 + i * 4);
	}
}

// Compressing: each value's code and its length, from the decoder's tables
struct Packer {
	struct Decoder d;
	uint16_t code[4][256];
	uint8_t length[4][256];
};

static void byteOut(struct Decoder* d, unsigned v) {
	uint32_t* const packed = gpArmReg(d->m, J_PACKED);
	put8(d->m, *gpArmReg(d->m, J_DATA) + *packed, v);
	++*packed;
}

static void bitsPut(struct Decoder* d, unsigned v, unsigned n) {   // up to 16; fewer than 8 stay in hand
	struct GpArmJpegPlace* const p = &d->j->place;
	p->held = p->held << n | (v & ((1u << n) - 1));
	p->bits += n;
	while (p->bits >= 8) {
		p->bits -= 8;
		unsigned const b = p->held >> p->bits & 0xFF;
		byteOut(d, b);
		if (b == 0xFF) byteOut(d, 0);
	}
}

static void valuePut(struct Packer* p, unsigned table, unsigned run, int v) {
	unsigned n = 0;
	for (unsigned a = (unsigned) (v < 0 ? -v : v); a; a >>= 1) n++;
	bitsPut(&p->d, p->code[table][run << 4 | n], p->length[table][run << 4 | n]);
	if (n) bitsPut(&p->d, (unsigned) (v < 0 ? v - 1 : v), n);
}

// A row or column of the transform, the inverse's turned round
static void analyse(const int32_t* in, unsigned step, int64_t* out) {
	static int16_t const c[8] = { 2896, 4017, 3784, 3406, 2896, 2276, 1567, 799 };
	for (unsigned u = 0; u < 8; u++) {
		int64_t sum = 0;
		for (unsigned x = 0; x < 8; x++) {
			unsigned const angle = (2 * x + 1) * u & 31, back = angle > 16 ? 32 - angle : angle;
			if (back != 8) sum += (int64_t) in[x * step] * (!u ? c[0] : back < 8 ? c[back] : -c[16 - back]);
		}
		out[u] = sum;
	}
}

static void blockPut(struct Packer* p, unsigned plane, const uint8_t in[64]) {
	unsigned const colour = plane != 0;
	int32_t half[64], f[64];
	for (unsigned y = 0; y < 8; y++) {
		int32_t line[8];
		int64_t row[8];
		for (unsigned x = 0; x < 8; x++) line[x] = in[y * 8 + x] - 128;
		analyse(line, 1, row);
		for (unsigned x = 0; x < 8; x++) half[y * 8 + x] = (int32_t) ((row[x] + 128) >> 8);
	}
	for (unsigned x = 0; x < 8; x++) {
		int64_t column[8];
		analyse(half + x, 8, column);
		for (unsigned y = 0; y < 8; y++) {
			int64_t const q = (int64_t) (p->d.quant[colour][y * 8 + x] ? p->d.quant[colour][y * 8 + x] : 1) << 18;
			int64_t const v = column[y];
			int32_t const r = (int32_t) (v < 0 ? -((-v + q / 2) / q) : (v + q / 2) / q);
			f[y * 8 + x] = r > 1023 ? 1023 : r < -1023 ? -1023 : r;
		}
	}
	int16_t* const dc = &p->d.j->place.dc[plane];
	valuePut(p, colour, 0, f[0] - *dc);
	*dc = (int16_t) f[0];
	unsigned run = 0;
	for (unsigned k = 1; k < 64; k++) {
		int32_t const v = f[zigzag[k]];
		if (!v) {
			run++;
			continue;
		}
		for (; run > 15; run -= 16) bitsPut(&p->d, p->code[2 + colour][0xF0], p->length[2 + colour][0xF0]);
		valuePut(p, 2 + colour, run, v);
		run = 0;
	}
	if (run) bitsPut(&p->d, p->code[2 + colour][0], p->length[2 + colour][0]);
}

static void bitsEnd(struct Decoder* d) {   // to a whole byte, with 1s
	if (d->j->place.bits) bitsPut(d, 0xFF, 8 - d->j->place.bits);
}

// Compresses till the picture's done or, given it in pieces, this one's used up
static void jpegPack(struct GpArm* m) {
	struct GpArmJpeg* const j = &m->s.jpeg;
	uint32_t const ctrl = *gpArmReg(m, J_CTRL), read = *gpArmReg(m, J_READ), interval = *gpArmReg(m, J_RESTART);
	if (m->debug) fprintf(stderr, "gp: jpeg pack ctrl %08x read %08x unit %u\n", ctrl, read, j->unit);
	struct Sampling const* const s = sampling(ctrl);
	struct Packer p = { .d = { .m = m, .j = j } };
	tablesRead(&p.d);
	for (unsigned t = 0; t < 4; t++) {
		struct Codes const* const c = &p.d.codes[t];
		for (unsigned n = 1; n <= 16; n++) {
			for (unsigned i = c->first[n]; i < c->first[n + 1]; i++) {
				p.code[t][c->values[i]] = (uint16_t) (c->low[n] + i - c->first[n]);
				p.length[t][c->values[i]] = (uint8_t) n;
			}
		}
	}
	uint32_t const wide = gpArmJpegSize(m, false), high = gpArmJpegSize(m, true);
	uint32_t const across = wide / (s->yh * 8u), down = high / (s->yv * 8u);
	bool const yuyv = ctrl & 0x4000;
	uint32_t const lineBytes = yuyv ? wide * 2 : wide + (s->ch ? wide * 2 * s->ch * s->cv / (s->yh * s->yv) : 0);
	uint32_t const last = (read & 0x80000000) && lineBytes ? j->kept + (read & 0xFFFFF) / lineBytes : high;   // the lines given so far
	uint32_t pixels = 0, raise = 0;
	while (!raise) {
		if (j->unit >= across * down) {
			bitsEnd(&p.d);
			byteOut(&p.d, 0xFF);
			byteOut(&p.d, 0xD9);
			raise = IRQ_PACKED;
			break;
		}
		uint32_t const ux = j->unit % across, uy = j->unit / across;
		if ((uy + 1) * s->yv * 8 > last && (read & 0x80000000)) {
			j->kept = uy * s->yv * 8;
			raise = IRQ_EMPTY;
			break;
		}
		if (interval && j->unit && j->unit % interval == 0) {
			bitsEnd(&p.d);
			byteOut(&p.d, 0xFF);
			byteOut(&p.d, 0xD0 | ((j->unit / interval - 1) & 7));
			memset(j->place.dc, 0, sizeof j->place.dc);
		}
		for (unsigned plane = 0; plane < 3; plane++) {
			unsigned const bh = plane ? s->ch : s->yh, bv = plane ? s->cv : s->yv;
			unsigned const nx = bh ? s->yh / bh : 1, ny = bv ? s->yv / bv : 1;
			uint32_t const from = *gpArmReg(m, J_Y + plane * 4), top = j->kept / ny;
			for (unsigned b = 0; b < bh * bv; b++) {
				uint8_t block[64];
				for (unsigned i = 0; i < 64; i++) {
					uint32_t const x = (ux * bh + b % bh) * 8 + (i & 7), y = (uy * bv + b / bh) * 8 + (i >> 3) - top;
					if (!yuyv) {
						block[i] = get8(m, from + y * (wide / nx) + x);
					} else if (!plane) {
						block[i] = get8(m, *gpArmReg(m, J_Y) + (y * wide + x) * 2 + 1);
					} else {   // the mean of the pairs' U or V it covers
						unsigned sum = 0, n = 0;
						for (unsigned k = 0; k < ny; k++) {
							for (unsigned h = 0; h < nx || !h; h += 2, n++) sum += get8(m, *gpArmReg(m, J_Y) + ((y * ny + k) * wide + ((x * nx + h) & ~1u)) * 2 + (plane == 1 ? 2 : 0));
						}
						block[i] = (uint8_t) ((sum + n / 2) / n);
					}
				}
				blockPut(&p, plane, block);
			}
		}
		j->unit++;
		pixels += s->yh * s->yv * 64u;
	}
	j->raise = raise;
	j->busy = pixels + 32;
}

// Decodes till the picture's done, the FIFO's full or the data runs out
static void jpegRun(struct GpArm* m) {
	struct GpArmJpeg* const j = &m->s.jpeg;
	uint32_t const ctrl = *gpArmReg(m, J_CTRL);
	if (m->debug) fprintf(stderr, "gp: jpeg ctrl %08x fifo %x unit %u\n", ctrl, *gpArmReg(m, J_FIFO), j->unit);
	struct Sampling const* const s = sampling(ctrl);
	struct Decoder d = { .m = m, .j = j };
	tablesRead(&d);
	uint32_t const across = gpArmJpegSize(m, false) / (s->yh * 8u), down = gpArmJpegSize(m, true) / (s->yv * 8u);
	uint32_t const interval = *gpArmReg(m, J_RESTART);
	unsigned const shrink = (ctrl & 4) ? 3 : (ctrl & 0x10000) ? 1 : 0, side = 8u >> shrink;
	bool const clip = ctrl & 8;
	uint32_t const clipX = clip ? *gpArmReg(m, J_CLIP) : 0, clipY = clip ? *gpArmReg(m, J_CLIP + 4) : 0;
	uint32_t const outW = clip ? *gpArmReg(m, J_CLIP + 8) : across * s->yh * side, outH = clip ? *gpArmReg(m, J_CLIP + 12) : down * s->yv * side;
	static uint8_t const fifoLines[8] = { 32, 64, 128, 0, 16, 16, 16, 16 };   // (0: 256)
	uint32_t const fifo = *gpArmReg(m, J_FIFO);
	uint32_t const lines = !(fifo & 1) ? 0 : fifoLines[fifo >> 1 & 7] ? fifoLines[fifo >> 1 & 7] : 256;
	// More to come: the file is given in pieces, this one not the last
	bool const more = (*gpArmReg(m, J_READ) & 0x80000000) && j->total < *gpArmReg(m, J_LENGTH);
	uint32_t pixels = 0, raise = 0;
	while (!raise) {
		if (j->unit >= across * down) {
			raise = IRQ_DONE;
			break;
		}
		struct GpArmJpegPlace const before = j->place;
		uint32_t const markers = *gpArmReg(m, J_MARKERS);
		bool ready = true;
		if (interval && j->unit && j->unit % interval == 0) ready = restartFind(&d);
		uint8_t block[64];
		uint32_t const ux = j->unit % across, uy = j->unit / across;
		for (unsigned plane = 0; ready && plane < 3 && !(d.empty && more); plane++) {
			unsigned const bh = plane ? s->ch : s->yh, bv = plane ? s->cv : s->yv;
			for (unsigned b = 0; b < bh * bv && !(d.empty && more); b++) {
				blockRead(&d, plane, block);
				// (a chroma plane is narrower and lower by as much as it has fewer blocks)
				unsigned const nx = bh ? s->yh / bh : 1, ny = bv ? s->yv / bv : 1;
				uint32_t const x0 = (ux * bh + b % bh) * side, y0 = (uy * bv + b / bh) * side;
				uint32_t const to = *gpArmReg(m, J_Y + plane * 4);
				for (unsigned y = 0; y < side; y++) {
					uint32_t py = y0 + y - clipY / ny;
					if (y0 + y < clipY / ny || py >= outH / ny) continue;
					if (lines) py %= lines * 2 / ny;
					for (unsigned x = 0; x < side; x++) {
						uint32_t const px = x0 + x - clipX / nx;
						if (x0 + x < clipX / nx || px >= outW / nx) continue;
						unsigned sum = 0;
						for (unsigned k = 0; k < 1u << (2 * shrink); k++) sum += block[((y << shrink) + (k >> shrink)) * 8 + (x << shrink) + (k & ((1u << shrink) - 1))];
						unsigned const v = (sum + ((1u << (2 * shrink)) >> 1)) >> (2 * shrink);
						if (!(ctrl & CTRL_SCALER)) {
							put8(m, to + py * (outW / nx) + px, v);
						} else if (!plane) {   // one picture, YUYV as the scaler takes it
							uint32_t const pixel = *gpArmReg(m, J_Y) + (py * outW + px) * 2;
							put8(m, pixel + 1, v);
							if (!s->ch) put8(m, pixel, 128);
						} else if (nx > 1 || !(px & 1)) {
							for (unsigned k = 0; k < ny * (nx > 1 ? nx / 2 : 1); k++) {
								uint32_t const ly = py * ny + k % ny, lx = nx > 1 ? px * nx + k / ny * 2 : px;
								put8(m, *gpArmReg(m, J_Y) + (ly * outW + lx) * 2 + (plane == 1 ? 2 : 0), v);
							}
						}
					}
				}
			}
		}
		if ((!ready || d.empty) && more) {
			// This unit again with the next piece, after what's left of this one
			j->place = before;
			*gpArmReg(m, J_MARKERS) = markers;
			uint8_t keep[sizeof j->keep];
			uint32_t n = 0;
			for (uint8_t b; n < sizeof keep && dataAt(&d, j->place.at + n, &b); n++) keep[n] = b;
			memcpy(j->keep, keep, n);
			j->kept = n;
			j->place.at = j->length = 0;
			raise = IRQ_EMPTY;
			break;
		}
		j->unit++;
		pixels += s->yh * s->yv * 64u;
		uint32_t const done = j->unit / across * s->yv * side;
		if (lines && j->unit % across == 0 && done % lines == 0 && j->unit < across * down) raise = IRQ_FIFO;
	}
	j->raise = raise;
	j->busy = pixels + 32;
}

static uint16_t get16(const struct GpArm* m, uint32_t a) {
	return (uint16_t) (get8(m, a) | get8(m, a + 1) << 8);
}

static void put16(struct GpArm* m, uint32_t a, unsigned v) {
	put8(m, a, v);
	put8(m, a + 1, v >> 8);
}

static uint8_t clamp(int v) {
	return (uint8_t) (v < 0 ? 0 : v > 255 ? 255 : v);
}

// How far the planes of formats 8 to 14 are apart: a chroma sample's pixels across and down (0: none)
static uint8_t const planeX[8] = { 2, 2, 4, 1, 0, 1, 1, 0 }, planeY[8] = { 1, 2, 1, 1, 0, 2, 4, 0 };

// Where a pixel of a YUYV picture is from its start, in pixels. Formats 6 and 7 are cut in cells for the picture unit's
// sprites, each cell whole before the next: 32 lines high or 64, and as wide, or 8 or 16 pixels by the width bits
static uint32_t cellPixel(uint32_t x, uint32_t y, uint32_t stride, unsigned format, unsigned width) {
	if (format < 6) return y * stride + x;
	uint32_t const high = format == 6 ? 32 : 64, wide = width == 1 ? 8 : width == 2 ? 16 : high;
	return (y / high * (stride / wide) + x / wide) * wide * high + y % high * wide + x % wide;
}

// Scales the lines it has been given: each output pixel takes the nearest input one
static void scalerRun(struct GpArm* m) {
	struct GpArmJpeg* const j = &m->s.jpeg;
	uint32_t const ctrl = *gpArmReg(m, S_CTRL);
	if (m->debug) fprintf(stderr, "gp: scaler ctrl %08x row %u\n", ctrl, j->row);
	uint32_t r[32];
	for (unsigned i = 0; i < 32; i++) r[i] = *gpArmReg(m, S_CTRL + i * 4);
	uint32_t const outW = (r[2] & 0x1FFF) + 1, outH = (r[3] & 0x1FFF) + 1, inW = (r[8] & 0x1FFF) + 1, inH = (r[9] & 0x1FFF) + 1;
	bool const visible = ctrl & 0x10000;
	uint32_t const seenW = visible ? (r[26] & 0x1FFF) + 1 : inW, seenH = visible ? (r[27] & 0x1FFF) + 1 : inH;
	unsigned const fifo = ctrl >> 12 & 7, in = ctrl & 15, out = ctrl >> 4 & 15;
	uint32_t const lines = fifo ? 8u << fifo : 0, stride = outW + (r[28] & 0x1FFF);
	unsigned const sign = (ctrl & 0x400) ? 0x80 : 0;   // U and V signed
	j->lines += lines ? lines : inH;
	uint32_t pixels = 0;
	for (; j->row < outH; j->row++) {
		uint64_t const sy = ((uint64_t) r[7] + (uint64_t) j->row * r[5]) >> 16;
		if (sy >= j->lines && j->lines < inH) break;
		uint32_t const y = sy >= seenH ? seenH - 1 : (uint32_t) sy, iy = lines ? y % (lines * 2) : y, oy = j->row;
		for (uint32_t x = 0; x < outW; x++) {
			uint64_t const sx = ((uint64_t) r[6] + (uint64_t) x * r[4]) >> 16;
			uint32_t const ix = sx >= seenW ? seenW - 1 : (uint32_t) sx;
			int c[3];             // Y, U and V, or red, green and blue
			bool rgb = false;
			if ((sx >= seenW || sy >= seenH) && (ctrl & 0x8000)) {
				c[0] = r[1] >> 16 & 0xFF;
				c[1] = r[1] >> 8 & 0xFF;
				c[2] = r[1] & 0xFF;
			} else if (in < 2) {
				uint16_t const v = get16(m, r[10] + (iy * inW + ix) * 2);
				rgb = true;
				c[0] = in ? v >> 11 << 3 | v >> 13 : (v >> 10 & 31) << 3 | (v >> 12 & 7);
				c[1] = in ? (v >> 5 & 63) << 2 | (v >> 9 & 3) : (v >> 5 & 31) << 3 | (v >> 7 & 7);
				c[2] = (v & 31) << 3 | (v >> 2 & 7);
			} else if (in < 8) {   // YUYV, named from a word's top byte down (V is the lowest), or UYVY
				uint32_t const pair = r[10] + cellPixel(ix & ~1u, iy, inW, in, ctrl >> 20 & 3) * 2;
				unsigned const odd = in != 5;
				c[0] = get8(m, pair + (ix & 1) * 2 + odd);
				c[1] = get8(m, pair + 3 - odd) ^ sign;
				c[2] = get8(m, pair + 1 - odd) ^ sign;
			} else {
				unsigned const nx = planeX[in & 7], ny = planeY[in & 7];
				uint32_t const at = nx ? iy / ny * (inW / nx) + ix / nx : 0;
				c[0] = get8(m, r[10] + iy * inW + ix);
				c[1] = nx ? get8(m, r[11] + at) ^ sign : 128;
				c[2] = nx ? get8(m, r[12] + at) ^ sign : 128;
			}
			if (out < 2 && !rgb) {
				int const l = c[0], u = c[1] - 128, v = c[2] - 128;
				c[0] = clamp(l + (359 * v + 128) / 256);
				c[1] = clamp(l - (88 * u + 183 * v) / 256);
				c[2] = clamp(l + (454 * u + 128) / 256);
			} else if (out >= 2 && rgb) {
				int const red = c[0], green = c[1], blue = c[2];
				c[0] = (77 * red + 150 * green + 29 * blue + 128) >> 8;
				c[1] = clamp((-43 * red - 85 * green + 128 * blue) / 256 + 128);
				c[2] = clamp((128 * red - 107 * green - 21 * blue) / 256 + 128);
			}
			if (out < 2) {
				uint32_t const to = r[13] + (oy * stride + x) * 2;
				put16(m, to, out ? (unsigned) (c[0] >> 3 << 11 | c[1] >> 2 << 5 | c[2] >> 3) : (unsigned) (c[0] >> 3 << 10 | c[1] >> 3 << 5 | c[2] >> 3));
			} else if (out < 8) {
				uint32_t const to = r[13] + cellPixel(x, oy, stride, out, ctrl >> 18 & 3) * 2;
				unsigned const odd = out != 5;
				put8(m, to + odd, (unsigned) c[0]);
				put8(m, to + 1 - odd, (unsigned) c[2 - (x & 1)] ^ sign);
			} else {
				unsigned const nx = planeX[out & 7], ny = planeY[out & 7];
				put8(m, r[13] + oy * stride + x, (unsigned) c[0]);
				if (nx && x % nx == 0 && oy % ny == 0) {
					put8(m, r[14] + oy / ny * (stride / nx) + x / nx, (unsigned) c[1] ^ sign);
					put8(m, r[15] + oy / ny * (stride / nx) + x / nx, (unsigned) c[2] ^ sign);
				}
			}
		}
		pixels += outW;
	}
	j->scaled = j->row >= outH ? 3 : 1;
	j->scaling = pixels + 32;
}

// A register of either unit written, already stored
void gpArmJpegWrite(struct GpArm* m, uint32_t a, uint32_t v, uint32_t was) {
	struct GpArmJpeg* const j = &m->s.jpeg;
	if (a == J_CTRL) {
		if (!(v & 3)) {
			j->busy = j->raise = 0;
			j->running = false;
		} else if ((v & 1) && !j->running && !(was & 1)) {
			memset(&j->place, 0, sizeof j->place);
			j->unit = j->kept = 0;
			*gpArmReg(m, J_PACKED) = 0;
			j->running = true;
			jpegPack(m);
		} else if ((v & 2) && !j->running && !(was & 2)) {
			uint32_t const piece = *gpArmReg(m, J_READ);
			memset(j->place.dc, 0, sizeof j->place.dc);
			j->unit = j->kept = j->place.at = j->place.bits = 0;
			j->from = *gpArmReg(m, J_DATA);
			j->length = (piece & 0x80000000) ? piece & 0xFFFFF : *gpArmReg(m, J_LENGTH);
			j->total = j->length;
			*gpArmReg(m, J_MARKERS) = 0;
			j->running = true;
			jpegRun(m);
		}
	} else if (a == J_RESET && (v & 1)) {
		j->busy = j->raise = 0;
		j->running = false;
	} else if (a == J_IRQ) {
		*gpArmReg(m, J_IRQ) = was & ~v;
		uint32_t const let = was & v & (IRQ_FIFO | IRQ_EMPTY);
		if (let && j->running && !j->busy && (*gpArmReg(m, J_CTRL) & 1)) {
			jpegPack(m);
		} else if (let && j->running && !j->busy) {
			if (let & IRQ_EMPTY) {
				j->from = *gpArmReg(m, J_DATA);
				j->length = *gpArmReg(m, J_READ) & 0xFFFFF;
				j->total += j->length;
			}
			jpegRun(m);
		}
	} else if (a == S_CTRL) {
		if (v & 0x200) {
			j->scaling = j->scaled = j->row = j->lines = 0;
		} else if ((v & 0x100) && !j->scaling) {
			if (!j->lines) j->row = 0;
			scalerRun(m);
		}
	} else if (a == S_IRQ) {
		*gpArmReg(m, S_IRQ) = (v & 1) ? 0 : was & ~v;
	}
	irqUpdate(m);
}

void gpArmJpegRun(struct GpArm* m, uint32_t cycles) {
	struct GpArmJpeg* const j = &m->s.jpeg;
	if (j->busy) {
		j->busy = j->busy > cycles ? j->busy - cycles : 0;
		if (!j->busy) {
			*gpArmReg(m, J_IRQ) |= j->raise;
			if (j->raise == IRQ_DONE || j->raise == IRQ_PACKED) {
				j->running = false;
				*gpArmReg(m, J_CTRL) &= ~3u;
			}
			irqUpdate(m);
		}
	}
	if (j->scaling) {
		j->scaling = j->scaling > cycles ? j->scaling - cycles : 0;
		if (!j->scaling) {
			*gpArmReg(m, S_IRQ) |= j->scaled;
			*gpArmReg(m, S_CTRL) &= ~0x100u;
			if (j->scaled & 2) j->row = j->lines = 0;
			irqUpdate(m);
		}
	}
}
