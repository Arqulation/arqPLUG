/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "gpl.h"
#include "team.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// The picture unit: the SPG2xx's tile layers and sprites, four layers of them, with graphics anywhere in
// the chip-select space and four palettes of 256. Registers by their address less 0x7000.
enum {
	V_BLEND = 0x2A, V_FADE = 0x30, V_SATURATION = 0x3C, V_PAL_CTRL = 0x3A, V_SPRITE_CTRL = 0x42, V_FBI = 0x78, V_FBO = 0x7A, V_PPU = 0x7F,
};

// Each layer's registers: attributes, control, the tile map's and attribute map's addresses two words on
// from layerRegs; X and Y scroll; and its graphics' base, low and high words. Layers 2 and 3 have two more
// words after their scroll, unused here (MAME's lead).
static const uint8_t layerRegs[4] = { 0x10, 0x16, 0x02, 0x0A };
static const uint8_t layerScroll[4] = { 0x10, 0x16, 0x00, 0x08 };
static const uint8_t layerBaseLow[4] = { 0x20, 0x21, 0x23, 0x24 };
static const uint8_t layerBaseHigh[4] = { 0x2B, 0x2C, 0x2E, 0x2F };

// Who draws a line, and where. Lines of a picture for the frame buffer can be drawn by several threads at once, into
// memory apart from it: those can't read what has side effects, or words the picture itself will replace
struct Pen {
	struct Gpl* m;
	uint16_t* line;
	bool apart;                 // one of several, with what the picture replaces from into up to intoEnd
	uint16_t const *into, *intoEnd;
	bool unsure;                // it came to a word it can't read, so what it drew doesn't count
};

// A word of the CPU's map below the chip-select space
static uint16_t lowWord(struct Pen* pen, uint32_t a) {
	if (a < 0x7000) {
		return pen->m->s.ram[a];
	}
	if (pen->apart) {
		pen->unsure = true;
		return 0;
	}
	return gplBusRead(pen->m, a);
}

// n words of graphics in one piece, or NULL
static const uint16_t* graphicsRun(struct Pen* pen, uint32_t a, unsigned n) {
	uint16_t const* const at = gplRun(pen->m, a, n);
	if (pen->apart && at && (uintptr_t) at < (uintptr_t) pen->intoEnd && (uintptr_t) (at + n) > (uintptr_t) pen->into) {
		pen->unsure = true;
	}
	return at;
}

// A word of graphics: below the chip-select space from the CPU's map, above it from the space itself
static uint16_t graphicsWord(struct Pen* pen, uint32_t a) {
	struct Gpl* const m = pen->m;
	a &= 0x7FFFFFF;
	if (a < 0x20000) {
		return lowWord(pen, a);
	}
	if (pen->apart) {
		graphicsRun(pen, a, 1);
	}
	return gplCsRead(m, a - 0x20000);
}

// Where a layer's or the sprites' graphics start: the low word times 64, or with FREE set in P_PPU_Ctrl a
// 27-bit address from both words
static uint32_t graphicsBase(const struct GplState* s, unsigned low, unsigned high) {
	if (s->video[V_PPU] & 0x40) {
		return (uint32_t) (s->video[high] & 0x7FF) << 16 | s->video[low];
	}
	return (uint32_t) s->video[low] * 0x40;
}

// A palette entry as 15-bit colour, bit 15 for none. With bit 1 of P_Palette_Control an entry has 25 bits: green
// and blue in the first two banks, red and the bit for none two banks up
static uint16_t colour(const struct GplState* s, unsigned i) {
	if (!(s->video[V_PAL_CTRL] & 2)) {
		return s->palette[i & 0x3FF];
	}
	uint16_t const gb = s->palette[i & 0x1FF], r = s->palette[0x200 | (i & 0x1FF)];
	return (uint16_t) ((r & 0x100) << 7 | (r & 0xF8) << 7 | (gb & 0xF800) >> 6 | (gb & 0xF8) >> 3);
}

// Over on under at level 32nds: the three channels spread out with ten bits each, so one multiplication does them all
static inline uint16_t rgbMix(uint16_t under, uint16_t over, unsigned level) {
	uint32_t const apart = 0x03E07C1F;
	uint32_t const a = (under | (uint32_t) under << 16) & apart, b = (over | (uint32_t) over << 16) & apart;
	uint32_t const r = (a * (32 - level) + b * level) >> 5 & apart;
	return (uint16_t) (r | r >> 16);
}

// A row of a tile or sprite: w pixels of bpp bits from the word at addr on, high byte first, top bit
// first, onto the line from x on (wrapping at wrap), through the palette from base
static inline void stripRow(struct Pen* pen, int x, unsigned w, uint32_t addr, const uint16_t* words, unsigned bpp,
                            bool flipX, unsigned base, bool blend, unsigned level, unsigned wrap) {
	struct Gpl* const m = pen->m;
	// With plain 15-bit colours and the graphics in one piece there's nothing to work out for each word
	uint16_t const* const palette = (m->s.video[V_PAL_CTRL] & 2) ? NULL : m->s.palette;
	unsigned const width = m->width, step = flipX ? ~0u : 1u;
	unsigned to = (unsigned) x + (flipX ? w - 1 : 0);
	uint32_t bits = 0;
	unsigned have = 0;
	for (unsigned i = 0; i < w; i++, to += step) {
		if (have < bpp) {
			uint16_t const v = words ? *words++ : graphicsWord(pen, addr++);
			bits = bits << 16 | (uint16_t) (v << 8 | v >> 8);
			have += 16;
		}
		have -= bpp;
		unsigned const at = to & wrap;
		if (at >= width) {
			continue;
		}
		unsigned const i0 = base + (bits >> have & ((1u << bpp) - 1));
		uint16_t const rgb = palette ? palette[i0 & 0x3FF] : colour(&m->s, i0);
		if (rgb & 0x8000) {
			continue;
		}
		uint16_t* const dot = &pen->line[at];
		*dot = blend && !(*dot & 0x8000) ? rgbMix(*dot, rgb, level) : rgb;
	}
}

