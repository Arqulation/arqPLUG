/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "elan.h"

#include <string.h>

// The picture, drawn whole at the start of vertical blank from the registers as they stand
// (docs/notes/elan.md, section 3)

// A palette entry's colour: lightness in bits 15-11, saturation 10-8, hue 4-0 on a wheel of 24
static double hueChannel(double p, double q, double t) {
	if (t < 0) {
		t += 1;
	} else if (t > 1) {
		t -= 1;
	}
	if (t < 1.0 / 6) {
		return p + (q - p) * 6 * t;
	}
	if (t < 0.5) {
		return q;
	}
	if (t < 2.0 / 3) {
		return p + (q - p) * (2.0 / 3 - t) * 6;
	}
	return p;
}

void elanPaletteEntry(struct Elan* m, unsigned n) {
	uint16_t const e = (uint16_t) (m->s.palette[2 * n] << 8 | m->s.palette[2 * n + 1]);
	double const l = (e >> 11) / 31.0, sat = (e >> 8 & 7) / 7.0, h = (e & 31) / 24.0;
	double r = l, g = l, b = l;
	if (sat > 0) {
		double const q = l < 0.5 ? l * (1 + sat) : l + sat - l * sat;
		double const p = 2 * l - q;
		r = hueChannel(p, q, h + 1.0 / 3);
		g = hueChannel(p, q, h);
		b = hueChannel(p, q, h - 1.0 / 3);
	}
	m->colour[n] = 0xFF000000u | (uint32_t) (r * 255) << 16 | (uint32_t) (g * 255) << 8 | (uint32_t) (b * 255);
}

static inline uint8_t ramByte(const struct Elan* m, uint32_t a) {
	return a < 0x4000 ? m->s.ram[a] : 0;
}

// ---- The EU3A05's picture chip (also the EU3A13's and EP3A19A's) ----

static uint8_t tilePixel(const struct Elan* m, uint32_t base, unsigned tile, unsigned row, unsigned col, bool big,
                         bool four) {
	if (four) {
		uint32_t a = big ? base + (tile % 16) * 8 + (tile / 16) * 2048 : base + (tile % 32) * 4 + (tile / 32) * 1024;
		uint8_t const byte = elanExtRead(m, a + row * 128 + col / 2);
		return col & 1 ? byte & 15 : byte >> 4;
	}
	uint32_t a = big ? base + (tile % 16) * 16 + (tile / 16) * 4096 : base + (tile % 32) * 8 + (tile / 32) * 2048;
	return elanExtRead(m, a + row * 256 + col);
}

static void drawTiles05(struct Elan* m, bool high) {
	const uint8_t* const v = m->s.video;
	uint8_t const control = v[0x07];
	bool const big = control & 0x40, four = control & 0x20;
	unsigned const entry = m->chip == ELAN_EU3A05 || (control & 0x80) ? 4 : 2;
	unsigned const pagesW = control & 2 ? 1 : 2, pagesH = control & 1 ? 1 : 2;
	unsigned const size = big ? 16 : 8, pw = big ? 16 : 32, ph = big ? 14 : 28;
	unsigned const mapW = pagesW * pw, mapH = pagesH * ph;
	uint32_t const ramBase = m->chip == ELAN_EU3A05 ? 0x600 : 0x200;
	uint32_t const tileBase = (uint32_t) (v[0x0A] << 8 | v[0x09]) * 0x100;
	unsigned const yScroll = (unsigned) (v[0x11] | v[0x12] << 8);
	for (unsigned line = 0; line < ELAN_HEIGHT; line++) {
		unsigned xScroll;
		if (m->chip == ELAN_EP3A19A || line < v[0x0D]) {
			xScroll = (unsigned) (v[0x0F] | v[0x10] << 8);
		} else if (line < v[0x0E]) {
			xScroll = (unsigned) (v[0x13] | v[0x14] << 8);
		} else {
			xScroll = (unsigned) (v[0x15] | v[0x16] << 8);
		}
		unsigned const source = (line + yScroll) % (mapH * size);
		unsigned const row = source / size, inRow = source % size;
		unsigned const coarse = xScroll / size, fine = xScroll % size;
		uint32_t* const out = m->picture + line * ELAN_WIDTH;
		for (unsigned k = 0; k <= ELAN_WIDTH / size; k++) {
			unsigned const column = (k + coarse) % mapW;
			unsigned const page = (column >= pw ? 1 : 0) + (row >= ph ? pagesW : 0);
			uint32_t const at = ramBase + (page * pw * ph + (row % ph) * pw + column % pw) * entry;
			unsigned const tile = (unsigned) (ramByte(m, at) | ramByte(m, at + 1) << 8);
			uint8_t attr = entry == 4 ? ramByte(m, at + 2) : 0;
			if (entry == 4 && ramByte(m, at + 3) == 0x07) {
				attr = 0; // MAME's fit for some title screens that set 0x3F here
			}
			if (((attr & 15) == 15) != high) {
				continue;
			}
			for (unsigned c = 0; c < size; c++) {
				int const x = (int) (k * size + c) - (int) fine;
				if (x < 0 || x >= ELAN_WIDTH) {
					continue;
				}
				unsigned const pixel = tilePixel(m, tileBase, tile, inRow, c, big, four);
				unsigned const pen = four ? pixel + (attr & 0xF0) : (pixel + (attr & 0x70) * 2) & 0xFF;
				out[x] = m->colour[pen & 0xFF];
			}
		}
	}
}

