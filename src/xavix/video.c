/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "xavix.h"

#include <string.h>

// The picture, a line at a time with the registers as they stand (docs/notes/xavix.md, section 4)

// A palette entry's colour: its hue around a wheel of 24 (red through yellow, green, cyan, blue and
// magenta, a quarter step each), saturation scaling the chroma and lightness giving the luma
static uint32_t colourOf(uint8_t lo, uint8_t hi) {
	unsigned const hue = lo & 31, sat = lo >> 5 & 7, light = hi & 31;
	double rgb[3] = { 0, 0, 0 };
	if (hue < 24) {
		double const f = (hue & 3) / 4.0;
		switch (hue >> 2) {
		case 0: rgb[0] = 1; rgb[1] = f; break;
		case 1: rgb[0] = 1 - f; rgb[1] = 1; break;
		case 2: rgb[1] = 1; rgb[2] = f; break;
		case 3: rgb[1] = 1 - f; rgb[2] = 1; break;
		case 4: rgb[2] = 1; rgb[0] = f; break;
		default: rgb[2] = 1; rgb[0] = 1; rgb[2] = 1 - f; break;
		}
	}
	double const y = light / 20.0;
	double chroma = sat / 5.0;
	double const z = 0.299 * rgb[0] + 0.587 * rgb[1] + 0.114 * rgb[2];
	if (y < z) {
		chroma *= z > 0 ? y / z : 0;
	} else if (z < 1) {
		chroma *= (1 - y) / (1 - z);
	}
	uint32_t out = 0;
	for (int i = 0; i < 3; i++) {
		double v = ((rgb[i] - z) * chroma + y) * 0.92;
		v = v < 0 ? 0 : v > 1 ? 1 : v;
		out = out << 8 | (uint32_t) (v * 255 + 0.5);
	}
	return out;
}

void xavPaletteEntry(struct Xavix* m, unsigned n) {
	m->palette[n] = colourOf(m->s.palette[n], m->s.palette[0x100 | n]);
}

// The same for the bitmap layer's palette
void xavBitmapPaletteEntry(struct Xavix* m, unsigned n) {
	m->bitPalette[n] = colourOf(m->s.bitPal[n], m->s.bitPal[0x100 | n]);
}

static inline bool transparent(const struct Xavix* m, unsigned colour) {
	return (m->s.palette[colour] & 31) >= 24;
}

// SuperXaviX's extended segment register: a byte address of 25 bits, whatever the program leaves above them
static inline uint32_t extSegment(const struct Xavix* m, unsigned n) {
	const uint8_t* const e = m->s.extSegments + 4 * n;
	return (uint32_t) e[0] | (uint32_t) e[1] << 8 | (uint32_t) e[2] << 16 | (uint32_t) (e[3] & 1) << 24;
}

// Where a graphics segment starts. SuperXaviX adds its extended register to the first chip's, but not in
// the layers' mode 0x0E, which one program uses with another screen's address left in it.
static inline uint32_t segment(const struct Xavix* m, unsigned mode, unsigned n) {
	return ((uint32_t) m->s.segments[2 * n + 1] << 16 | (uint32_t) m->s.segments[2 * n] << 8) +
	       (m->generation == 2 && mode != 0x0E ? extSegment(m, n) : 0);
}

// bpp bits from the bitstream at address, starting bit bits into it, low bit first
static inline unsigned pixelBits(const struct Xavix* m, uint32_t address, uint32_t bit, unsigned bpp) {
	uint32_t at = address + (bit >> 3);
	unsigned const shift = bit & 7;
	unsigned v = xavPixelRead(m, at) >> shift;
	unsigned got = 8 - shift;
	while (got < bpp) {
		v |= (unsigned) xavPixelRead(m, ++at) << got;
		got += 8;
	}
	return v & ((1u << bpp) - 1);
}

// What a tile's or sprite's two flip bits do. SuperXaviX's lines are twice as wide and nothing on it is flipped: its
// pixels are two dots each, or with the vertical bit one, the left or by the horizontal bit the right dot of the two,
// so a pair laid over each other shows twice the detail.
struct Look {
	bool flipX, flipY;
	unsigned first, dots, step; // the dots of a pixel it fills, and how many a pixel is
};

static struct Look look(const struct Xavix* m, bool x, bool y) {
	if (m->width != 512) {
		return (struct Look) { x, y, 0, 1, 1 };
	}
	return y ? (struct Look) { false, false, x, 1, 2 } : (struct Look) { false, false, 0, 2, 2 };
}