// The same for a row that's all on the line, with its graphics in one piece and plain 15-bit colours: eight dots
// at a time, which are bpp / 2 whole words at every depth
static inline void stripWhole(const uint16_t* palette, uint16_t* dot, unsigned w, const uint16_t* words, unsigned bpp,
                              bool flipX, unsigned base, bool blend, unsigned level) {
	int const step = flipX ? -1 : 1;
	for (unsigned i = 0; i < w; i += 8) {
		uint64_t bits = 0;
		for (unsigned k = 0; k < bpp / 2; k++) {
			uint16_t const v = *words++;
			bits = bits << 16 | (uint16_t) (v << 8 | v >> 8);
		}
		for (unsigned k = 0; k < 8; k++, dot += step) {
			uint16_t const rgb = palette[(base + (unsigned) (bits >> (7 - k) * bpp & ((1u << bpp) - 1))) & 0x3FF];
			if (!(rgb & 0x8000)) {
				*dot = blend && !(*dot & 0x8000) ? rgbMix(*dot, rgb, level) : rgb;
			}
		}
	}
}

static void strip(struct Pen* pen, int x, unsigned w, uint32_t addr, unsigned bpp, bool flipX, unsigned base,
                  bool blend, unsigned level, unsigned wrap) {
	struct Gpl* const m = pen->m;
	unsigned const first = (unsigned) x & wrap;
	if (first >= m->width && first + w - 1 <= wrap) {
		return;  // all of it past the right edge
	}
	uint16_t const* const words = graphicsRun(pen, addr & 0x7FFFFFF, (w * bpp + 15) / 16);
	if (!words || (m->s.video[V_PAL_CTRL] & 2) || first + w > m->width || first + w - 1 > wrap || w % 8) {
		stripRow(pen, x, w, addr, words, bpp, flipX, base, blend, level, wrap);
		return;
	}
	uint16_t* const dot = &pen->line[flipX ? first + w - 1 : first];
#define WHOLE(depth) \
	case depth: \
		if (blend) { \
			stripWhole(m->s.palette, dot, w, words, depth, flipX, base, true, level); \
		} else { \
			stripWhole(m->s.palette, dot, w, words, depth, flipX, base, false, 0); \
		} \
		break;
	switch (bpp) {
	WHOLE(2)
	WHOLE(4)
	WHOLE(6)
	WHOLE(8)
	}
#undef WHOLE
}

static unsigned blendLevel(const struct GplState* s) {
	static const uint8_t levels[4] = { 8, 16, 24, 32 };
	return levels[s->video[V_BLEND] & 3];
}

// A layer at one depth on one line
// A word of a layer's tile map, or its attribute map: the registers from 0x70B4 have the top halves of their
// addresses, for maps outside the chip's own RAM
static uint16_t mapWord(struct Pen* pen, unsigned layer, bool attributes, unsigned at) {
	struct Gpl* const m = pen->m;
	uint16_t const low = (uint16_t) (m->s.video[layerRegs[layer] + (attributes ? 5 : 4)]);
	uint32_t const high = m->s.video[0xB4 + 2 * layer + attributes];
	return high ? graphicsWord(pen, (high << 16 | low) + at) : lowWord(pen, (uint16_t) (low + at));
}

static void turnedLayer(struct Pen* pen, unsigned line, unsigned layer, uint32_t graphics, unsigned upper, unsigned wide, unsigned high);
static void zoomedLine(struct Pen* pen, unsigned line, unsigned layer, uint32_t graphics, unsigned upper);

// The widths a layer's picture can have when it is one block instead of tiles
static const uint16_t blockWidths[4] = { 320, 640, 512, 1024 };

