/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The GeneralPlus ARM chip's JPEG decoder and scaler (src/gparm/jpeg.c): a grey picture of flat blocks and
// one with a cosine in it, decoded whole, in pieces, with restart markers and through the line FIFO.
#include "../src/gparm/gparm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t values[3][0x5000 / 4];
static uint32_t lines;

void gpArmWrote(struct GpArm* m, uint32_t a, uint32_t size) { (void) m; (void) a; (void) size; }
uint32_t* gpArmReg(struct GpArm* m, uint32_t a) {
	(void) m;
	return &values[a >> 20 & 1][(a & 0xFFFF) / 4 % (0x5000 / 4)];
}

void gpArmIrq(struct GpArm* m, unsigned source, bool on) {
	(void) m;
	lines = on ? lines | 1u << source : lines & ~(1u << source);
}

static void put(struct GpArm* m, uint32_t a, uint32_t v) {
	uint32_t* const r = gpArmReg(m, a);
	uint32_t const was = *r;
	*r = v;
	gpArmJpegWrite(m, a, v, was);
}

static uint8_t file[4096];
static uint32_t fileBits;
static bool stuffing;

static void bitsPut(unsigned v, unsigned n) {
	while (n--) {
		if (v >> n & 1) file[fileBits / 8] |= 0x80 >> (fileBits & 7);
		if ((++fileBits & 7) == 0 && file[fileBits / 8 - 1] == 0xFF) {
			fileBits += 8;
			stuffing = true;
		}
	}
}

// A DC difference: every size's code is 4 bits here, the size itself; then the end of the block, or first one
// AC value of 1 at the first place, whose codes are 0 and 10
static void blockPut(int diff, bool wave) {
	unsigned size = 0;
	for (int v = abs(diff); v; v >>= 1) size++;
	bitsPut(size, 4);
	bitsPut((unsigned) (diff < 0 ? diff + (1 << size) - 1 : diff), size);
	if (wave) {
		bitsPut(2, 2);
		bitsPut(1, 1);
	}
	bitsPut(0, 1);
}

enum { WIDE = 24, HIGH = 80, UNITS = WIDE / 8 * HIGH / 8, OUT = 0x10000, SCALED = 0x20000 };

static int greyAt(unsigned unit) {
	if (unit >= 10 && unit < 24) return unit & 1 ? 67 : -60;   // (their difference is all 1s: bytes of FF)
	return (int) (unit * 37 % 200) - 100;
}