// One row of a tile or sprite, width w, at screen column x
static void drawRow(struct Xavix* m, uint32_t* row, int x, uint32_t address, unsigned rowIndex, unsigned w,
                    unsigned bpp, unsigned palette, unsigned prio, struct Look how, int clipLo, int clipHi) {
	if (bpp > 4) {
		palette &= ~((1u << (bpp - 4)) - 1);
	}
	uint32_t const base = rowIndex * w * bpp;
	for (unsigned i = 0; i < w; i++) {
		int const sx = x + (int) i;
		if (sx < clipLo || sx > clipHi) {
			continue;
		}
		unsigned const p = pixelBits(m, address, base + (how.flipX ? w - 1 - i : i) * bpp, bpp);
		unsigned const colour = (p + 16 * palette) & 0xFF;
		if (transparent(m, colour)) {
			continue;
		}
		unsigned const from = (unsigned) sx * how.step + how.first;
		for (unsigned dot = from; dot < from + how.dots; dot++) {
			if (prio >= m->prio[dot]) {
				row[dot] = m->palette[colour];
				m->prio[dot] = (uint8_t) prio;
				m->drawn[dot] = true;
			}
		}
	}
}

static void drawLayer(struct Xavix* m, uint32_t* row, unsigned which, unsigned line, int clipLo, int clipHi) {
	const uint8_t* const r = m->s.layer[which];
	if (!(r[7] & 0x80)) {
		return;
	}
	unsigned const mode = r[7] & 0x7F;
	unsigned const size = r[3] >> 4 & 3;
	unsigned const tw = size & 1 ? 16 : 8, th = size & 2 ? 16 : 8;
	unsigned const cols = 256 / tw;
	unsigned const bpp = (r[3] >> 1 & 7) + 1;
	unsigned const mapY = (line + r[5]) & 255;
	unsigned const ty = mapY % th;
	bool const header = (mode & 0x10) != 0;
	bool const wide = mode == 0x04 || mode == 0x07 || mode == 0x14;
	for (unsigned col = 0; col < cols; col++) {
		unsigned const k = (mapY / th) * cols + col;
		uint32_t tile = r[0] ? xavVideoRead(m, (uint16_t) ((r[0] << 8) + k)) : 0;
		if (mode != 0x00 && mode != 0x08) {
			tile |= (uint32_t) xavVideoRead(m, (uint16_t) ((r[1] << 8) + k)) << 8;
		}
		if (wide) {
			tile |= (uint32_t) xavVideoRead(m, (uint16_t) ((r[2] << 8) + k)) << 16;
		}
		if (!tile) {
			continue;
		}
		unsigned palette = r[6] >> 4, prio = r[6] & 15;
		bool flipX = r[3] & 0x40, flipY = r[3] & 0x80;
		if ((mode & 8) && !wide && !header) {
			uint8_t const attr = xavVideoRead(m, (uint16_t) ((r[2] << 8) + k));
			palette = attr >> 4;
			prio = attr & 15;
		}
		uint32_t address;
		if (header) {
			address = mode == 0x14 ? tile : segment(m, mode, tile >> 12 & 15) + (tile & 0xFFF);
			uint8_t b = xavVideoRead(m, address++ & 0xFFFFFF);
			palette = b >> 4;
			flipX = (b & 1) && (b & 4);
			flipY = (b & 1) && (b & 8);
			for (unsigned n = 0; (b & 15) != 6 && n < 16; n++) {
				b = xavVideoRead(m, address++ & 0xFFFFFF);
			}
		} else if (wide) {
			address = mode == 0x07 ? tile * 8 : tile;
		} else if (mode & 2) {
			address = mode & 1 ? segment(m, mode, tile >> 12 & 15) + (tile & 0xFFF) : segment(m, mode, tile >> 13 & 7) + (tile & 0x1FFF) * 8;
		} else if (mode == 0x0D && m->generation == 2) {
			// SuperXaviX's tile mode from extended segment 0
			address = extSegment(m, 0) + tile * (tw * th / 8) * bpp;
		} else {
			address = segment(m, mode, 0) + tile * (tw * th / 8) * bpp;
		}
		int const x = (int) (col * tw + r[4]) & 255;
		struct Look const how = look(m, flipX, flipY);
		unsigned const rowIndex = how.flipY ? th - 1 - ty : ty;
		drawRow(m, row, x, address, rowIndex, tw, bpp, palette, prio, how, clipLo, clipHi);
		if (x + (int) tw > 256) {
			drawRow(m, row, x - 256, address, rowIndex, tw, bpp, palette, prio, how, clipLo, clipHi);
		}
	}
}