static void drawLayer(struct Pen* pen, unsigned line, unsigned depth, unsigned layer) {
	struct Gpl* const m = pen->m;
	struct GplState* const s = &m->s;
	uint16_t const* const r = &s->video[layerRegs[layer]];
	uint16_t const* const sc = &s->video[layerScroll[layer]];
	unsigned const attr = r[2], ctrl = r[3];
	if (!(ctrl & 8) || (attr >> 12 & 3) != depth) {
		return;
	}
	unsigned const bpp = ((attr & 3) + 1) * 2;
	uint32_t const graphics = graphicsBase(s, layerBaseLow[layer], layerBaseHigh[layer]);
	// The high base word's top bit moves the layer to the upper half of the colours (MAME's lead)
	unsigned const upper = (s->video[layerBaseHigh[layer]] & 0x8000) ? 0x200 : 0;
	if (ctrl & 1) {
		// Line map: each line's data from a table of addresses, their top bits a byte of the attribute map;
		// with bit 7 the line is 16-bit colours, bit 15 clear (MAME's lead). With whole base addresses bit 1
		// means no table: the picture is one block, as wide as the tile height's bits say
		unsigned const row = (line + sc[1]) & ((s->video[V_PPU] & 0x10) ? 0x1FF : 0xFF);
		uint32_t from = graphics;
		if (s->video[V_PPU] & 0x40) {
			if (!(ctrl & 2) && (layer < 2 || !(ctrl & 0x60))) {
				zoomedLine(pen, line, layer, graphics, upper);
				return;
			}
			if (!graphics && (ctrl & 0x80)) {   // but with none given the table has each line's
				uint16_t const e = mapWord(pen, layer, true, row / 2);
				from = mapWord(pen, layer, false, row) | (uint32_t) ((row & 1) ? e >> 8 : e & 0xFF) << 16;
			} else if (layer >= 2 && (ctrl & 0x60)) {
				turnedLayer(pen, line, layer, graphics, upper, blockWidths[attr >> 6 & 3], 512);
				return;
			}
			if (graphics || !(ctrl & 0x80)) from += row * (blockWidths[attr >> 6 & 3] * ((ctrl & 0x80) ? 16 : bpp) / 16);
		} else {
			uint16_t high = mapWord(pen, layer, true, row / 2);
			high = (row & 1) ? high >> 8 : high & 0xFF;
			from += mapWord(pen, layer, false, row) | (uint32_t) high << 16;
		}
		if (ctrl & 0x80) {
			for (unsigned x = 0; x < m->width; x++) {
				uint16_t const rgb = graphicsWord(pen, from + x);
				if (!(rgb & 0x8000)) {
					pen->line[x] = rgb;
				}
			}
			return;
		}
		strip(pen, 0, m->width, from, bpp, false, upper | (((attr & 0x0F00) >> 4) >> bpp << bpp), false, 0, 0x3FF);
		return;
	}
	unsigned const wide = (attr & 0x8000) ? 1024 : 512, high = ((attr & 0x8000) ? 512u : 256u) << (attr >> 14 & 1);
	unsigned const tileW = 8u << (attr >> 4 & 3), tileH = 8u << (attr >> 6 & 3);
	unsigned const across = wide / tileW, wordsPerRow = bpp * tileW / 16;
	bool const direct = s->video[V_PPU] & 4;
	unsigned const wordsPerTile = direct ? 8 : wordsPerRow * tileH;
	if (layer >= 2 && (ctrl & 0x60)) {
		turnedLayer(pen, line, layer, graphics, upper, wide, high);
		return;
	}
	unsigned const y = (line + sc[1]) & (high - 1), tileRow = y / tileH, inTile = y % tileH;
	int xscroll = sc[0];
	if (ctrl & 0x10) {
		xscroll += (int16_t) s->rowScroll[line & 0xFF];
	}
	int const first = xscroll >> (3 + (attr >> 4 & 3));
	for (unsigned col = 0; col <= m->width / tileW; col++) {
		unsigned const tx = (unsigned) (col + (unsigned) first) & (across - 1);
		unsigned const at = tx + across * tileRow;
		uint32_t tile = mapWord(pen, layer, false, (ctrl & 4) ? 0 : at);
		if (!tile && (s->video[V_PPU] & 2)) {
			continue;
		}
		unsigned a = attr, blend = ctrl & 0x100;
		uint16_t e = mapWord(pen, layer, true, (ctrl & 4) ? 0 : at / 2);
		e = (tx & 1) ? e >> 8 : e & 0xFF;
		int const x = (int) (col * tileW) - (xscroll & (int) (tileW - 1));
		if (ctrl & 0x80) {
			// RGB565, all of it solid: the map has each tile's address, the attribute byte its top bits. Not in the
			// guide, taken from a full-screen picture whose map steps by a tile's 256 words
			uint32_t const from = graphics + (tile | (uint32_t) e << 16) + inTile * tileW;
			for (unsigned i = 0; i < tileW; i++) {
				unsigned const to = (unsigned) (x + (int) i) & (wide - 1);
				if (to < m->width) {
					uint16_t const rgb = graphicsWord(pen, from + i);
					pen->line[to] = (uint16_t) ((rgb >> 1 & 0x7FE0) | (rgb & 0x1F));
				}
			}
			continue;
		}
		if (direct) {
			// Direct addressing: the attribute byte is the tile number's top bits
			tile |= (uint32_t) e << 16;
		} else if (!(ctrl & 2)) {
			a = (a & ~0x0F0Cu) | (e >> 2 & 0x0C) | (e << 8 & 0x0F00);
			blend = e & 0x40;
		}
		unsigned const row = (a & 8) ? tileH - 1 - inTile : inTile;
		strip(pen, x, tileW, graphics + wordsPerTile * tile + wordsPerRow * row, bpp, a & 4,
		      upper | (((a & 0x0F00) >> 4) >> bpp << bpp), blend, blendLevel(s), wide - 1);
	}
}

static int signed10(unsigned v) {
	v &= 0x3FF;
	return v >= 0x200 ? (int) v - 0x400 : (int) v;
}

// A 2.5D sprite's four corners, clockwise from its picture's top left. The low ten bits of its second word and
// of the second bank's last three are their X; Y has the first's in the third word, and the other three share
// out the spare top bits of all five
static void quadCorners(const uint16_t* sp, const uint16_t* extra, int x[4], int y[4]) {
	unsigned const top[5] = { sp[1] >> 10, sp[2] >> 10, extra[1] >> 10, extra[2] >> 10, extra[3] >> 10 };
	x[0] = signed10(sp[1]);
	y[0] = signed10(sp[2]);
	y[1] = signed10(top[0] | (top[3] & 15) << 6);
	y[2] = signed10(top[1] | (top[3] >> 4) << 6 | (top[4] >> 4) << 8);
	y[3] = signed10(top[2] | (top[4] & 15) << 6);
	for (unsigned i = 1; i < 4; i++) {
		x[i] = signed10(extra[i]);
	}
}