static bool run(struct GpArm* m, bool restarts, uint32_t piece, bool fifo) {
	memset(values, 0, sizeof values);
	memset(&m->s.jpeg, 0, sizeof m->s.jpeg);
	memset(m->sdram, 0, 0x40000);
	memset(file, 0, sizeof file);
	fileBits = lines = 0;
	int last = 0;
	for (unsigned u = 0; u < UNITS; u++) {
		if (restarts && u && u % 7 == 0) {
			while (fileBits & 7) bitsPut(1, 1);
			file[fileBits / 8] = 0xFF;
			file[fileBits / 8 + 1] = (uint8_t) (0xD0 | ((u / 7 - 1) & 7));
			fileBits += 16;
			last = 0;
		}
		blockPut(greyAt(u) - last, u == 4);
		last = greyAt(u);
	}
	while (fileBits & 7) bitsPut(1, 1);
	uint32_t length = fileBits / 8;
	file[length++] = 0xFF;
	file[length++] = 0xD9;
	memcpy(m->sdram + 0x101, file, length);
	for (unsigned i = 0; i < 64; i++) *gpArmReg(m, 0xD0700000 + i * 4) = 8;
	*gpArmReg(m, 0xD0700004) = 160;                                                     // the wave's quantiser, by its place in the row
	for (unsigned i = 0; i < 16; i++) *gpArmReg(m, 0xD0703040 + i * 4) = i > 3 ? 12 : 0;   // twelve DC codes of 4 bits
	for (unsigned i = 0; i < 12; i++) *gpArmReg(m, 0xD0703080 + i * 4) = i;
	*gpArmReg(m, 0xD0703204) = 2;                                                       // AC codes 0 and 10
	for (unsigned i = 0; i < 16; i++) *gpArmReg(m, 0xD0703240 + i * 4) = i < 2 ? i : 162;
	*gpArmReg(m, 0xD0704004) = 1;
	*gpArmReg(m, 0xD0701220) = restarts ? 7 : 0;
	*gpArmReg(m, 0xD07012C4) = WIDE - 3;
	*gpArmReg(m, 0xD07012CC) = HIGH - 1;
	*gpArmReg(m, 0xD0702380) = OUT;
	*gpArmReg(m, 0xD07023C4) = length;
	*gpArmReg(m, 0xD07023CC) = 0x101;
	*gpArmReg(m, 0xD070238C) = piece ? 0xC0000000 | piece : 0;
	*gpArmReg(m, 0xD07023D4) = fifo ? 9 : 0;   // 16 lines
	*gpArmReg(m, 0xD07023E0) = 14;
	if (fifo) {   // the scaler at the other end, to RGB565 at twice the width
		static uint32_t const set[16] = { 0, 0, WIDE * 2 - 1, HIGH - 1, 0x8000, 0x10000, 0, 0, WIDE - 1, HIGH - 1, OUT, 0, 0, SCALED, 0, 0 };
		for (unsigned i = 1; i < 16; i++) *gpArmReg(m, 0xD0600000 + i * 4) = set[i];
	}
	uint8_t picture[WIDE * HIGH];
	uint32_t at = piece, half = 0;
	put(m, 0xD07023C0, 0x1042);
	for (unsigned steps = 0;; steps++) {
		for (unsigned n = 0; n < 100000 && !(lines >> 23 & 1); n++) gpArmJpegRun(m, 32);
		uint32_t const irq = *gpArmReg(m, 0xD07023E4);
		if (!(lines >> 23 & 1) || steps > 5000) return false;
		if (fifo && (irq & 6)) {
			uint32_t const rows = half + 16 > HIGH ? HIGH - half : 16;
			memcpy(picture + half * WIDE, m->sdram + OUT + half % 32 * WIDE, rows * WIDE);
			half += rows;
			put(m, 0xD0600000, 0x191C);   // from Y alone, in 16-line steps
			for (unsigned n = 0; n < 100000 && !(lines >> 22 & 1); n++) gpArmJpegRun(m, 32);
			if (!(lines >> 22 & 1) || (*gpArmReg(m, 0xD060007C) & 2) != (half == HIGH ? 2 : 0)) return false;
			put(m, 0xD060007C, 5);
		}
		if (irq & 2) break;
		if (irq & 8) {
			uint32_t const n = length - at < piece ? length - at : piece;
			*gpArmReg(m, 0xD07023CC) = 0x101 + at;
			*gpArmReg(m, 0xD070238C) = 0xC0000000 | n;
			at += n;
		}
		put(m, 0xD07023E4, irq);
	}
	if (gpArmJpegSize(m, false) != WIDE || gpArmJpegSize(m, true) != HIGH) return false;
	if (restarts && *gpArmReg(m, 0xD07023A4) != (UNITS - 1) / 7) return false;
	if (!fifo) memcpy(picture, m->sdram + OUT, sizeof picture);
	for (unsigned y = 0; y < HIGH; y++) {
		for (unsigned x = 0; x < WIDE; x++) {
			unsigned const u = y / 8 * (WIDE / 8) + x / 8;
			double want = 128 + greyAt(u);
			if (u == 4) want += 160 / 8.0 * sqrt(2) * cos((2 * (x % 8) + 1) * 3.14159265358979 / 16);
			if (fabs(picture[y * WIDE + x] - want) > 1.01) return false;
			if (fifo) {
				uint8_t const* const p = m->sdram + SCALED + (y * WIDE * 2 + x * 2) * 2;
				unsigned const g = picture[y * WIDE + x], c = p[0] | p[1] << 8, c2 = p[2] | p[3] << 8;
				if (c != (g >> 3 << 11 | g >> 2 << 5 | g >> 3) || c2 != c) return false;
			}
		}
	}
	return true;
}