static void drawSprites05(struct Elan* m) {
	const uint8_t* const v = m->s.video;
	uint32_t const list = m->chip == ELAN_EU3A05 ? 0x3E00 : 0x1000;
	uint32_t const spriteBase = (uint32_t) (v[0x0C] << 8 | v[0x0B]) * 0x100;
	bool const paged = m->chip != ELAN_EU3A05;
	memset(m->prio, 0xFF, sizeof m->prio);
	// From the last entry to the first, so at equal priority the later entry wins
	for (int i = 63; i >= 0; i--) {
		const uint8_t* const e = m->s.ram + list + 8 * (unsigned) i;
		uint8_t const flags = e[0];
		if (!(flags & 0x80) || e[1] == 0xFF) {
			continue; // MAME skips a Y of 0xFF, where one game parks its player between lives
		}
		unsigned const w = (flags & 1 ? 16u : 8u) << (flags >> 4 & 1), h = (flags & 2 ? 16u : 8u) << (flags >> 5 & 1);
		uint8_t const attr = e[3];
		uint8_t const key = (attr & 15) ^ 15;
		unsigned colour = attr & 0xF0;
		if (colour & 0x80) {
			colour = 0; // MAME's fit for a menu that sets 0xF0 here
		}
		uint32_t const sheet = spriteBase + (paged ? (uint32_t) (e[6] >> 4 & 3) * 0x10000 : 0);
		for (unsigned yy = 0; yy < h; yy++) {
			unsigned const py = (e[1] + (flags & 8 ? h - 1 - yy : yy)) & 0xFF;
			if (py >= ELAN_HEIGHT) {
				continue;
			}
			unsigned const sy = flags & 0x20 ? yy >> 1 : yy;
			for (unsigned xx = 0; xx < w; xx++) {
				unsigned const sx = flags & 0x10 ? xx >> 1 : xx;
				uint8_t const pixel = elanExtRead(m, sheet + ((e[5] + sy) & 0xFF) * 256 + ((e[4] + sx) & 0xFF));
				if (pixel == v[0x18]) {
					continue;
				}
				unsigned const px = (e[2] + (flags & 4 ? w - 1 - xx : xx)) & 0xFF;
				uint8_t* const p = &m->prio[py * ELAN_WIDTH + px];
				if (key < *p) {
					*p = key;
					m->picture[py * ELAN_WIDTH + px] = m->colour[(pixel + (colour & 0x70) * 2) & 0xFF];
				}
			}
		}
	}
}

// ---- The EU3A14's picture chip ----

static unsigned bppOf(unsigned v) {
	return v & 7 ? v & 7 : 8;
}

static unsigned paletteOffset(uint8_t pp) {
	return ((unsigned) (pp >> 3 & 1) << 4 | pp >> 4) * 16;
}