// One pixel of a sprite's picture at from, u across and v down, onto x of the line
static void pixel(struct Pen* pen, unsigned x, uint32_t from, unsigned u, unsigned v, unsigned w, unsigned bpp,
                  unsigned base, bool blend, unsigned level) {
	struct Gpl* const m = pen->m;
	unsigned const bit = u * bpp;
	uint32_t const a = from + v * (bpp * w / 16) + bit / 16;
	uint16_t const one = graphicsWord(pen, a), two = (bit & 15) + bpp > 16 ? graphicsWord(pen, a + 1) : 0;
	uint32_t const bits = (uint32_t) (uint16_t) (one << 8 | one >> 8) << 16 | (uint16_t) (two << 8 | two >> 8);
	uint16_t const rgb = colour(&m->s, base + (bits >> (32 - bpp - (bit & 15)) & ((1u << bpp) - 1)));
	if (!(rgb & 0x8000)) {
		uint16_t* const to = &pen->line[x];
		*to = blend && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
	}
}

// A layer's cosine or sine over its zoom, in 1024ths; with bit 12 it is written in 16ths
static int turnOf(uint16_t v) {
	int const low = (int) ((v & 0xFFF) ^ 0x800) - 0x800;
	return (v & 0x1000) ? low * 64 : low;
}

// One line of a layer turned and zoomed about the screen's point in its second pair of scroll registers, which
// shows the layer's point in the first pair. Layer 2 can have a turn for each line, layer 3 has one.
static void turnedLayer(struct Pen* pen, unsigned line, unsigned layer, uint32_t graphics, unsigned upper, unsigned wide, unsigned high) {
	struct Gpl* const m = pen->m;
	struct GplState const* const s = &m->s;
	uint16_t const* const r = &s->video[layerRegs[layer]];
	uint16_t const* const sc = &s->video[layerScroll[layer]];
	uint16_t const* const turn = layer == 3 ? &s->video[0x28] : &s->turns[(r[3] & 0x40) ? line * 2 & 0x1FF : 0];
	unsigned const attr = r[2], ctrl = r[3], bpp = ((attr & 3) + 1) * 2;
	unsigned const tileW = 8u << (attr >> 4 & 3), tileH = 8u << (attr >> 6 & 3), across = wide / tileW;
	bool const direct = s->video[V_PPU] & 4;
	unsigned const wordsPerTile = direct ? 8 : bpp * tileW / 16 * tileH;
	int const c = turnOf(turn[0]), n = turnOf(turn[1]);
	int const dy = (int) line - signed10(sc[3]);
	int u = sc[0] * 1024 + n * dy - c * signed10(sc[2]), v = sc[1] * 1024 + c * dy + n * signed10(sc[2]);
	unsigned last = ~0u, a = 0, blend = 0;
	uint32_t tile = 0;
	for (unsigned x = 0; x < m->width; x++, u += c, v -= n) {
		if (ctrl & 1) {
			int const bx = u >> 10, by = v >> 10;
			if (bx < 0 || by < 0 || bx >= (int) wide || by >= (int) high) {
				continue;
			}
			if (!(ctrl & 0x80)) {
				pixel(pen, x, graphics, (unsigned) bx, (unsigned) by, wide, bpp, upper | (((attr & 0x0F00) >> 4) >> bpp << bpp), false, 0);
			} else {
				uint16_t const rgb = graphicsWord(pen, graphics + (unsigned) by * wide + (unsigned) bx);
				if (!(rgb & 0x8000)) {
					pen->line[x] = rgb;
				}
			}
			continue;
		}
		unsigned const px = (unsigned) (u >> 10) & (wide - 1), py = (unsigned) (v >> 10) & (high - 1);
		unsigned const at = px / tileW + across * (py / tileH);
		if (at != last) {
			last = at;
			tile = mapWord(pen, layer, false, (ctrl & 4) ? 0 : at);
			uint16_t e = mapWord(pen, layer, true, (ctrl & 4) ? 0 : at / 2);
			e = (at & 1) ? e >> 8 : e & 0xFF;
			a = attr;
			blend = ctrl & 0x100;
			if (direct || (ctrl & 0x80)) {
				tile |= (uint32_t) e << 16;
			} else if (!(ctrl & 2)) {
				a = (a & ~0x0F0Cu) | (e >> 2 & 0x0C) | (e << 8 & 0x0F00);
				blend = e & 0x40;
			}
		}
		if (!(tile & 0xFFFF) && (s->video[V_PPU] & 2)) {
			continue;
		}
		unsigned const inX = px % tileW, inY = py % tileH;
		if (ctrl & 0x80) {   // 16-bit colours by address, as in drawLayer, but five bits each and bit 15 for none
			uint16_t const rgb = graphicsWord(pen, graphics + tile + inY * tileW + inX);
			if (!(rgb & 0x8000)) pen->line[x] = rgb;
			continue;
		}
		pixel(pen, x, graphics + wordsPerTile * tile, (a & 4) ? tileW - 1 - inX : inX, (a & 8) ? tileH - 1 - inY : inY,
		      tileW, bpp, upper | (((a & 0x0F00) >> 4) >> bpp << bpp), blend, blendLevel(s));
	}
}

