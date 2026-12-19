/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "spg2xx.h"

// The SPG110's video block (docs/notes/spg110.md): registers at 0x2000, and its own memory the program
// fills through DMA or a data port, holding the tile maps, the sprites and the palette.

enum {
	V_PAGE0 = 0x10, V_PAGE1 = 0x16, V_SEGMENT = 0x20, V_TRANSPARENT = 0x50,
	V_DMA_DST = 0x60, V_DMA_DST_SEG = 0x61, V_DMA_LEN = 0x62, V_CONTROL = 0x63, V_DMA_DST_STEP = 0x64,
	V_DMA_DATA = 0x65, V_DMA_SRC = 0x66, V_DMA_SRC_SEG = 0x67, V_DMA_SRC_STEP = 0x68,
	V_POS_V = 0x36, V_POS_H = 0x37,
	// The control register's enables and flags: DMA done, vertical blank, screen position
	C_DMA_ON = 0x01, C_DMA = 0x02, C_BLANK_ON = 0x04, C_BLANK = 0x08, C_POS_ON = 0x10, C_POS = 0x20,
	C_BUSY = 0x0800,
	// Where the video memory's parts sit, in its words
	VRAM_WORDS = 0x1800, SPRITE_TILES = 0x2000, PALETTE = 0x4000,
};

static uint16_t videoRead(const struct SpgState* s, uint32_t w) {
	if (w < VRAM_WORDS) {
		return s->vram[w];
	}
	if (w - SPRITE_TILES < 0x300) {
		return s->sprites[w - SPRITE_TILES];
	}
	if (w - PALETTE < 0x100) {
		return s->palette[w - PALETTE];
	}
	return 0;
}

static void videoWrite(struct SpgState* s, uint32_t w, uint16_t v) {
	if (w < VRAM_WORDS) {
		s->vram[w] = v;
	} else if (w - SPRITE_TILES < 0x300) {
		s->sprites[w - SPRITE_TILES] = v;
	} else if (w - PALETTE < 0x100) {
		s->palette[w - PALETTE] = v;
	}
}

bool spg110Irq(const struct SpgState* s) {
	unsigned const c = s->video[V_CONTROL];
	return (c & C_DMA_ON && c & C_DMA) || (c & C_BLANK_ON && c & C_BLANK) || (c & C_POS_ON && c & C_POS);
}

void spg110Blank(struct SpgState* s, bool on) {
	s->video[V_CONTROL] = (uint16_t) (on ? s->video[V_CONTROL] | C_BLANK : s->video[V_CONTROL] & ~C_BLANK);
}

void spg110Position(struct SpgState* s) {
	s->video[V_CONTROL] |= C_POS;
}

void spg110DmaDone(struct SpgState* s) {
	s->video[V_CONTROL] = (uint16_t) ((s->video[V_CONTROL] | C_DMA) & ~C_BUSY);
}

uint16_t spg110Read(struct Spg2xx* m, unsigned r, unsigned dot) {
	struct SpgState* const s = &m->s;
	switch (r) {
	case V_PAGE0: case V_PAGE0 + 1: case V_PAGE0 + 2: case V_PAGE0 + 3: case V_PAGE0 + 4: case V_PAGE0 + 5:
	case V_PAGE1: case V_PAGE1 + 1: case V_PAGE1 + 2: case V_PAGE1 + 3: case V_PAGE1 + 4: case V_PAGE1 + 5:
	case V_DMA_SRC_STEP:
		return s->video[r];
	case V_POS_H: return (uint16_t) dot;
	case V_DMA_LEN: return 0x1FFF;
	case V_CONTROL: return s->video[r] | 0x0600;
	case V_DMA_DATA: return videoRead(s, s->video[V_DMA_DST]);
	}
	return r >= V_TRANSPARENT && r < V_TRANSPARENT + 16 ? s->video[r] : 0;
}

void spg110Write(struct Spg2xx* m, unsigned r, uint16_t v) {
	struct SpgState* const s = &m->s;
	switch (r) {
	case V_PAGE0: case V_PAGE1: v &= 0x1FF; break;
	case V_PAGE0 + 1: case V_PAGE1 + 1: v &= 0xFF; break;
	case V_POS_V: case V_POS_H: v &= 0x1FF; break;
	case V_CONTROL:
		// Enables take the value; a flag clears where a 1 is written
		s->video[r] = (uint16_t) ((s->video[r] & (C_DMA | C_BLANK | C_POS | C_BUSY) & ~(v & (C_DMA | C_BLANK | C_POS))) |
		                          (v & (C_DMA_ON | C_BLANK_ON | C_POS_ON)));
		return;
	case V_DMA_DATA:
		videoWrite(s, s->video[V_DMA_DST], v);
		return;
	case V_DMA_LEN: {
		// A copy from the CPU's memory into the video memory, done at once and reported 20 µs later
		uint32_t from = (uint32_t) s->video[V_DMA_SRC_SEG] << 16 | s->video[V_DMA_SRC];
		uint32_t to = s->video[V_DMA_DST];
		if ((to & 0xC000) == 0x4000) {
			to &= 0x40FF;
		}
		for (unsigned i = 0; i < (v & 0x1FFFu); i++) {
			videoWrite(s, to, spgBusRead(m, from));
			from += s->video[V_DMA_SRC_STEP];
			to += s->video[V_DMA_DST_STEP];
		}
		s->video[V_DMA_SRC] = (uint16_t) from;
		s->video[V_DMA_DST] = (uint16_t) to;
		s->video[V_DMA_SRC_SEG] = s->video[V_DMA_DST_SEG] = 0;
		s->video[V_CONTROL] = (uint16_t) ((s->video[V_CONTROL] & ~C_DMA) | C_BUSY);
		spgDmaTimer(m, 50000);
		return;
	}
	}
	s->video[r] = v;
}

