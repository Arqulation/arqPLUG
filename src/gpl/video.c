/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gpl.h"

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

// A word of graphics: below the chip-select space from the CPU's map, above it from the space itself
static uint16_t graphicsWord(struct Gpl* m, uint32_t a) {
	a &= 0x7FFFFFF;
	return a < 0x20000 ? gplBusRead(m, a) : gplCsRead(m, a - 0x20000);
}

// Where a layer's or the sprites' graphics start: the low word times 64, or with FREE set in P_PPU_Ctrl a
// 27-bit address from both words
static uint32_t graphicsBase(const struct GplState* s, unsigned low, unsigned high) {
	if (s->video[V_PPU] & 0x40) {
		return (uint32_t) (s->video[high] & 0x7FF) << 16 | s->video[low];
	}
	return (uint32_t) s->video[low] * 0x40;
}

static uint16_t rgbMix(uint16_t under, uint16_t over, unsigned level) {
	uint16_t r = 0;
	for (unsigned shift = 0; shift < 15; shift += 5) {
		unsigned const a = under >> shift & 31, b = over >> shift & 31;
		r |= (uint16_t) ((((32 - level) * a + level * b) >> 5) << shift);
	}
	return r;
}

// A row of a tile or sprite: w pixels of bpp bits from the word at addr on, high byte first, top bit
// first, onto the line from x on (wrapping at wrap), through the palette from base
static void strip(struct Gpl* m, int x, unsigned w, uint32_t addr, unsigned bpp, bool flipX, unsigned base,
                  bool blend, unsigned level, unsigned wrap) {
	uint32_t bits = 0;
	unsigned have = 0;
	for (unsigned i = 0; i < w; i++) {
		if (have < bpp) {
			uint16_t const v = graphicsWord(m, addr++);
			bits = bits << 16 | (uint16_t) (v << 8 | v >> 8);
			have += 16;
		}
		have -= bpp;
		unsigned const pixel = bits >> have & ((1u << bpp) - 1);
		unsigned const at = (unsigned) (x + (int) (flipX ? w - 1 - i : i)) & wrap;
		if (at >= m->width) {
			continue;
		}
		uint16_t const rgb = m->s.palette[(base + pixel) & 0x3FF];
		if (rgb & 0x8000) {
			continue;
		}
		uint16_t* const to = &m->lineBuffer[at];
		*to = blend && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
	}
}

static unsigned blendLevel(const struct GplState* s) {
	static const uint8_t levels[4] = { 8, 16, 24, 32 };
	return levels[s->video[V_BLEND] & 3];
}