// Vertical compression: screen lines from the start line on step through the page's. False above the start.
static bool squeezed(const struct GplState* s, unsigned* line) {
	int const step = (int8_t) (s->video[0x1E] & 0xFF);
	int inc = s->video[0x1C] << 4, count = 0, now = 0;
	if (*line < s->video[0x1D]) {
		return false;
	}
	for (unsigned i = s->video[0x1D]; i < *line; i++) {
		for (count += inc; count >= 0x200; count -= 0x200) {
			now++;
			inc += step;
		}
	}
	*line = (unsigned) now;
	return now >= 0 && now < 256;
}

// A line map whose table has each line's address from the base. With control bit 5 the row zoom memory has each line's
// width, 128 for the picture's own, about the middle of the screen. At 640 by 480 each line is two down (only the
// table's even entries count), and a zoomed one's dots are two across
static void zoomedLine(struct Pen* pen, unsigned line, unsigned layer, uint32_t graphics, unsigned upper) {
	struct Gpl* const m = pen->m;
	struct GplState const* const s = &m->s;
	uint16_t const* const r = &s->video[layerRegs[layer]];
	uint16_t const* const sc = &s->video[layerScroll[layer]];
	unsigned const attr = r[2], ctrl = r[3], bpp = ((attr & 3) + 1) * 2, twice = s->video[V_PPU] >> 4 & 1;
	unsigned const y = line >> twice & 0xFF, wide = (attr & 0x8000) ? 1024 : 512;
	unsigned shown = line >> twice;
	if ((ctrl & 0x40) && !squeezed(s, &shown)) {
		return;
	}
	unsigned const row = ((shown + sc[1]) & 0xFF) << twice;
	uint16_t const e = mapWord(pen, layer, true, row / 2);
	uint32_t const from = graphics + (mapWord(pen, layer, false, row) | (uint32_t) ((row & 1) ? e >> 8 : e & 0xFF) << 16);
	// The rows' scrolls and zooms come from the second bank with the squeeze on
	uint16_t const* const scrolls = (ctrl & 0x40) ? s->turns : s->rowScroll;
	uint16_t const* const zooms = (ctrl & 0x40) ? &s->turns[0x100] : s->rowZoom;
	// Only a zoomed line has its dots doubled at 640 across
	unsigned const zoom = (ctrl & 0x20) && (zooms[y] & 0xFF) ? zooms[y] & 0xFF : 128, dot = (ctrl & 0x20) ? twice : 0;
	unsigned const half = (m->width >> dot) / 2;
	int const middle = (int) (sc[0] + ((ctrl & 0x10) ? scrolls[y] : 0) + half);
	for (unsigned x = 0; x < m->width; x++) {
		unsigned const at = (unsigned) (middle + ((int) (x >> dot) - (int) half) * 128 / (int) zoom) & (wide - 1);
		if (!(ctrl & 0x80)) {
			pixel(pen, x, from, at, 0, wide, bpp, upper | (((attr & 0x0F00) >> 4) >> bpp << bpp), false, 0);
		} else {
			uint16_t const rgb = graphicsWord(pen, from + at);
			if (!(rgb & 0x8000)) {
				pen->line[x] = rgb;
			}
		}
	}
}

// One line of a sprite stretched over its corners: where the line meets the edges, and the picture between them
static void quadLine(struct Pen* pen, int line, const int x[4], const int y[4], unsigned w, unsigned h, uint32_t from,
                     unsigned bpp, unsigned base, bool blend, unsigned level) {
	struct Gpl* const m = pen->m;
	int const cornerU[4] = { 0, (int) w - 1, (int) w - 1, 0 }, cornerV[4] = { 0, 0, (int) h - 1, (int) h - 1 };
	int at[2] = { 0 }, u[2] = { 0 }, v[2] = { 0 }; // the leftmost and rightmost crossings, u and v in 16.16
	bool any = false;
	for (unsigned i = 0; i < 4; i++) {
		unsigned const j = (i + 1) & 3;
		int const dy = y[j] - y[i];
		if (!dy || line < (dy > 0 ? y[i] : y[j]) || line > (dy > 0 ? y[j] : y[i])) {
			continue;
		}
		int const part = (int) ((int64_t) (line - y[i]) * 65536 / dy);
		int const cx = x[i] + (int) (((int64_t) (x[j] - x[i]) * part + 0x8000) >> 16);
		int const cu = cornerU[i] * 65536 + (cornerU[j] - cornerU[i]) * part;
		int const cv = cornerV[i] * 65536 + (cornerV[j] - cornerV[i]) * part;
		for (unsigned side = 0; side < 2; side++) {
			if (!any || (side ? cx > at[1] : cx < at[0])) {
				at[side] = cx;
				u[side] = cu;
				v[side] = cv;
			}
		}
		any = true;
	}
	if (!any) {
		return;
	}
	int const wide = at[1] - at[0];
	for (int px = at[0] < 0 ? 0 : at[0]; px <= at[1] && px < (int) m->width; px++) {
		int const part = wide ? (int) ((int64_t) (px - at[0]) * 65536 / wide) : 0;
		unsigned const pu = (unsigned) (u[0] + (int) ((int64_t) (u[1] - u[0]) * part >> 16) + 0x8000) >> 16;
		unsigned const pv = (unsigned) (v[0] + (int) ((int64_t) (v[1] - v[0]) * part >> 16) + 0x8000) >> 16;
		pixel(pen, (unsigned) px, from, pu, pv, w, bpp, base, blend, level);
	}
}