// The same colour picture as three planes and as the scaler's one: every pixel has to have the same Y, U and V
static bool linked(struct GpArm* m, uint32_t mode, unsigned yh, unsigned yv, unsigned ch, unsigned cv) {
	unsigned const wide = yh * 16, high = yv * 16;
	memset(values, 0, sizeof values);
	memset(&m->s.jpeg, 0, sizeof m->s.jpeg);
	memset(m->sdram, 0, 0x40000);
	memset(file, 0, sizeof file);
	fileBits = lines = 0;
	int last[3] = { 0 };
	unsigned n = 0;
	for (unsigned unit = 0; unit < 4; unit++) {
		for (unsigned plane = 0; plane < 3; plane++) {
			for (unsigned b = 0; b < (plane ? ch * cv : yh * yv); b++, n++) {
				int const v = (int) (n * 53 % 200) - 100;
				blockPut(v - last[plane], n % 3 == 1);
				last[plane] = v;
			}
		}
	}
	while (fileBits & 7) bitsPut(1, 1);
	memcpy(m->sdram + 0x100, file, fileBits / 8);
	for (unsigned t = 0; t < 2; t++) {
		for (unsigned i = 0; i < 64; i++) *gpArmReg(m, 0xD0700000 + t * 0x100 + i * 4) = i == 1 ? 160 : 8;
		for (unsigned i = 0; i < 16; i++) *gpArmReg(m, 0xD0703040 + t * 0x100 + i * 4) = i > 3 ? 12 : 0;
		for (unsigned i = 0; i < 12; i++) *gpArmReg(m, 0xD0703080 + t * 0x100 + i * 4) = i;
		*gpArmReg(m, 0xD0703204 + t * 0x80) = 2;
		for (unsigned i = 0; i < 16; i++) *gpArmReg(m, 0xD0703240 + t * 0x80 + i * 4) = i < 2 ? i : 162;
		*gpArmReg(m, 0xD0704004 + t * 0x400) = 1;
	}
	*gpArmReg(m, 0xD07012C4) = wide;
	*gpArmReg(m, 0xD07012CC) = high;
	*gpArmReg(m, 0xD07023C4) = fileBits / 8;
	*gpArmReg(m, 0xD07023CC) = 0x100;
	for (unsigned k = 0; k < 2; k++) {   // (the scaler's gets no places for U and V)
		*gpArmReg(m, 0xD0702380) = OUT + k * 0x10000;
		*gpArmReg(m, 0xD0702384) = k ? 0 : OUT + 0x4000;
		*gpArmReg(m, 0xD0702388) = k ? 0 : OUT + 0x8000;
		put(m, 0xD07023C0, 0x1002 | mode | k * 0x2000);
		for (unsigned i = 0; i < 100000 && !(*gpArmReg(m, 0xD07023E4) & 2); i++) gpArmJpegRun(m, 32);
		if (!(*gpArmReg(m, 0xD07023E4) & 2)) return false;
		put(m, 0xD07023E4, 2);
	}
	uint8_t const *const planes = m->sdram + OUT, *const one = planes + 0x10000;
	bool varied = false;
	for (unsigned y = 0; y < high; y++) {
		for (unsigned x = 0; x < wide; x++) {
			unsigned const at = y * cv / yv * (wide * ch / yh) + (x & ~1u) * ch / yh;
			uint8_t const* const pair = one + (y * wide + (x & ~1u)) * 2;
			if (pair[1 + (x & 1) * 2] != planes[y * wide + x] || pair[2] != planes[0x4000 + at] || pair[0] != planes[0x8000 + at]) return false;
			varied |= pair[2] != one[2];
		}
	}
	for (unsigned i = 0; i < 0x100; i++) if (m->sdram[i]) return false;
	return varied;
}