// A layer at one depth on one line
static void drawLayer(struct Gpl* m, unsigned line, unsigned depth, unsigned layer) {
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
		// with bit 7 the line is 16-bit colours, bit 15 clear (MAME's lead)
		unsigned const row = (line + sc[1]) & 0xFF;
		uint16_t high = gplBusRead(m, (uint16_t) (r[5] + row / 2));
		high = (row & 1) ? high >> 8 : high & 0xFF;
		uint32_t const from = graphics + (gplBusRead(m, (uint16_t) (r[4] + row)) | (uint32_t) high << 16);
		if (ctrl & 0x80) {
			for (unsigned x = 0; x < m->width; x++) {
				uint16_t const rgb = graphicsWord(m, from + x);
				if (!(rgb & 0x8000)) {
					m->lineBuffer[x] = rgb;
				}
			}
			return;
		}
		strip(m, 0, m->width, from, bpp, false, upper | (((attr & 0x0F00) >> 4) >> bpp << bpp), false, 0, 0x3FF);
		return;
	}
	unsigned const wide = (attr & 0x8000) ? 1024 : 512, high = ((attr & 0x8000) ? 512u : 256u) << (attr >> 14 & 1);
	unsigned const tileW = 8u << (attr >> 4 & 3), tileH = 8u << (attr >> 6 & 3);
	unsigned const across = wide / tileW, wordsPerRow = bpp * tileW / 16;
	bool const direct = s->video[V_PPU] & 4;
	unsigned const wordsPerTile = direct ? 8 : wordsPerRow * tileH;
	unsigned const y = (line + sc[1]) & (high - 1), tileRow = y / tileH, inTile = y % tileH;
	int xscroll = sc[0];
	if (ctrl & 0x10) {
		xscroll += (int16_t) s->rowScroll[line & 0xFF];
	}
	int const first = xscroll >> (3 + (attr >> 4 & 3));
	for (unsigned col = 0; col <= m->width / tileW; col++) {
		unsigned const tx = (unsigned) (col + (unsigned) first) & (across - 1);
		unsigned const at = tx + across * tileRow;
		uint32_t tile = gplBusRead(m, (uint16_t) ((ctrl & 4) ? r[4] : r[4] + at));
		if (!tile && (s->video[V_PPU] & 2)) {
			continue;
		}
		unsigned a = attr, blend = ctrl & 0x100;
		uint16_t e = gplBusRead(m, (uint16_t) ((ctrl & 4) ? r[5] : r[5] + at / 2));
		e = (tx & 1) ? e >> 8 : e & 0xFF;
		int const x = (int) (col * tileW) - (xscroll & (int) (tileW - 1));
		if (ctrl & 0x80) {
			// RGB565, all of it solid: the map has each tile's address, the attribute byte its top bits. Not in the
			// guide, taken from a full-screen picture whose map steps by a tile's 256 words
			uint32_t const from = graphics + (tile | (uint32_t) e << 16) + inTile * tileW;
			for (unsigned i = 0; i < tileW; i++) {
				unsigned const to = (unsigned) (x + (int) i) & (wide - 1);
				if (to < m->width) {
					uint16_t const rgb = graphicsWord(m, from + i);
					m->lineBuffer[to] = (uint16_t) ((rgb >> 1 & 0x7FE0) | (rgb & 0x1F));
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
		strip(m, x, tileW, graphics + wordsPerTile * tile + wordsPerRow * row, bpp, a & 4,
		      upper | (((a & 0x0F00) >> 4) >> bpp << bpp), blend, blendLevel(s), wide - 1);
	}
}

static void drawSprites(struct Gpl* m, unsigned line, unsigned depth) {
	struct GplState* const s = &m->s;
	uint16_t const ctrl = s->video[V_SPRITE_CTRL];
	if (!(ctrl & 1)) {
		return;
	}
	uint32_t const graphics = graphicsBase(s, 0x22, 0x2D);
	unsigned const count = (ctrl >> 8) ? ctrl >> 8 : 256;
	// Positions wrap at 512, or 1024 in the 640 by 480 mode, which centres them on (320, 256) (MAME's lead)
	bool const vga = s->video[V_PPU] & 0x10;
	unsigned const wrap = vga ? 0x3FF : 0x1FF;
	for (unsigned n = 0; n < count; n++) {
		uint16_t const* const sp = &s->sprites[4 * n];
		unsigned const attr = sp[3];
		uint32_t tile = sp[0];
		if (!tile || (attr >> 12 & 3) != depth) {
			continue;
		}
		unsigned const w = 8u << (attr >> 4 & 3), h = 8u << (attr >> 6 & 3);
		int x = sp[1] & 0x3FF, y = sp[2] & 0x3FF;
		x = x >= 0x200 ? x - 0x400 : x;
		y = y >= 0x200 ? y - 0x400 : y;
		if (!(ctrl & 2)) {
			// From the centre of the screen, Y up
			x = (int) m->width / 2 + x - (int) w / 2;
			y = (vga ? 256 : 128) - y - (int) h / 2;
		}
		unsigned const row = (line - (unsigned) y) & wrap;
		if (row >= h) {
			continue;
		}
		unsigned const bpp = ((attr & 3) + 1) * 2, wordsPerRow = bpp * w / 16;
		unsigned wordsPerTile = wordsPerRow * h;
		// The second bank's word for each sprite: its blend level in bits 13-8 (of 63), and its tile number's
		// top bits, used with direct addressing
		// In the 2.5D mode (SPR25D in P_PPU_Ctrl) each sprite has four words there instead, the first this
		// one, and can't be flipped; the other three, its corners, aren't used here (as in MAME)
		bool const quad = s->video[V_PPU] & 0x200;
		uint16_t const extra = s->sprites[0x400 + (quad ? 4 * n : n)];
		unsigned const level = ((extra >> 8 & 0x3F) + 1) / 2;
		if (ctrl & 0x10) {
			tile |= (uint32_t) (extra & 0xFF) << 16;
			wordsPerTile = 8;
		}
		unsigned base = (attr & 0x0F00) >> 4;
		if ((s->video[V_PAL_CTRL] & 1) && !(m->board->flags & PLUG_BOARD_SPRITES_LOW)) {
			base |= 0x100;
		}
		if (attr & 0x8000) {
			base |= 0x200;
		}
		base = base >> bpp << bpp;
		unsigned const r = (!quad && (attr & 8)) ? h - 1 - row : row;
		strip(m, (int) ((unsigned) x & wrap), w, graphics + wordsPerTile * tile + wordsPerRow * r, bpp,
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

static void composeLine(struct Gpl* m, unsigned line) {
	for (unsigned x = 0; x < m->width; x++) {
		m->lineBuffer[x] = 0;
	}
	for (unsigned depth = 0; depth < 4; depth++) {
		for (unsigned layer = 0; layer < 4; layer++) {
			drawLayer(m, line, depth, layer);
		}
		drawSprites(m, line, depth);
	}
}

// A frame buffer's address, from a low and high register
static uint32_t frameBuffer(const struct GplState* s, unsigned low) {
	return ((uint32_t) s->video[low + 1] << 16 | s->video[low]) & 0x7FFFFFF;
}

void gplDrawLine(struct Gpl* m, unsigned line) {
	uint32_t* const to = &m->picture[line * m->width];
	if ((m->s.video[V_PPU] & 0x80)) {
		// The TV shows the frame buffer at FBI
		uint32_t const from = frameBuffer(&m->s, V_FBI) + line * m->width;
		for (unsigned x = 0; x < m->width; x++) {
			to[x] = rgb888(&m->s, graphicsWord(m, from + x));
		}
		return;
	}
	composeLine(m, line);
	for (unsigned x = 0; x < m->width; x++) {
		to[x] = rgb888(&m->s, m->lineBuffer[x]);
	}
}

// FB_PPU_GO: the layers and sprites drawn into the frame buffer at FBO, here all at once
void gplDrawFrameBuffer(struct Gpl* m, unsigned width, unsigned height) {
	unsigned const shown = m->width;
	m->width = width;
	uint32_t const to = frameBuffer(&m->s, V_FBO);
	for (unsigned line = 0; line < height; line++) {
		composeLine(m, line);
		for (unsigned x = 0; x < width; x++) {
			gplGraphicsWrite(m, to + line * width + x, m->lineBuffer[x]);
		}
	}
	m->width = shown;
}