// A 64th of a turn's sine, 4096 to 1
static int sine(unsigned angle) {
	static const uint16_t quarter[17] = {
		0, 401, 799, 1189, 1567, 1931, 2276, 2598, 2896, 3166, 3406, 3612, 3784, 3920, 4017, 4076, 4096,
	};
	unsigned const i = angle & 31, a = quarter[i > 16 ? 32 - i : i];
	return (angle & 32) ? -(int) a : (int) a;
}

// One line of a sprite turned clockwise by angle 64ths of a turn and zoomed, about its centre at x, y. The zoom
// is in 32nds up to 32 and in quarters from 1.25 on above it, 0 the same as 32 (both as a game's own sprite code
// works them out).
static void turnedLine(struct Pen* pen, int line, int x, int y, unsigned angle, unsigned zoom, unsigned flip,
                       unsigned w, unsigned h, uint32_t from, unsigned bpp, unsigned base, bool blend, unsigned level) {
	struct Gpl* const m = pen->m;
	int const scale = zoom > 32 ? ((int) zoom - 28) * 8 : zoom ? (int) zoom : 32; // in 32nds
	int const reach = (int) (w + h) * scale / 64 + 1, dy = 2 * (line - y) + 1;
	int const s = sine(angle), c = sine(angle + 16);
	if (line < y - reach || line > y + reach) {
		return;
	}
	for (int px = x - reach < 0 ? 0 : x - reach; px <= x + reach && px < (int) m->width; px++) {
		int const dx = 2 * (px - x) + 1;
		// From the pixel's middle, in half pixels, back to the picture: half of 4096 * 32 / scale
		int const u = (dx * c + dy * s) * 16 / scale + (int) w * 2048, v = (dy * c - dx * s) * 16 / scale + (int) h * 2048;
		if (u < 0 || v < 0 || u >= (int) w * 4096 || v >= (int) h * 4096) {
			continue;
		}
		unsigned const pu = (unsigned) u / 4096, pv = (unsigned) v / 4096;
		pixel(pen, (unsigned) px, from, (flip & 4) ? w - 1 - pu : pu, (flip & 8) ? h - 1 - pv : pv, w, bpp, base, blend, level);
	}
}

// The sprites in use at each depth, in order, with the first line and height of those that are upright and whole.
// It holds for as long as the registers do: a line, or all of a picture drawn at once
struct SpriteList {
	unsigned count[4];
	struct SpriteEntry {
		uint16_t n, y, h; // h 0 for one drawSprites has to work out
	} of[4][256];
};

static void listSprites(const struct Gpl* m, struct SpriteList* list) {
	struct GplState const* const s = &m->s;
	uint16_t const ctrl = s->video[V_SPRITE_CTRL];
	memset(list->count, 0, sizeof list->count);
	if (!(ctrl & 1)) {
		return;
	}
	unsigned const count = (ctrl >> 8) ? ctrl >> 8 : 256;
	int const middle = (s->video[V_PPU] & 0x10) ? 256 : 128;
	bool const upright = !(ctrl & 0xC0) && !(s->video[V_PPU] & 0x200);
	for (unsigned n = 0; n < count; n++) {
		uint16_t const* const sp = &s->sprites[4 * n];
		if (!sp[0]) {
			continue;
		}
		unsigned const depth = sp[3] >> 12 & 3, h = 8u << (sp[3] >> 6 & 3);
		int const y = (ctrl & 2) ? signed10(sp[2]) : middle - signed10(sp[2]) - (int) h / 2;
		list->of[depth][list->count[depth]++] = (struct SpriteEntry) { (uint16_t) n, (uint16_t) y, (uint16_t) (upright ? h : 0) };
	}
}