// A palette entry: brightness (bits 10-15), saturation (7-9) and hue (0-6, 88 steps round). Each hue is a
// direction for the colour signal, and each saturation sets how far each of red, green and blue moves along
// it; fitted to measurements of the chip's output (docs/notes/spg110.md)
static const int16_t hueVector[88][2] = {
	{266, -40}, {255, 22}, {252, 44}, {248, 64}, {241, 85}, {233, 106}, {225, 122}, {223, 150},
	{215, 162}, {204, 175}, {195, 145}, {149, 208}, {132, 234}, {128, 251}, {111, 245}, {99, 250},
	{85, 255}, {70, 260}, {58, 249}, {44, 252}, {32, 241}, {17, 243}, {4, 230}, {-10, 230},
	{-24, 229}, {-38, 227}, {-52, 224}, {-65, 221}, {-79, 217}, {-92, 211}, {-105, 205}, {-117, 199},
	{-129, 191}, {-148, 193}, {-168, 193}, {-183, 179}, {-204, 175}, {-241, 169}, {-279, 158},
	{-265, 94}, {-269, 85}, {-261, 63}, {-265, 47}, {-255, 25}, {-256, 4}, {-256, -16}, {-254, -36},
	{-250, -53}, {-245, -73}, {-252, -94}, {-243, -116}, {-243, -143}, {-229, -164}, {-224, -191},
	{-238, -214}, {-225, -245}, {-188, -274}, {-145, -256}, {-115, -257}, {-88, -241}, {-67, -234},
	{-48, -225}, {-36, -228}, {-28, -229}, {-17, -217}, {-2, -218}, {11, -217}, {27, -216},
	{37, -201}, {51, -198}, {71, -206}, {83, -201}, {97, -195}, {109, -188}, {120, -181}, {139, -184},
	{150, -175}, {167, -176}, {176, -167}, {193, -168}, {203, -156}, {222, -152}, {240, -147},
	{257, -143}, {288, -166}, {283, -120}, {282, -86}, {276, -54},
};

static const int16_t chroma[3][8][4] = {
	{
		{76, -175, 6, 64}, {182, -417, 10, 64}, {300, -679, 12, 64}, {418, -948, 19, 64},
		{539, -1212, 26, 63}, {669, -1476, 43, 63}, {888, -1674, 151, 60}, {1137, -1947, 409, 52},
	},
	{
		{12, 112, -2, 64}, {29, 266, -5, 64}, {45, 432, -7, 64}, {61, 603, -11, 64}, {76, 773, -16, 64},
		{89, 943, -20, 64}, {78, 1095, -5, 63}, {131, 1354, -1, 64},
	},
	{
		{-255, -116, 17, 64}, {-615, -273, 32, 63}, {-1003, -441, 46, 63}, {-1396, -612, 69, 63},
		{-1778, -779, 104, 62}, {-2135, -921, 170, 60}, {-2385, -1001, 314, 56}, {-2544, -1116, 511, 50},
	},
};

static uint32_t hslRgb(uint16_t c) {
	unsigned h = c & 127;
	unsigned const sat = c >> 7 & 7, lum = c >> 10;
	h = h >= 88 ? h - 88 : h;
	uint32_t rgb = 0;
	for (unsigned i = 0; i < 3; i++) {
		const int16_t* const k = chroma[i][sat];
		int const v = (k[2] + (k[0] * hueVector[h][0] + k[1] * hueVector[h][1]) / 256 + (int) lum * k[3] + 8) / 16;
		rgb = rgb << 8 | (uint32_t) (v < 0 ? 0 : v > 255 ? 255 : v);
	}
	return rgb;
}