// A tile's pixel, or -1 where it's clear: graphics from the ROM bus, or the CPU's RAM for the RAM layer
static int tile14(const struct Elan* m, uint32_t base, bool ram, unsigned tile, unsigned size, unsigned bpp,
                  unsigned row, unsigned col, unsigned palette) {
	unsigned bytesPerTile, bytesPerRow;
	if (bpp == 8) {
		bytesPerTile = size * size;
		bytesPerRow = size;
	} else if (bpp == 4) {
		bytesPerTile = size * size / 2;
		bytesPerRow = size / 2;
	} else if (bpp == 2) {
		bytesPerTile = 64;
		bytesPerRow = size / 4;
	} else {
		return -1;
	}
	uint32_t const offset = tile * bytesPerTile + row * bytesPerRow + col * bpp / 8;
	uint8_t byte;
	if (ram) {
		byte = ramByte(m, 0x200 + ((0x1E00 + offset) & 0x3FFF));
	} else {
		byte = elanExtRead(m, (base + offset) & 0x7FFFFF);
	}
	unsigned pixel;
	if (bpp == 8) {
		pixel = byte;
		if (!pixel) {
			return -1;
		}
		return (int) (pixel | (palette & 0x100));
	}
	pixel = bpp == 4 ? (col & 1 ? byte & 15u : byte >> 4) : byte >> (6 - 2 * (col & 3)) & 3u;
	return pixel ? (int) (pixel | palette) : -1;
}

static void plot14(struct Elan* m, int x, int y, unsigned pen, unsigned prio) {
	if (x < 0 || x >= ELAN_WIDTH || y < 0 || y >= ELAN_HEIGHT) {
		return;
	}
	uint8_t* const p = &m->prio[y * ELAN_WIDTH + x];
	if (*p <= prio) {
		*p = (uint8_t) prio;
		m->picture[y * ELAN_WIDTH + x] = m->colour[pen & 0x1FF];
	}
}

static unsigned lineScroll14(const struct Elan* m, unsigned line) {
	const uint8_t* const v = m->s.video;
	if (v[0x17] != 0x01) {
		return (unsigned) (v[0x21] | v[0x22] << 8);
	}
	static const uint8_t scroll[] = { 0x21, 0x25, 0x27, 0x29, 0x2B };
	for (unsigned n = 0; n < 5; n++) {
		if (line < v[0x1A + n]) {
			return (unsigned) (v[scroll[n]] | v[scroll[n] + 1] << 8);
		}
	}
	return 0;
}

static void drawTiles14(struct Elan* m) {
	const uint8_t* const v = m->s.video;
	uint8_t const config = v[0x10];
	unsigned const layout = config & 3;
	if (layout == 2) {
		return;
	}
	bool const wide = config & 0x80;
	unsigned const size = config & 0x10 ? 8 : 16, pw = 256 / size, ph = 224 / size;
	unsigned const entry = wide ? 4 : 2;
	uint32_t const pageBytes = pw * ph * entry;
	uint32_t const map = 0x200 + m->tileRamBase;
	uint32_t const base = (uint32_t) (v[0x15] << 8 | v[0x14]) * 0x100;
	unsigned const periodX = layout == 3 ? 256 : 512, periodY = layout == 0 ? 448 : 224;
	unsigned const yScroll = (unsigned) (v[0x23] | v[0x24] << 8);
	for (unsigned line = 0; line < ELAN_HEIGHT; line++) {
		unsigned const sy = (line + yScroll) % periodY;
		unsigned const xScroll = lineScroll14(m, line);
		for (unsigned x = 0; x < ELAN_WIDTH; x++) {
			unsigned const sx = (x + xScroll) % periodX;
			unsigned const page = (sx >= 256 ? 1 : 0) + (sy >= 224 ? 2 : 0);
			unsigned const col = (sx % 256) / size, row = (sy % 224) / size;
			uint32_t const at = map + page * pageBytes + (row * pw + col) * entry;
			unsigned const tile = (unsigned) (ramByte(m, at) | ramByte(m, at + 1) << 8);
			uint8_t pp = v[0x11];
			unsigned bpp = bppOf(v[0x12]);
			if (wide) {
				pp = ramByte(m, at + 2);
				bpp = bppOf(ramByte(m, at + 3));
			}
			int const pen = tile14(m, base, false, tile, size, bpp, sy % size, sx % size, paletteOffset(pp));
			if (pen >= 0) {
				plot14(m, (int) x, (int) line, (unsigned) pen, pp & 7);
			}
		}
	}
	// The RAM layer, over page 0 in the one-page layout
	if (layout == 3 && (v[0x40] & 0x80)) {
		unsigned const rsize = v[0x40] & 0x10 ? 8 : 16, rpw = 256 / rsize;
		uint32_t const rmap = v[0x45] == 0x06 ? 0x3980 : map + 0x700;
		uint8_t const rpp = v[0x41];
		unsigned const rbpp = bppOf(v[0x42]);
		for (unsigned y = 0; y < ELAN_HEIGHT; y++) {
			for (unsigned x = 0; x < ELAN_WIDTH; x++) {
				uint32_t const at = rmap + ((y / rsize) * rpw + x / rsize) * 2;
				if (at + 1 >= rmap + 0x700) {
					continue;
				}
				unsigned const tile = (unsigned) (ramByte(m, at) | ramByte(m, at + 1) << 8);
				int const pen = tile14(m, 0, true, tile, rsize, rbpp, y % rsize, x % rsize, paletteOffset(rpp));
				if (pen >= 0) {
					plot14(m, (int) x, (int) y, (unsigned) pen, rpp & 7);
				}
			}
		}
	}
}

