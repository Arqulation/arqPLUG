/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "vt1682.h"

// The VT1682's picture, a line at a time (docs/notes/vt1682.md, section 5): two tile layers and the
// sprites drawn into two palette buffers by depth, then mixed.

enum { FAR = 8 };

struct Buffers {
	uint8_t pix[2][VT_WIDTH];
	uint8_t pri[2][VT_WIDTH];
};

static inline void put(struct Buffers* b, unsigned which, int x, uint8_t index, uint8_t depth) {
	for (unsigned n = 0; n < 2; n++) {
		if ((which >> n & 1) && depth < b->pri[n][x]) {
			b->pix[n][x] = index;
			b->pri[n][x] = depth;
		}
	}
}

// Pen `col` of a row of pixels at `address`, `bpp` bits each, four at a time in bpp / 2 bytes
static inline unsigned pen(struct Vt1682* m, uint32_t address, unsigned col, unsigned bpp) {
	uint32_t const group = address + (col >> 2) * (bpp / 2);
	uint32_t v = 0;
	for (unsigned n = 0; n < bpp / 2; n++) {
		v |= (uint32_t) vtExtRead(m, group + n) << (8 * n);
	}
	return v >> ((col & 3) * bpp) & ((1u << bpp) - 1);
}

static void drawLayer(struct Vt1682* m, unsigned layer, unsigned line, struct Buffers* b) {
	const uint8_t* const v = m->s.video;
	uint8_t const control = v[layer ? 0x17 : 0x13];
	if (!(control & 0x80)) {
		return;
	}
	unsigned const which = v[0x0F] >> (layer * 2) & 3;
	if (!which) {
		return;
	}
	int xs = v[layer ? 0x14 : 0x10];
	int const ys = v[layer ? 0x15 : 0x11];
	uint8_t const sc = v[layer ? 0x16 : 0x12];
	if (v[0x20] & (layer ? 0x20 : 0x10)) {
		xs += (int8_t) m->s.ram[(v[0x20] & 15) * 0x100 + line];
	}
	uint32_t const segment = (uint32_t) (v[layer ? 0x1E : 0x1C] | (v[layer ? 0x1F : 0x1D] & 15) << 8);
	uint32_t const base = segment * 0x2000;
	bool const big = control & 1;
	unsigned const field = control >> 2 & 3;
	unsigned const bpp = field == 3 ? 8 : field == 2 ? 6 : 4;
	unsigned const depth = control >> 4 & 3;
	bool const palMode = (control & 0x40) && !m->ignorePalDepth;
	bool const hs = sc & 4, vs = sc & 8, x8 = sc & 1, y8 = sc & 2;
	unsigned const width = hs ? 512 : 256, height = vs ? 512 : 256;
	unsigned const size = big ? 16 : 8;
	unsigned const rowBytes = size * bpp / 8;
	unsigned const my = (unsigned) (line - ys) & (height - 1);
	unsigned const py = my >> 8;
	for (int x = 0; x < VT_WIDTH; x++) {
		unsigned const mx = (unsigned) (x - xs) & (width - 1);
		unsigned const px = mx >> 8;
		unsigned page;
		if (!big) {
			page = hs && vs ? 0 : hs ? ((px ^ x8) ? 0x800 : 0) : vs ? ((py ^ y8) ? 0x800 : 0) : (x8 || y8) ? 0x800 : 0;
		} else {
			page = hs && vs ? (((py ^ y8) * 2 + (px ^ x8)) * 0x200)
			     : hs       ? ((px ^ x8) ? 0x200 : 0)
			     : vs       ? ((py ^ y8) ? 0x200 : 0)
			                : (y8 * 2u + x8) * 0x200;
			page += layer ? 0x800 : 0;
		}
		unsigned const at = page + (big ? ((my & 255) >> 4) * 0x20 + ((mx & 255) >> 4) * 2
		                                : ((my & 255) >> 3) * 0x40 + ((mx & 255) >> 3) * 2);
		uint16_t const entry = (uint16_t) (m->s.vram[at & 0x1FFF] | m->s.vram[(at + 1) & 0x1FFF] << 8);
		unsigned const tile = entry & 0xFFF;
		if (!tile) {
			continue;
		}
		unsigned palette = entry >> 12, tileDepth = depth;
		if (palMode) {
			tileDepth = palette & 3;
			palette = (palette & 0xC) | depth;
		}
		unsigned const p = pen(m, base + tile * rowBytes * size + (my % size) * rowBytes, mx % size, bpp);
		if (!p) {
			continue;
		}
		uint8_t const index = (uint8_t) (bpp == 4 ? p | palette << 4 : bpp == 6 ? p | (palette & 0xC) << 4 : p);
		put(b, which, x, index, (uint8_t) (2 * tileDepth + 1));
	}
}