// One row of a tile or sprite into the line, from the tile data in the CPU's memory: bpp 0-3 for 2, 4, 6 or
// 8 bits a dot, read from each word's top bit down
static void row(struct Spg2xx* m, int x, unsigned w, unsigned h, unsigned tileRow, uint32_t base, unsigned tile,
                unsigned bpp, unsigned palette, bool flipX, uint8_t* line) {
	struct SpgState* const s = &m->s;
	unsigned const bits = (bpp + 1) * 2;
	uint32_t const rowWords = bits * w / 16;
	uint32_t at = base + rowWords * h * tile + rowWords * tileRow;
	unsigned const offset = bpp == 3 ? 0 : palette << 4;
	uint32_t buffer = 0;
	unsigned have = 0;
	for (unsigned i = 0; i < w; i++) {
		if (have < bits) {
			buffer = buffer << 16 | spgBusRead(m, at++ & 0x3FFFFF);
			have += 16;
		}
		have -= bits;
		uint8_t const pen = (uint8_t) (offset + (buffer >> have & ((1u << bits) - 1)));
		int xx = (x + (int) (flipX ? w - 1 - i : i)) & 0x1FF;
		xx = xx >= 0x1C0 ? xx - 0x200 : xx;
		if (xx < 0 || xx >= SPG_WIDTH) {
			continue;
		}
		uint16_t const t = s->video[V_TRANSPARENT + (pen >> 4)];
		if ((t & 0x10) && (pen & 15) == (t & 15)) {
			continue;
		}
		line[xx] = pen;
	}
}

static void drawPage(struct Spg2xx* m, unsigned line, unsigned depth, unsigned page, uint8_t* out) {
	struct SpgState* const s = &m->s;
	const uint16_t* const r = &s->video[page ? V_PAGE1 : V_PAGE0];
	unsigned const attr = r[2], ctrl = r[3];
	if (!(ctrl & 0x0008)) {
		return;
	}
	unsigned const bpp = attr & 3;
	unsigned const w = 8u << (attr >> 4 & 3), h = 8u << (attr >> 6 & 3);
	unsigned const across = 512 / w;
	unsigned const y = (line + r[1]) & 0xFF;
	uint32_t const base = 0x40u * s->video[V_SEGMENT];
	for (unsigned x0 = 0; x0 < across; x0++) {
		unsigned const index = across * (y / h) + x0;
		uint16_t const tile = videoRead(s, (ctrl & 0x0004) ? r[4] : (uint32_t) (r[4] + index));
		if (!tile) {
			continue;
		}
		unsigned palette = attr >> 8 & 15, pri = attr >> 12 & 3;
		bool flipX = attr & 0x0004, flipY = attr & 0x0008;
		if (!(ctrl & 0x0002)) {
			// Each tile's own byte: palette, depth and flips
			uint16_t const both = videoRead(s, r[5] + index / 2);
			unsigned const own = (index & 1) ? both & 0xFF : both >> 8;
			palette = own & 15;
			pri = own >> 4 & 3;
			flipX = own & 0x40;
			flipY = own & 0x80;
		}
		if (pri != depth) {
			continue;
		}
		unsigned const tileRow = flipY ? h - 1 - y % h : y % h;
		row(m, (int) ((w * x0 - r[0]) & 0x1FF), w, h, tileRow, base, tile, bpp, palette, flipX, out);
	}
}

static void drawSprites(struct Spg2xx* m, unsigned line, unsigned depth, uint8_t* out) {
	struct SpgState* const s = &m->s;
	uint32_t const base = 0x40u * s->video[V_SEGMENT];
	for (unsigned n = 0; n < 256; n++) {
		uint16_t const tile = s->sprites[n];
		uint16_t const at = s->sprites[0x100 + n], attr = s->sprites[0x200 + n];
		if (!tile || (attr >> 12 & 3) != depth) {
			continue;
		}
		unsigned const w = 8u << (attr >> 4 & 3), h = 8u << (attr >> 6 & 3);
		// The position's top bits are stored turned around; it gives the sprite's centre
		int x = (at >> 8) + ((attr & 0x4000) ? 0 : 0x100);
		int y = (at & 0xFF) + ((attr & 0x8000) ? 0 : 0x100);
		y = (0x1FF - y - 128 + 1 - (int) h / 2) & 0x1FF;
		x = (x - 128 + 32 - (int) w / 2) & 0x1FF;
		unsigned const tileRow = (line - (unsigned) y) & 0x1FF;
		if (tileRow >= h) {
			continue;
		}
		row(m, x, w, h, (attr & 0x0008) ? h - 1 - tileRow : tileRow, base, tile, attr & 3, attr >> 8 & 15,
		    attr & 0x0004, out);
	}
}

void spg110DrawLine(struct Spg2xx* m, unsigned line) {
	struct SpgState* const s = &m->s;
	uint8_t pens[SPG_WIDTH] = { 0 };
	for (unsigned depth = 0; depth < 4; depth++) {
		drawPage(m, line, depth, 0, pens);
		drawPage(m, line, depth, 1, pens);
		drawSprites(m, line, depth, pens);
	}
	uint32_t colour[256];
	bool made[256] = { false };
	uint32_t* const to = &m->picture[line * SPG_WIDTH];
	for (unsigned x = 0; x < SPG_WIDTH; x++) {
		uint8_t const p = pens[x];
		if (!made[p]) {
			colour[p] = hslRgb(s->palette[p]);
			made[p] = true;
		}
		to[x] = colour[p];
	}
}