static void drawSprites(struct Pen* pen, unsigned line, unsigned depth, const struct SpriteList* list) {
	struct Gpl* const m = pen->m;
	struct GplState* const s = &m->s;
	uint16_t const ctrl = s->video[V_SPRITE_CTRL];
	if (!list->count[depth]) {
		return;
	}
	uint32_t const graphics = graphicsBase(s, 0x22, 0x2D);
	// Positions wrap at 512, or 1024 in the 640 by 480 mode, which centres them on (320, 256) (MAME's lead)
	bool const vga = s->video[V_PPU] & 0x10;
	unsigned const wrap = vga ? 0x3FF : 0x1FF;
	for (unsigned k = 0; k < list->count[depth]; k++) {
		struct SpriteEntry const* const entry = &list->of[depth][k];
		if (entry->h && ((line - entry->y) & wrap) >= entry->h) {
			continue;
		}
		unsigned const n = entry->n;
		uint16_t const* const sp = &s->sprites[4 * n];
		unsigned const attr = sp[3];
		uint32_t tile = sp[0];
		unsigned const w = 8u << (attr >> 4 & 3), h = 8u << (attr >> 6 & 3);
		int x = signed10(sp[1]), y = signed10(sp[2]);
		// Bit 4 of the palette control goes with sprites whose second-bank words are all filled in. Most games
		// without it leave the corners at zero, or never write them, in the 2.5D mode too; nine sets fill them in,
		// and one of those sets both flip bits on its flat sprites, whose corners are leftovers
		bool const quad = s->video[V_PPU] & 0x200, full = s->video[V_PAL_CTRL] & 0x10;
		uint16_t const* const corner = &s->sprites[0x400 + 4 * (n & 0xFF)];
		bool const corners = quad && (full || ((attr & 0x0C) != 0x0C && (corner[1] | corner[2] | corner[3])));
		int cornerX[4], cornerY[4];
		if (corners) {
			quadCorners(sp, &s->sprites[0x400 + 4 * n], cornerX, cornerY);
			if (!(ctrl & 2)) {
				for (unsigned i = 0; i < 4; i++) {
					cornerX[i] += (int) m->width / 2;
					cornerY[i] = (vga ? 255 : 127) - cornerY[i];
				}
			}
			x = cornerX[0];
			y = cornerY[0];
		} else if (!(ctrl & 2)) {
			// From the centre of the screen, Y up
			x = (int) m->width / 2 + x - (int) w / 2;
			y = (vga ? 256 : 128) - y - (int) h / 2;
		}
		int const right = x + (int) w - 1, bottom = y + (int) h - 1;
		bool const stretched = corners && (cornerX[1] != right || cornerX[2] != right || cornerX[3] != x ||
		                                cornerY[1] != y || cornerY[2] != bottom || cornerY[3] != bottom);
		unsigned const row = (line - (unsigned) y) & wrap;
		// The top bits of X and Y are the sprite's angle and zoom, where the control register turns those on
		unsigned const angle = (ctrl & 0x40) && !quad ? sp[1] >> 10 : 0, zoom = (ctrl & 0x80) && !quad ? sp[2] >> 10 : 0;
		bool const turned = angle || (zoom && zoom != 32);
		if (!stretched && !turned && row >= h) {
			continue;
		}
		unsigned const bpp = ((attr & 3) + 1) * 2, wordsPerRow = bpp * w / 16;
		unsigned wordsPerTile = wordsPerRow * h;
		// The second bank's word for each sprite: its blend level in bits 13-8 (of 63), and its tile number's
		// top bits, used with direct addressing
		// In the 2.5D mode (SPR25D in P_PPU_Ctrl) each sprite has four words there instead, the first this
		// one and the rest for its corners, and can't be flipped
		uint16_t const extra = s->sprites[0x400 + (quad ? 4 * n : n)];
		unsigned const level = ((extra >> 8 & 0x3F) + 1) / 2;
		if (ctrl & 0x10) {
			tile |= (uint32_t) (extra & (full ? 0x7F : 0xFF)) << 16;
			wordsPerTile = 8;
		}
		unsigned base = (attr & 0x0F00) >> 4;
		// Then bit 7 of that word is the sprite's own bit for the second 256 colours
		if (full ? extra & 0x80 : (s->video[V_PAL_CTRL] & 1) && !(m->board->flags & PLUG_BOARD_SPRITES_LOW)) {
			base |= 0x100;
		}
		if (attr & 0x8000) {
			base |= 0x200;
		}
		base = base >> bpp << bpp;
		if (stretched) {
			quadLine(pen, (int) line, cornerX, cornerY, w, h, graphics + wordsPerTile * tile, bpp, base, attr & 0x4000, level);
			continue;
		}
		if (turned) {
			turnedLine(pen, (int) line, x + (int) w / 2, y + (int) h / 2, angle, zoom, attr, w, h,
			           graphics + wordsPerTile * tile, bpp, base, attr & 0x4000, level);
			continue;
		}
		unsigned const r = (!quad && (attr & 8)) ? h - 1 - row : row;
		strip(pen, (int) ((unsigned) x & wrap), w, graphics + wordsPerTile * tile + wordsPerRow * r, bpp,
		      !quad && (attr & 4), base, attr & 0x4000, level, wrap);
	}
}

static uint32_t rgb888(const struct GplState* s, uint16_t c) {
	int ch[3];
	for (int i = 0; i < 3; i++) {
		unsigned const v = c >> (10 - 5 * i) & 31;
		ch[i] = (int) (v << 3 | v >> 2);
	}
	unsigned const sat = s->video[V_SATURATION] & 0xFF;
	if (sat != 0x20 && sat) {
		int const luma = (ch[0] * 299 + ch[1] * 587 + ch[2] * 114) / 1000;
		for (int i = 0; i < 3; i++) {
			int v = luma + (ch[i] - luma) * (255 - (int) sat) / 223;
			ch[i] = v < 0 ? 0 : v > 255 ? 255 : v;
		}
	}
	unsigned const fade = s->video[V_FADE] & 0xFF;
	for (int i = 0; i < 3; i++) {
		ch[i] = ch[i] > (int) fade ? ch[i] - (int) fade : 0;
	}
	return (uint32_t) ch[0] << 16 | (uint32_t) ch[1] << 8 | (uint32_t) ch[2];
}