static void drawSprites(struct Xavix* m, uint32_t* row, unsigned line, int clipLo, int clipHi) {
	const uint8_t* const t = m->s.sprites;
	unsigned const mode = m->s.spriteMode & 0x7F;
	for (int i = 255; i >= 0; i--) {
		uint8_t const a0 = t[i], a1 = t[0x100 + i];
		unsigned const w = a1 & 4 ? 16 : 8, h = a1 & 8 ? 16 : 8;
		int const top = (int8_t) (uint8_t) ~t[0x200 + i] + 129 - (int) h / 2;
		if ((int) line < top || (int) line >= top + (int) h) {
			continue;
		}
		int8_t const sx = (int8_t) t[0x300 + i];
		int left = sx + 128 - (int) w / 2;
		if (m->s.highXUsed) {
			bool const high = t[0x400 + i] & 1;
			if (sx < 0 && !high) {
				left -= 128;
			} else if (sx >= 0 && high) {
				left += 128;
			}
		}
		if (left < -128) {
			left += 384;
		}
		unsigned const bpp = (a0 >> 1 & 7) + 1;
		uint32_t tile = t[0x500 + i];
		if (mode != 0x00) {
			tile |= (uint32_t) t[0x600 + i] << 8;
		}
		if (mode == 0x04 || mode == 0x07) {
			tile |= (uint32_t) t[0x700 + i] << 16;
		}
		uint32_t address;
		switch (mode) {
		case 0x02: address = segment(m, mode, tile >> 13 & 7) + (tile & 0x1FFF) * 8; break;
		case 0x04: address = tile; break;
		case 0x07: address = tile * 8; break;
		default:
			address = segment(m, mode, 0) + tile * (w * h / 8) * bpp;
			break;
		}
		unsigned const y = line - (unsigned) top;
		struct Look const how = look(m, a1 & 1, a1 & 2);
		drawRow(m, row, left, address, how.flipY ? h - 1 - y : y, w, bpp, a0 >> 4, a1 >> 4, how, clipLo, clipHi);
	}
}

// SuperXaviX's bitmap layer on a 512-wide line: each pixel's colour, or transparent
static bool drawBitmap(struct Xavix* m, unsigned line, uint32_t* out, bool* on, unsigned* prio) {
	const uint8_t* const b = m->s.bitmap;
	uint8_t const mode = b[0x14];
	if (!(mode & 1)) {
		return false;
	}
	// The picture starts 28 lines further down a 50 Hz frame
	int const start = m->pal ? 6 - 28 : 6;
	int const top = (b[0] | b[1] << 8) + start, bottom = (b[2] | b[3] << 8) + start;
	int const l = (int) line - top;
	if (l <= 0 || (int) line >= bottom) {
		return false;
	}
	unsigned const bpp = (mode >> 1 & 7) + 1;
	*prio = mode >> 4;
	// Its pixels last 1 to 8 of the clock's quarter dots, and its left and right count them from the line's start, 0x240
	// quarter dots before the picture (two pixels less at the widest, which fits those programs better)
	int const wide = (b[0x13] >> 4 & 7) + 1, before = wide == 8 ? 0x230 : 0x240;
	int const left = b[4] | b[5] << 8, right = b[6] | b[7] << 8;
	uint32_t const base = (uint32_t) (b[0x10] | b[0x11] << 8) * 0x800 + (uint32_t) (b[8] | b[9] << 8) * 8 +
	                      (uint32_t) l * b[0x12] * 8;
	bool any = false;
	for (int c = 0; c < 512; c++) {
		int const x = (c * 4 + before) / wide;
		if (x < left || x >= right) {
			continue;
		}
		unsigned const p = pixelBits(m, base, (uint32_t) (x - left) * bpp, bpp);
		if ((m->s.bitPal[p] & 31) < 24) {
			out[c] = m->bitPalette[p];
			on[c] = true;
			any = true;
		}
	}
	return any;
}

void xavDrawLine(struct Xavix* m, unsigned line) {
	bool const super = m->width == 512;
	uint32_t* const row = super ? m->line : m->picture + (line - XAV_FIRST_LINE) * XAV_WIDTH;
	int clipLo = 0, clipHi = XAV_WIDTH - 1;
	const uint8_t* const arena = m->s.arena;
	if ((arena[2] & 1) && arena[0] != 0x00 && arena[0] != 0xFF && arena[1] != 0x00 && arena[1] != 0xFF) {
		clipLo = arena[1] - 2;
		clipHi = arena[0] - 3;
	}
	uint32_t const back = m->palette[0];
	int const dots = super ? 2 : 1;
	for (int x = 0; x < XAV_WIDTH * dots; x++) {
		row[x] = x / dots >= clipLo && x / dots <= clipHi ? back : 0;
	}
	memset(m->prio, 0, sizeof m->prio);
	memset(m->drawn, 0, sizeof m->drawn);
	if (clipLo < 0) {
		clipLo = 0;
	}
	if (clipHi > XAV_WIDTH - 1) {
		clipHi = XAV_WIDTH - 1;
	}
	if (clipLo <= clipHi) {
		drawLayer(m, row, 0, line, clipLo, clipHi);
		drawLayer(m, row, 1, line, clipLo, clipHi);
		drawSprites(m, row, line, clipLo, clipHi);
	}
	if (!super) {
		return;
	}
	// SuperXaviX: the line under or over the bitmap by priority. A pixel only replaces one of
	// lower or equal priority, so the bitmap drawn first shows wherever the line's own winner is below it.
	uint32_t* const out = m->picture + (line - XAV_FIRST_LINE) * 512;
	uint32_t bitmap[512];
	bool on[512] = { false };
	unsigned bprio = 0;
	bool const any = drawBitmap(m, line, bitmap, on, &bprio);
	for (int x = 0; x < 512; x++) {
		int const p = x >> 1;
		bool const inside = p >= clipLo && p <= clipHi;
		out[x] = any && on[x] && inside && (!m->drawn[x] || m->prio[x] < bprio) ? bitmap[x] : row[x];
	}
}