static void drawSprites14(struct Elan* m) {
	const uint8_t* const v = m->s.video;
	uint32_t const list = (uint32_t) v[0x50] * 0x200;
	uint32_t const spriteBase = (uint32_t) (v[0x51] | v[0x52] << 8);
	for (unsigned i = 0; i < 256; i++) {
		uint8_t e[8];
		for (unsigned n = 0; n < 8; n++) {
			e[n] = ramByte(m, list + 8 * i + n);
		}
		if (!(e[0] & 0x80)) {
			continue;
		}
		unsigned const w = 8u << (e[0] & 3), h = 8u << (e[0] >> 2 & 3);
		unsigned const bpp = bppOf(e[6]);
		if (bpp != 8 && bpp != 7 && bpp != 4 && bpp != 2) {
			continue;
		}
		unsigned const chunk = bpp >= 5 ? 8 : bpp >= 3 ? 4 : 2;
		// Placed by a point near the middle, as MAME fits it
		int const left = (int) e[2] - (int) (w / 2) - 2, top = (int) e[1] - (int) (h / 2);
		uint32_t const word = (unsigned) (e[4] | e[5] << 8) + (uint32_t) (e[6] >> 3) * 0x10000 + spriteBase * 0x80;
		uint32_t const address = word * 2;
		unsigned const palette = paletteOffset(e[3]), prio = e[3] & 7;
		for (unsigned r = 0; r < h; r++) {
			int const y = top + (int) (e[0] & 0x20 ? h - 1 - r : r);
			if (y < 0 || y >= ELAN_HEIGHT) {
				continue;
			}
			for (unsigned c = 0; c < w; c++) {
				uint32_t const at = address + (r * (w / 8) + c / 8) * chunk;
				unsigned pixel;
				if (bpp >= 7) {
					pixel = elanExtRead(m, (at + c % 8) & 0x7FFFFF);
					if (bpp == 7) {
						pixel &= 0x7F;
					}
				} else if (bpp == 4) {
					uint8_t const byte = elanExtRead(m, (at + (c % 8) / 2) & 0x7FFFFF);
					pixel = c & 1 ? byte & 15u : byte >> 4;
				} else {
					uint8_t const byte = elanExtRead(m, (at + (c % 8) / 4) & 0x7FFFFF);
					pixel = byte >> (6 - 2 * (c & 3)) & 3u;
				}
				if (!pixel) {
					continue;
				}
				int const x = left + (int) (e[0] & 0x10 ? w - 1 - c : c);
				plot14(m, x, y, pixel | palette, prio);
			}
		}
	}
}

void elanDrawFrame(struct Elan* m) {
	if (!m->picture) {
		return;
	}
	for (unsigned n = 0; n < ELAN_WIDTH * ELAN_HEIGHT; n++) {
		m->picture[n] = m->colour[0];
	}
	if (m->chip == ELAN_EU3A14) {
		memset(m->prio, 0, sizeof m->prio);
		drawTiles14(m);
		drawSprites14(m);
	} else {
		drawTiles05(m, false);
		drawSprites05(m);
		drawTiles05(m, true);
	}
}