// A YUYV picture cut in cells and put together again, and one pixel's place in the cells
static bool cells(struct GpArm* m, uint32_t format, uint32_t width, unsigned wide, unsigned high) {
	enum { W = 128, H = 128, SIZE = W * H * 2 };
	memset(&m->s.jpeg, 0, sizeof m->s.jpeg);
	for (unsigned i = 0; i < SIZE; i++) m->sdram[OUT + i] = (uint8_t) (i * 2654435761u >> 24);
	for (unsigned k = 0; k < 2; k++) {
		uint32_t const set[14] = { 0, 0, W - 1, H - 1, 0x10000, 0x10000, 0, 0, W - 1, H - 1, OUT + k * 0x10000, 0, 0, OUT + (k + 1) * 0x10000 };
		for (unsigned i = 1; i < 14; i++) *gpArmReg(m, 0xD0600000 + i * 4) = set[i];
		put(m, 0xD0600000, 0x200);
		put(m, 0xD0600000, k ? 0x140 | format | width << 20 : 0x104 | format << 4 | width << 18);
		for (unsigned i = 0; i < 100000 && !(*gpArmReg(m, 0xD060007C) & 2); i++) gpArmJpegRun(m, 32);
		if (!(*gpArmReg(m, 0xD060007C) & 2)) return false;
		put(m, 0xD060007C, 5);
	}
	unsigned const x = 70, y = 97, at = (y / high * (W / wide) + x / wide) * wide * high + y % high * wide + x % wide;
	return !memcmp(m->sdram + OUT + 0x10000 + at * 2, m->sdram + OUT + (y * W + x) * 2, 4) && !memcmp(m->sdram + OUT, m->sdram + OUT + 0x20000, SIZE);
}

// A picture compressed, whole or in pieces, and decompressed again: nearly the same comes back
static bool packed(struct GpArm* m, uint32_t mode, unsigned yv, unsigned chroma, bool yuyv, bool pieces, unsigned interval) {
	enum { W = 64, H = 64, FILE_AT = 0x80000, BACK = 0x60000 };
	unsigned const size = yuyv ? W * H * 2 : W * H + chroma * 2, lines = yv * 8 * 2, half = size / H * lines;
	memset(&m->s.jpeg, 0, sizeof m->s.jpeg);
	memset(m->sdram, 0, 0xA0000);
	for (unsigned i = 0; i < size; i++) m->sdram[OUT + i] = (uint8_t) (i * 2654435761u >> 24);
	for (unsigned t = 0; t < 2; t++) {
		for (unsigned i = 0; i < 64; i++) *gpArmReg(m, 0xD0700000 + t * 0x100 + i * 4) = 1 + t;
		for (unsigned i = 0; i < 16; i++) {
			*gpArmReg(m, 0xD0703000 + t * 0x100 + i * 4) = 0;   // twelve DC codes of 4 bits, 162 AC codes of 8
			*gpArmReg(m, 0xD0703040 + t * 0x100 + i * 4) = i > 3 ? 12 : 0;
			*gpArmReg(m, 0xD0703200 + t * 0x80 + i * 4) = 0;
			*gpArmReg(m, 0xD0703240 + t * 0x80 + i * 4) = i > 7 ? 162 : 0;
		}
		for (unsigned i = 0; i < 12; i++) *gpArmReg(m, 0xD0703080 + t * 0x100 + i * 4) = 11 - i;
		for (unsigned i = 0; i < 160; i++) *gpArmReg(m, 0xD0704000 + t * 0x400 + i * 4) = i / 10 << 4 | (i % 10 + 1);
		*gpArmReg(m, 0xD0704000 + t * 0x400 + 640) = 0;
		*gpArmReg(m, 0xD0704000 + t * 0x400 + 644) = 0xF0;
	}
	*gpArmReg(m, 0xD0701220) = interval;
	*gpArmReg(m, 0xD07012C4) = W;
	*gpArmReg(m, 0xD07012CC) = H;
	*gpArmReg(m, 0xD07023CC) = FILE_AT;
	*gpArmReg(m, 0xD07023E0) = 11;
	*gpArmReg(m, 0xD07023D4) = 0;
	*gpArmReg(m, 0xD0702380) = OUT;
	*gpArmReg(m, 0xD0702384) = OUT + W * H;
	*gpArmReg(m, 0xD0702388) = OUT + W * H + chroma;
	*gpArmReg(m, 0xD070238C) = pieces ? 0x80000000 | half : 0;   // (YUYV only: planes would need places of their own)
	put(m, 0xD07023C0, 0);
	put(m, 0xD07023C0, 0x1001 | mode | yuyv * 0x4000u);
	for (unsigned n = 0, given = half;; n++) {
		uint32_t const irq = *gpArmReg(m, 0xD07023E4);
		if (irq & 1) break;
		if (n > 1000000) return false;
		if (irq & 8) {
			*gpArmReg(m, 0xD0702380) = OUT + given;
			*gpArmReg(m, 0xD070238C) = 0x80000000 | half;
			given += half;
			put(m, 0xD07023E4, 8);
		}
		gpArmJpegRun(m, 32);
	}
	put(m, 0xD07023E4, 1);
	uint32_t const length = *gpArmReg(m, 0xD07023F4);
	if (m->sdram[FILE_AT + length - 2] != 0xFF || m->sdram[FILE_AT + length - 1] != 0xD9 || m->sdram[FILE_AT + length]) return false;
	*gpArmReg(m, 0xD070238C) = 0;
	*gpArmReg(m, 0xD07023C4) = length;
	*gpArmReg(m, 0xD0702380) = BACK;
	*gpArmReg(m, 0xD0702384) = BACK + W * H;
	*gpArmReg(m, 0xD0702388) = BACK + W * H + chroma;
	put(m, 0xD07023C0, 0);
	put(m, 0xD07023C0, 0x1002 | mode | yuyv * 0x2000u);
	for (unsigned i = 0; i < 1000000 && !(*gpArmReg(m, 0xD07023E4) & 2); i++) gpArmJpegRun(m, 32);
	if (!(*gpArmReg(m, 0xD07023E4) & 2)) return false;
	put(m, 0xD07023E4, 2);
	for (unsigned i = 0; i < size; i++) if (abs(m->sdram[OUT + i] - m->sdram[BACK + i]) > 4) return false;
	return true;
}