// A line's colours as shown. Without the saturation control each channel only has 32 values to work out
static void showColours(struct Gpl* m, uint32_t* to, const uint16_t* from) {
	unsigned const sat = m->s.video[V_SATURATION] & 0xFF;
	if (sat != 0x20 && sat) {
		// Kept from line to line, once two in a row have the same settings
		uint32_t const now = 1u << 16 | sat << 8 | (m->s.video[V_FADE] & 0xFF);
		if (now != m->shownFor) {
			m->shownFor = now;
			m->shownClear = false;
			for (unsigned x = 0; x < m->width; x++) {
				to[x] = rgb888(&m->s, from[x]);
			}
			return;
		}
		if (!m->shownClear) {
			memset(m->shown, 0, sizeof m->shown);
			m->shownClear = true;
		}
		for (unsigned x = 0; x < m->width; x++) {
			uint32_t* const at = &m->shown[from[x] & 0x7FFF];
			if (!*at) {
				*at = 1u << 24 | rgb888(&m->s, from[x]);
			}
			to[x] = *at & 0xFFFFFF;
		}
		return;
	}
	unsigned const fade = m->s.video[V_FADE] & 0xFF;
	for (unsigned x = 0; x < m->width; x++) {
		uint32_t const c = from[x], r = c >> 10 & 31, g = c >> 5 & 31, b = c & 31;
		uint32_t const r8 = r << 3 | r >> 2, g8 = g << 3 | g >> 2, b8 = b << 3 | b >> 2;
		to[x] = (r8 > fade ? r8 - fade : 0) << 16 | (g8 > fade ? g8 - fade : 0) << 8 | (b8 > fade ? b8 - fade : 0);
	}
}

static void composeLine(struct Pen* pen, unsigned line, const struct SpriteList* sprites) {
	struct Gpl* const m = pen->m;
	for (unsigned x = 0; x < m->width; x++) {
		pen->line[x] = 0;
	}
	for (unsigned depth = 0; depth < 4; depth++) {
		for (unsigned layer = 0; layer < 4; layer++) {
			drawLayer(pen, line, depth, layer);
		}
		drawSprites(pen, line, depth, sprites);
	}
}

// A frame buffer's address, from a low and high register
static uint32_t frameBuffer(const struct GplState* s, unsigned low) {
	return ((uint32_t) s->video[low + 1] << 16 | s->video[low]) & 0x7FFFFFF;
}

void gplDrawLine(struct Gpl* m, unsigned line) {
	uint32_t* const to = &m->picture[line * m->width];
	struct Pen pen = { .m = m, .line = m->lineBuffer };
	if ((m->s.video[V_PPU] & 0x80)) {
		// The TV shows the frame buffer at FBI
		uint32_t const from = frameBuffer(&m->s, V_FBI) + line * m->width;
		uint16_t const* words = gplRamRun(m, from, m->width);
		if (!words) {
			for (unsigned x = 0; x < m->width; x++) {
				m->lineBuffer[x] = graphicsWord(&pen, from + x);
			}
			words = m->lineBuffer;
		}
		showColours(m, to, words);
		return;
	}
	struct SpriteList sprites;
	listSprites(m, &sprites);
	composeLine(&pen, line, &sprites);
	showColours(m, to, m->lineBuffer);
}

// A picture for the frame buffer shared out among the threads, so many lines to a part
enum { PART_LINES = 16, ALONE_FOR = 60 };

struct Sharing {
	struct Gpl* m;
	struct SpriteList sprites;
	uint16_t const *into, *intoEnd;
	unsigned height;
	atomic_bool unsure;
};

static void drawPart(void* with, unsigned part) {
	struct Sharing* const w = with;
	struct Gpl* const m = w->m;
	struct Pen pen = { .m = m, .apart = true, .into = w->into, .intoEnd = w->intoEnd };
	for (unsigned line = part * PART_LINES; line < (part + 1) * PART_LINES && line < w->height; line++) {
		if (atomic_load_explicit(&w->unsure, memory_order_relaxed)) {
			return;
		}
		pen.line = &m->apart[line * m->width];
		composeLine(&pen, line, &w->sprites);
		if (pen.unsure) {
			atomic_store_explicit(&w->unsure, true, memory_order_relaxed);
		}
	}
}

// Whether the picture could be drawn that way. If not, nothing has changed
static bool drawShared(struct Gpl* m, uint32_t to, unsigned height) {
	uint32_t const words = m->width * height;
	uint16_t const* const into = gplRamRun(m, to, words);
	if (!into || !gplHelpers) {
		return false;
	}
	if (m->alone) { // the last one couldn't, so the next few won't try
		m->alone--;
		return false;
	}
	if (!m->teamTried) {
		m->teamTried = true;
		m->apart = malloc(GPL_MAX_WIDTH * 480 * sizeof *m->apart);
		m->team = m->apart ? teamNew(gplHelpers) : NULL;
	}
	if (!m->team) {
		return false;
	}
	struct Sharing w = { .m = m, .into = into, .intoEnd = into + words, .height = height };
	atomic_init(&w.unsure, false);
	listSprites(m, &w.sprites);
	teamRun(m->team, drawPart, &w, (height + PART_LINES - 1) / PART_LINES);
	if (atomic_load(&w.unsure)) {
		m->alone = ALONE_FOR;
		return false;
	}
	gplGraphicsLine(m, to, m->apart, words);
	return true;
}

// FB_PPU_GO: the layers and sprites drawn into the frame buffer at FBO, here all at once
void gplDrawFrameBuffer(struct Gpl* m, unsigned width, unsigned height) {
	unsigned const shown = m->width;
	m->width = width;
	uint32_t const to = frameBuffer(&m->s, V_FBO);
	if (!drawShared(m, to, height)) {
		struct Pen pen = { .m = m, .line = m->lineBuffer };
		struct SpriteList sprites;
		listSprites(m, &sprites);
		for (unsigned line = 0; line < height; line++) {
			composeLine(&pen, line, &sprites);
			gplGraphicsLine(m, to + line * width, m->lineBuffer, width);
		}
	}
	m->width = shown;
}