static void drawSprites(struct Vt1682* m, unsigned line, struct Buffers* b) {
	const uint8_t* const v = m->s.video;
	if (!(v[0x18] & 4)) {
		return;
	}
	unsigned const w = v[0x18] & 1 ? 16 : 8, h = v[0x18] & 2 ? 16 : 8;
	uint32_t const base = (uint32_t) (v[0x1A] | (v[0x1B] & 15) << 8) * 0x2000;
	for (unsigned i = 0; i < 240; i++) {
		const uint8_t* const s = m->s.spram + i * 8;
		unsigned const tile = s[0] | (s[1] & 15) << 8;
		if (!tile) {
			continue;
		}
		int const y = s[5] & 1 ? s[4] - 256 : s[4];
		if ((int) line < y || (int) line >= y + (int) h) {
			continue;
		}
		int const x = s[3] & 1 ? s[2] - 256 : s[2];
		unsigned row = line - y;
		if (s[3] & 4) {
			row = h - 1 - row;
		}
		unsigned const which = v[0x18] & 8 ? 3 : s[5] & 2 ? 2 : 1;
		uint8_t const depth = (uint8_t) (2 * (s[3] >> 3 & 3));
		unsigned const palette = s[1] >> 4;
		uint32_t const address = base + tile * (w / 2) * h + row * (w / 2);
		for (unsigned c = 0; c < w; c++) {
			int const sx = x + (int) c;
			if (sx < 0 || sx >= VT_WIDTH) {
				continue;
			}
			unsigned const p = pen(m, address, s[3] & 2 ? w - 1 - c : c, 4);
			if (p) {
				put(b, which, sx, (uint8_t) (p | palette << 4), depth);
			}
		}
	}
}

static inline uint32_t colour(const uint8_t* vram, unsigned entry) {
	uint16_t const c = (uint16_t) (vram[0x1C00 + entry * 2] | vram[0x1C01 + entry * 2] << 8);
	unsigned const r = c >> 10 & 31, g = c >> 5 & 31, bl = c & 31;
	return (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (bl << 3 | bl >> 2);
}

void vtDrawLine(struct Vt1682* m, unsigned line, uint32_t* row) {
	struct Buffers b;
	for (unsigned n = 0; n < 2; n++) {
		for (unsigned x = 0; x < VT_WIDTH; x++) {
			b.pix[n][x] = 0;
			b.pri[n][x] = FAR;
		}
	}
	drawLayer(m, 0, line, &b);
	drawLayer(m, 1, line, &b);
	drawSprites(m, line, &b);
	// Palette 1 is the upper half of palette RAM, palette 2 the lower
	for (unsigned x = 0; x < VT_WIDTH; x++) {
		uint8_t const p1 = b.pix[0][x], p2 = b.pix[1][x];
		unsigned entry;
		if (b.pri[0][x] <= b.pri[1][x]) {
			entry = p1 ? 0x100 + p1 : p2 ? p2 : 0x100;
		} else {
			entry = p2 ? p2 : p1 ? 0x100 + p1 : 0;
		}
		row[x] = colour(m->s.vram, entry);
	}
}