int main(void) {
	static struct GpArm m;
	m.sdram = calloc(1, GPARM_SDRAM);
	if (!m.sdram) return 1;
	unsigned bad = 0;
	for (unsigned t = 0; t < 2; t++) {
		if (!run(&m, t, 0, false)) bad++, printf("whole, restarts %u: wrong\n", t);
		if (!run(&m, t, 0, true)) bad++, printf("FIFO, restarts %u: wrong\n", t);
		for (uint32_t piece = 1; piece < 70; piece++) {
			if (!run(&m, t, piece, piece & 1)) bad++, printf("pieces of %u, restarts %u: wrong\n", piece, t);
		}
	}
	static uint16_t const modes[][5] = {
		{ 0x000, 1, 1, 1, 1 }, { 0x010, 2, 1, 1, 1 }, { 0x020, 2, 2, 1, 1 }, { 0x030, 4, 1, 1, 1 }, { 0x050, 1, 2, 1, 1 },
		{ 0x060, 1, 4, 1, 1 }, { 0x120, 2, 2, 2, 1 }, { 0x220, 2, 2, 1, 2 }, { 0x130, 4, 1, 2, 1 }, { 0x260, 1, 4, 1, 2 },
	};
	for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++) {
		if (!linked(&m, modes[i][0], modes[i][1], modes[i][2], modes[i][3], modes[i][4])) bad++, printf("for the scaler, mode %03x: wrong\n", modes[i][0]);
	}
	for (unsigned t = 0; t < 12; t++) {
		unsigned const k = t % 6;   // YUYV as 4:2:2, whole and in pieces; planes as 4:2:2, 4:2:0, 4:4:4 and Y alone
		static uint16_t const kind[6][3] = { { 0x010, 1, 2048 }, { 0x010, 1, 2048 }, { 0x010, 1, 2048 }, { 0x020, 2, 1024 }, { 0x000, 1, 4096 }, { 0x040, 1, 0 } };
		if (!packed(&m, kind[k][0], kind[k][1], kind[k][2], k < 2, k == 1, t < 6 ? 0 : 5)) bad++, printf("compressing %u: wrong\n", t);
	}
	for (unsigned t = 0; t < 6; t++) {
		unsigned const high = t < 3 ? 32 : 64, width = t % 3;
		if (!cells(&m, t < 3 ? 6 : 7, width, width == 1 ? 8 : width == 2 ? 16 : high, high)) bad++, printf("cells %u: wrong\n", t);
	}
	if (!stuffing) bad++, printf("no stuffed byte in the test's data\n");
	printf("%u wrong\n", bad);
	free(m.sdram);
	return bad != 0;
}
