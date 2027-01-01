/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gparm.h"
#include "../plug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The picture unit at D0500000: the GPL16250's (four tile layers, sprites), its registers a 32-bit word
// each, its maps and graphics anywhere in SDRAM by byte address. Its own RAM (four palette banks of
// 512 colours at +0x1000, two to a word; sprites at +0x2000, 16 bytes each; their extra words at
// +0x6000) is filled by its DMA from SDRAM. In frame mode it draws a frame into the buffer at FBO when told to, and the TV
// shows the buffer at FBI (RGB565); in line mode the TV shows what it draws as it goes.

enum {
	P_BLEND = 0xA8, P_FADE = 0xC0, P_PAL_CTRL = 0xE8, P_TV_CTRL = 0xF0, P_SPRITE_CTRL = 0x108, P_TFT_CTRL = 0x140,
	P_FBI = 0x1E0, P_FBO = 0x1E8, P_GO = 0x1F0, P_MISC = 0x1F8, P_ENABLE = 0x1FC, P_TFT_FBI = 0x33C, P_HDMI = 0x2C0, P_FREE_SIZE = 0x36C,
	P_SPRITE_SEGMENT = 0x88,
};

// Each layer's registers (TEXT1 to TEXT4): X and Y position, attributes, control, the number (tile)
// array's and the attribute array's addresses, and its graphics' segment
static const uint16_t layerX[4] = { 0x40, 0x58, 0x00, 0x20 };
static const uint16_t layerAttr[4] = { 0x48, 0x60, 0x10, 0x30 };
static const uint16_t layerSegment[4] = { 0x80, 0x84, 0x8C, 0x90 };

static inline uint32_t reg(const struct GpArm* m, unsigned off) {
	return m->s.ppu[off / 4];
}

static inline uint8_t gfxByte(const struct GpArm* m, uint32_t a) {
	return GPARM_IN_SDRAM(a) ? m->sdram[a & (GPARM_SDRAM - 1)] : 0;
}

// Four bytes in a row, zeroes from outside it
static inline uint8_t const* gfxWord(const struct GpArm* m, uint32_t a) {
	static uint8_t const none[4];
	return GPARM_IN_SDRAM(a) && (a & (GPARM_SDRAM - 1)) <= GPARM_SDRAM - 4 ? m->sdram + (a & (GPARM_SDRAM - 1)) : none;
}

static inline uint16_t gfxHalf(const struct GpArm* m, uint32_t a) {
	return (uint16_t) (gfxByte(m, a) | gfxByte(m, a + 1) << 8);
}

// The picture's size: TV or panel sizes by bits 16-18 of the enable register (0 is 320 by 240, or 640 by
// 480 with VGA set), or the free size when that register's top bit is set
void gpArmPpuSize(const struct GpArm* m, unsigned* w, unsigned* h) {
	static const uint16_t sizes[8][2] = { { 320, 240 }, { 640, 480 }, { 480, 234 }, { 480, 272 },
	                                      { 720, 480 }, { 800, 480 }, { 800, 600 }, { 1024, 768 } };
	uint32_t const e = reg(m, P_ENABLE), free = reg(m, P_FREE_SIZE);
	if (free) {   // (bit 31 is interlacing)
		*w = free >> 16 & 0x7FF;
		*h = free & 0x7FF;
	} else {
		unsigned const s = e >> 16 & 7;
		*w = sizes[s][0];
		*h = sizes[s][1];
		if (!s && (e & 0x10)) {
			*w = 640;
			*h = 480;
		}
	}
	if (*w > GPARM_LINE_MAX || !*w) *w = GPARM_LINE_MAX;
	if (*h > 1024 || !*h) *h = 480;
}

// The three channels at once, spread out with room between them. (Bit 15 of either is left out)
static inline uint16_t rgbMix(uint16_t under, uint16_t over, unsigned level) {
	uint32_t const apart = 0x03E07C1F;
	uint32_t const a = (under | (uint32_t) under << 16) & apart, b = (over | (uint32_t) over << 16) & apart;
	uint32_t const v = ((32 - level) * a + level * b) >> 5 & apart;
	return (uint16_t) ((v | v >> 16) & 0x7FFF);
}

// A colour of the palette's 2048 (four banks of 512): two to a word, or with MISC bit 15 one to a word
// in its low half, 256 a bank, as the later chip's always are. (That bit isn't documented; the sets that set
// it fill their palettes so)
static inline uint16_t paletteAt(const struct GpArm* m, unsigned i) {
	if ((m->s.ppu[P_MISC / 4] & 0x8000) || m->cortex) return (uint16_t) m->s.ppu[0x1000 / 4 + (i >> 9) * 256 + (i & 0xFF)];
	return (uint16_t) (m->s.ppu[0x1000 / 4 + i / 2] >> (i & 1) * 16);
}

static inline uint16_t colour(const struct GpArm* m, unsigned i) { return m->colours[i]; }

// The bytes of a row, NULL when they aren't all in the SDRAM in one piece
static inline uint8_t const* wholeRow(const struct GpArm* m, uint32_t a, unsigned n) {
	uint32_t const at = a & (GPARM_SDRAM - 1);
	return GPARM_IN_SDRAM(a) && at + n <= GPARM_SDRAM ? m->sdram + at : NULL;
}

// A row of a tile or sprite: w pixels of bpp bits from the byte at addr on, top bit first, onto the line
// from x on (wrapping at wrap), through the palette from base
static inline __attribute__((always_inline)) void stripPixel(uint16_t* to, uint16_t rgb, bool blend, unsigned level) {
	uint16_t const under = *to;
	uint16_t const over = blend && !(under & 0x8000) ? rgbMix(under, rgb, level) : rgb;
	*to = rgb & 0x8000 ? under : over;
}

static inline __attribute__((always_inline)) void stripOf(uint16_t* to, uint8_t const* from, unsigned w, unsigned bpp, uint16_t const* colours, int step, bool blend, unsigned level) {
	if (bpp == 8) {
		for (unsigned i = 0; i < w; i++, to += step) stripPixel(to, colours[from[i]], blend, level);
	} else if (bpp == 6) {
		for (unsigned i = 0; i < w / 4; i++, from += 3, to += 4 * step) {
			uint32_t const four = (uint32_t) from[0] << 16 | (uint32_t) from[1] << 8 | from[2];
			if (!four && colours[0] & 0x8000) continue;
			for (int k = 0; k < 4; k++) stripPixel(to + k * step, colours[four >> (18 - 6 * k) & 63], blend, level);
		}
	} else if (bpp == 2) {
		for (unsigned i = 0; i < w / 4; i++, to += 4 * step) {
			if (!from[i] && colours[0] & 0x8000) continue;
			for (int k = 0; k < 4; k++) stripPixel(to + k * step, colours[from[i] >> (6 - 2 * k) & 3], blend, level);
		}
	} else {
		for (unsigned i = 0; i < w / 2; i++, to += 2 * step) {
			if (!from[i] && colours[0] & 0x8000) continue;
			stripPixel(to, colours[from[i] >> 4], blend, level);
			stripPixel(to + step, colours[from[i] & 15], blend, level);
		}
	}
}

static void strip(struct GpArm* m, int x, unsigned w, uint32_t addr, unsigned bpp, bool flipX, unsigned base,
                  bool blend, unsigned level, unsigned wrap) {
	uint32_t bits = 0;
	unsigned have = 0;
	uint8_t const* const row = wholeRow(m, addr, w * bpp / 8);
	if (row && !(w & 3) && x >= 0 && (unsigned) x + w <= m->lineWidth && (unsigned) x + w <= wrap + 1 && base + (1u << bpp) <= 2048) {   // most of them
		uint16_t* const to = m->line + x + (flipX ? w - 1 : 0);
		uint16_t const* const colours = m->colours + base;
		int const step = flipX ? -1 : 1;
		switch (bpp) {   // (each a loop of its own)
#define STRIP(bpp) case bpp: \
			if (blend) stripOf(to, row, w, bpp, colours, step, true, level); \
			else if (flipX) stripOf(to, row, w, bpp, colours, -1, false, 0); \
			else stripOf(to, row, w, bpp, colours, 1, false, 0); \
			break;
		STRIP(2) STRIP(4) STRIP(6) STRIP(8)
#undef STRIP
		default: break;
		}
		return;
	}
	for (unsigned i = 0; i < w; i++) {
		if (have < bpp) {
			bits = bits << 8 | gfxByte(m, addr++);
			have += 8;
		}
		have -= bpp;
		unsigned const pixel = bits >> have & ((1u << bpp) - 1);
		unsigned const at = (unsigned) (x + (int) (flipX ? w - 1 - i : i)) & wrap;
		if (at >= m->lineWidth) continue;
		unsigned const i = (base + pixel) & 0x7FF;
		uint16_t const rgb = colour(m, i);
		if (rgb & 0x8000) continue;
		uint16_t* const to = &m->line[at];
		*to = blend && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
	}
}

static unsigned blendLevel(const struct GpArm* m, uint32_t ctrl) {
	static const uint8_t levels[4] = { 8, 16, 24, 32 };
	if (ctrl & 0x200) return ((ctrl >> 10 & 0x3F) + 1) / 2;   // 64 levels, the layer's own
	return levels[reg(m, P_BLEND) & 3];
}

// The frame buffer's YUYV format (enable bits 8 and 10): two pixels to a word, sharing U and V. Bits 20 and
// 21 pick the order of its bytes, bit 22 signed U and V
static bool yuvBuffer(const struct GpArm* m) {
	return (reg(m, P_ENABLE) & 0x500) == 0x500;
}

static inline uint8_t clip8(int v) {
	return (uint8_t) (v < 0 ? 0 : v > 255 ? 255 : v);
}

// Where a pair's bytes are: Y of the first and second pixels, U and V
static uint8_t const yuvOrder[4][4] = { { 0, 2, 1, 3 }, { 1, 3, 0, 2 }, { 0, 2, 3, 1 }, { 1, 3, 2, 0 } };

static inline uint32_t yuvColour(int y, int u, int v, int fade) {
	int const ch[3] = { y + (359 * v + 128) / 256, y - (88 * u + 183 * v) / 256, y + (454 * u + 128) / 256 };
	return (uint32_t) clip8(clip8(ch[0]) - fade) << 16 | (uint32_t) clip8(clip8(ch[1]) - fade) << 8 | clip8(clip8(ch[2]) - fade);
}

static inline uint32_t readYuv(const struct GpArm* m, uint32_t row, unsigned x, int fade) {
	uint8_t const* const order = yuvOrder[reg(m, P_ENABLE) >> 20 & 3];
	unsigned const sign = (reg(m, P_ENABLE) >> 22 & 1) * 0x80;
	uint8_t const* const p = gfxWord(m, row + (x & ~1u) * 2);
	return yuvColour(p[order[x & 1]], (int) (p[order[2]] ^ sign) - 128, (int) (p[order[3]] ^ sign) - 128, fade);
}

// Pairs of them that are all in memory, 32 at a time and in steps that each do one simple thing to all of them, for the
// compiler to make vectors of
enum { YUV_PAIRS = 32 };
static inline __attribute__((always_inline)) void yuvShade(uint32_t* restrict to, uint8_t const* restrict y, int16_t const* restrict r, int16_t const* restrict g, int16_t const* restrict b, int16_t fade, unsigned first) {
	uint8_t made[3][YUV_PAIRS];
	int16_t const* const by[3] = { r, g, b };
	for (unsigned c = 0; c < 3; c++) {
		int16_t const* const add = by[c];
		uint8_t* const out = made[c];
		for (unsigned i = 0; i < YUV_PAIRS; i++) {
			int16_t v = (int16_t) (y[i] + add[i]);
			v = v > 255 ? 255 : v;
			v = (int16_t) (v - fade);   // (below nothing is nothing, before the fade or after it)
			out[i] = (uint8_t) (v < 0 ? 0 : v);
		}
	}
	for (unsigned i = 0; i < YUV_PAIRS; i++) to[2 * i + first] = (uint32_t) made[0][i] << 16 | (uint32_t) made[1][i] << 8 | made[2][i];
}

static void yuvRow(uint8_t const* restrict p, unsigned pairs, unsigned sign, int fade, uint32_t* restrict to, uint8_t const* order) {
	for (unsigned at = 0; at < pairs; at += YUV_PAIRS) {
		unsigned const n = pairs - at < YUV_PAIRS ? pairs - at : YUV_PAIRS;
		uint8_t in[4 * YUV_PAIRS] = { 0 }, by[4][YUV_PAIRS];
		uint32_t out[2 * YUV_PAIRS];
		memcpy(in, p + 4 * at, 4 * n);
		for (unsigned i = 0; i < YUV_PAIRS; i++) by[0][i] = in[4 * i], by[1][i] = in[4 * i + 1], by[2][i] = in[4 * i + 2], by[3][i] = in[4 * i + 3];
		uint8_t const* const us = by[order[2]];
		uint8_t const* const vs = by[order[3]];
		int16_t r[YUV_PAIRS], g[YUV_PAIRS], b[YUV_PAIRS];
		for (unsigned i = 0; i < YUV_PAIRS; i++) {
			int const u = (int) (us[i] ^ sign) - 128, v = (int) (vs[i] ^ sign) - 128;
			r[i] = (int16_t) ((359 * v + 128) / 256);
			g[i] = (int16_t) -((88 * u + 183 * v) / 256);
			b[i] = (int16_t) ((454 * u + 128) / 256);
		}
		yuvShade(out, by[order[0]], r, g, b, (int16_t) fade, 0);
		yuvShade(out, by[order[1]], r, g, b, (int16_t) fade, 1);
		memcpy(to + 2 * at, out, 8 * n);
	}
}

// A row of them
static void readYuvRow(const struct GpArm* m, uint32_t row, unsigned w, int fade, uint32_t* to) {
	uint8_t const* const order = yuvOrder[reg(m, P_ENABLE) >> 20 & 3];
	unsigned const sign = (reg(m, P_ENABLE) >> 22 & 1) * 0x80;
	uint8_t const* const whole = w & 1 ? NULL : wholeRow(m, row, w * 2);
	if (whole) {
		yuvRow(whole, w / 2, sign, fade, to, order);
		return;
	}
	for (unsigned x = 0; x < w; x += 2) {
		uint8_t const* const p = gfxWord(m, row + 2 * x);
		int const u = (int) (p[order[2]] ^ sign) - 128, v = (int) (p[order[3]] ^ sign) - 128;
		to[x] = yuvColour(p[order[0]], u, v, fade);
		if (x + 1 < w) to[x + 1] = yuvColour(p[order[1]], u, v, fade);
	}
}

// A 32-bit pixel, a byte each of alpha, red, green and blue, over what's on the line
static inline __attribute__((always_inline)) void alphaPixel32(const struct GpArm* m, uint16_t* to, uint32_t at) {
	uint8_t const* const p = gfxWord(m, at);
	unsigned const level = (p[0] * 32 + 127) / 255;
	if (!level) return;
	unsigned const red = m->cortex ? 3 : 1;   // the later chip has blue first
	uint16_t const rgb = (uint16_t) ((p[red] >> 3) << 10 | (p[2] >> 3) << 5 | p[4 - red] >> 3);
	*to = level == 32 ? rgb : rgbMix((*to & 0x8000) ? 0 : *to, rgb, level);
}

// A 16-bit layer (control bit 7) with these attributes has 32-bit pixels instead
static inline bool layer32(uint32_t attr) {
	return (attr & 0xF03) == 0x502;
}

// In colour mode 1, or with 32-bit pixels, a layer without tiles has each row's address from the segment in its number array
static inline bool layerRows(uint32_t attr) {
	return layer32(attr) || (attr & 3) == 1;
}

// A pixel of a 16-bit layer onto the line. The layer's colour mode 0 is 5 bits a channel, the top bit transparent; 1
// is 5, 6 and 5, with one colour transparent if the register's bit 24 is set
static inline void layerPixel(const struct GpArm* m, uint16_t* to, uint16_t c, uint32_t attr) {
	if ((attr & 3) == 1) {
		uint32_t const clear = reg(m, 0x1F4);
		if (!(clear & 0x1000000) || c != (clear & 0xFFFF)) *to = (uint16_t) ((c >> 1 & 0x7FE0) | (c & 0x1F));
	} else if (!(c & 0x8000)) {
		*to = c;
	}
}

// A YUYV pixel of a 16-bit layer onto the line: colour mode 3, which has the same transparent
// colour, compared as the pixel's own 16 bits
static inline __attribute__((always_inline)) void layerYuv(const struct GpArm* m, uint16_t* to, uint32_t row, unsigned x) {
	uint32_t const clear = reg(m, 0x1F4);
	if ((clear & 0x1000000) && gfxHalf(m, row + 2 * x) == (clear & 0xFFFF)) return;
	uint32_t const c = readYuv(m, row, x, 0);
	*to = (uint16_t) ((c >> 19 & 31) << 10 | (c >> 11 & 31) << 5 | (c >> 3 & 31));
}

// n pixels of a 16-bit layer onto the line, from the first one on of those at the pointer, which is at a whole pair of them
static void layerPixels(const struct GpArm* m, uint16_t* restrict to, uint8_t const* restrict from, unsigned first, unsigned n, uint32_t attr) {
	uint32_t const clear = reg(m, 0x1F4);
	bool const some = clear & 0x1000000;
	uint16_t const none = (uint16_t) clear;
	uint8_t const* const own = from + 2 * first;
	if ((attr & 3) == 3) {
		uint32_t made[GPARM_LINE_MAX + 4];
		yuvRow(from, (first + n + 1) / 2, (reg(m, P_ENABLE) >> 22 & 1) * 0x80, 0, made, yuvOrder[reg(m, P_ENABLE) >> 20 & 3]);
		uint32_t const* const rgb = made + first;
		for (unsigned i = 0; i < n; i++) {
			uint16_t c;
			memcpy(&c, own + 2 * i, 2);
			uint16_t const is = (uint16_t) ((rgb[i] >> 9 & 0x7C00) | (rgb[i] >> 6 & 0x3E0) | (rgb[i] >> 3 & 31)), was = to[i];
			to[i] = some && c == none ? was : is;
		}
	} else if ((attr & 3) == 1) {
		for (unsigned i = 0; i < n; i++) {
			uint16_t c;
			memcpy(&c, own + 2 * i, 2);
			uint16_t const is = (uint16_t) ((c >> 1 & 0x7FE0) | (c & 0x1F)), was = to[i];
			to[i] = some && c == none ? was : is;
		}
	} else {
		for (unsigned i = 0; i < n; i++) {
			uint16_t c;
			memcpy(&c, own + 2 * i, 2);
			uint16_t const was = to[i];
			to[i] = c & 0x8000 ? was : c;
		}
	}
}

// The same from a row at the address
static void layerRun(const struct GpArm* m, uint16_t* to, uint32_t row, unsigned first, unsigned n, uint32_t attr) {
	unsigned const lead = first & 1;
	uint8_t const* const whole = wholeRow(m, row + 2 * (first - lead), 2 * ((lead + n + 1) & ~1u));
	if (whole) {
		layerPixels(m, to, whole, lead, n, attr);
		return;
	}
	for (unsigned i = 0; i < n; i++) {
		if ((attr & 3) == 3) layerYuv(m, to + i, row, first + i);
		else layerPixel(m, to + i, gfxHalf(m, row + 2 * (first + i)), attr);
	}
}

// A layer of 16-bit pixels (control bit 7): its map entries are 32 bits, each the byte offset of a tile
// from the segment, 0 for none if enable bit 1 is set. The pixels are YUYV in colour mode 3
static void drawWideLayer(struct GpArm* m, unsigned line, unsigned layer, uint32_t attr) {
	uint32_t const xpos = reg(m, layerX[layer]), ypos = reg(m, layerX[layer] + 4);
	uint32_t const numbers = reg(m, layerAttr[layer] + 8), segment = reg(m, layerSegment[layer]);
	unsigned const size = attr >> 14 & 7;
	unsigned const wide = 512u << (size / 2), high = 256u << ((size + 1) / 2);
	unsigned const tileW = 8u << (attr >> 4 & 3), tileH = 8u << (attr >> 6 & 3), across = wide / tileW;
	unsigned const y = (line + ypos) & (high - 1);
	// The tiles' rows are put one after another first, as far as they go without a gap, and drawn at once
	uint8_t kept[2 * (GPARM_LINE_MAX + 2)];
	unsigned const lead = xpos & 1;
	unsigned start = 0, n = 0;
	for (unsigned x = 0; x < m->lineWidth; x += n) {
		unsigned const px = (x + xpos) & (wide - 1), in = px % tileW;
		n = m->lineWidth - x < tileW - in ? m->lineWidth - x : tileW - in;   // as far as this tile goes
		uint32_t const entry = numbers + 4 * (px / tileW + across * (y / tileH));
		uint32_t const tile = gfxHalf(m, entry) | (uint32_t) gfxHalf(m, entry + 2) << 16;
		bool const none = !tile && (reg(m, P_ENABLE) & 2);
		uint32_t const row = segment + tile + (y % tileH) * tileW * (layer32(attr) ? 4 : 2);
		if (layer32(attr)) {
			for (unsigned i = 0; i < n && !none; i++) alphaPixel32(m, &m->line[x + i], row + (in + i) * 4);
			continue;
		}
		uint8_t const* const whole = none ? NULL : wholeRow(m, row, 2 * tileW);
		if (whole) {   // (from a whole pair on, and to the end of one)
			unsigned const from = in & ~1u, end = (in + n + 1) & ~1u;
			memcpy(kept + 2 * (x + lead - (in - from)), whole + 2 * from, 2 * (end - from));
			continue;
		}
		if (x > start) layerPixels(m, &m->line[start], kept + 2 * (start + lead - ((start + lead) & 1)), (start + lead) & 1, x - start, attr);
		if (!none) layerRun(m, &m->line[x], row, in, n, attr);
		start = x + n;
	}
	if (m->lineWidth > start && !layer32(attr)) {
		layerPixels(m, &m->line[start], kept + 2 * (start + lead - ((start + lead) & 1)), (start + lead) & 1, m->lineWidth - start, attr);
	}
}

// A layer of 16-bit pixels without tiles (control bits 7 and 0): one picture from the segment, its rows as
// wide as the screen
static void drawBitmapLayer(struct GpArm* m, unsigned line, unsigned layer, uint32_t attr) {
	uint32_t const xpos = reg(m, layerX[layer]), ypos = reg(m, layerX[layer] + 4);
	uint32_t const y = (line + ypos) & 0x3FF;
	if (y >= m->lineHeight) return;
	if (layerRows(attr)) {
		uint32_t const entry = reg(m, layerAttr[layer] + 8) + 4 * y;
		uint32_t const from = (m->oldNand ? 0 : reg(m, layerSegment[layer]))   // (the older chip's are whole addresses)
		                      + (gfxHalf(m, entry) | (uint32_t) gfxHalf(m, entry + 2) << 16);
		if (layer32(attr)) {
			for (unsigned x = 0; x < m->lineWidth; x++) alphaPixel32(m, &m->line[x], from + ((x + xpos) & 0x1FF) * 4);
			return;
		}
		for (unsigned x = 0; x < m->lineWidth;) {
			unsigned const px = (x + xpos) & 0x1FF, n = m->lineWidth - x < 0x200 - px ? m->lineWidth - x : 0x200 - px;
			layerRun(m, &m->line[x], from, px, n, attr);
			x += n;
		}
		return;
	}
	uint32_t const row = reg(m, layerSegment[layer]) + y * m->lineWidth * 2;
	for (unsigned x = 0; x < m->lineWidth;) {
		unsigned const px = (x + xpos) & 0x3FF;
		if (px >= m->lineWidth) {   // (nothing beyond its rows' ends)
			x += 0x400 - px;
			continue;
		}
		unsigned const n = m->lineWidth - x < m->lineWidth - px ? m->lineWidth - x : m->lineWidth - px;
		layerRun(m, &m->line[x], row, px, n, attr);
		x += n;
	}
}

static void drawLayer(struct GpArm* m, unsigned line, unsigned depth, unsigned layer) {
	uint32_t const attr = reg(m, layerAttr[layer]), ctrl = reg(m, layerAttr[layer] + 4);
	if (!(ctrl & 8) || (attr >> 12 & 3) != depth) return;
	uint32_t const xpos = reg(m, layerX[layer]), ypos = reg(m, layerX[layer] + 4);
	uint32_t const numbers = reg(m, layerAttr[layer] + 8), attrs = reg(m, layerAttr[layer] + 12);
	uint32_t const segment = reg(m, layerSegment[layer]);
	unsigned const bpp = ((attr & 3) + 1) * 2;
	unsigned const bank = (attr >> 22 & 3) * 512;
	if ((ctrl & 0x81) == 0x81) {
		drawBitmapLayer(m, line, layer, attr);
		return;
	}
	if (ctrl & 1) {   // one picture from the segment in the palette's colours, its rows as wide as the screen
		unsigned const y = (line + ypos) & 0x3FF;
		if (y >= m->lineHeight) return;
		strip(m, -(int) (xpos & 0x3FF), m->lineWidth, segment + y * (m->lineWidth * bpp / 8), bpp, false,
		      bank | (((attr & 0x0F00) >> 4) >> bpp << bpp), ctrl & 0x100, blendLevel(m, ctrl), 0x3FF);
		return;
	}
	if (ctrl & 0x80) {
		drawWideLayer(m, line, layer, attr);
		return;
	}
	unsigned const size = attr >> 14 & 7;
	unsigned const wide = 512u << (size / 2), high = 256u << ((size + 1) / 2);
	unsigned const tileW = 8u << (attr >> 4 & 3), tileH = 8u << (attr >> 6 & 3);
	unsigned const across = wide / tileW, bytesPerRow = bpp * tileW / 8;
	bool const direct = reg(m, P_ENABLE) & 4;
	unsigned const bytesPerTile = direct ? 2 : bytesPerRow * tileH;   // direct: an offset in halfwords
	unsigned const y = (line + ypos) & (high - 1), tileRow = y / tileH, inTile = y % tileH;
	unsigned const xscroll = xpos & (wide - 1);
	unsigned const first = xscroll / tileW;
	for (unsigned col = 0; col <= m->lineWidth / tileW; col++) {
		unsigned const tx = (col + first) & (across - 1);
		unsigned const at = tx + across * tileRow;
		uint32_t tile = gfxHalf(m, (ctrl & 4) ? numbers : numbers + 2 * at);
		if (!tile && (reg(m, P_ENABLE) & 2)) continue;
		uint32_t a = attr;
		bool blend = ctrl & 0x100;
		uint8_t const e = gfxByte(m, (ctrl & 4) ? attrs : attrs + at);
		if (direct) {
			tile |= (uint32_t) e << 16;
		} else if (!(ctrl & 2)) {
			a = (a & ~0x0F0Cu) | (e >> 2 & 0x0C) | ((uint32_t) e << 8 & 0x0F00);
			blend = e & 0x40;
		}
		int const x = (int) (col * tileW) - (int) (xscroll & (tileW - 1));
		unsigned const row = (a & 8) ? tileH - 1 - inTile : inTile;
		strip(m, x, tileW, segment + bytesPerTile * tile + bytesPerRow * row, bpp, a & 4,
		      bank | (((a & 0x0F00) >> 4) >> bpp << bpp), blend, blendLevel(m, ctrl), wide - 1);
	}
}

// A 2.5D sprite's four corners, written to the corner registers (0x300 on: x and y of the top left, top
// right, bottom right and bottom left), come back from the word registers (0x320 on) as the five words the
// program puts in the sprite's entry: the first y and all the x in the low 10 bits, the other y in the
// bits above them. (Some programs pack the words themselves, which is where the layout is from)
uint16_t gpArmSpriteWords(const struct GpArm* m, unsigned word) {
	unsigned c[8];
	for (unsigned i = 0; i < 8; i++) c[i] = m->s.ppu[0x300 / 4 + i] & 0x3FF;
	unsigned const y1 = c[3], y2 = c[5], y3 = c[7];
	switch (word) {
	case 0: return (uint16_t) (c[0] | y1 << 10);
	case 1: return (uint16_t) (c[1] | y2 << 10);
	case 2: return (uint16_t) (c[2] | y3 << 10);
	case 3: return (uint16_t) (c[4] | (y1 & 0x3C0) << 4 | (y3 & 0xC0) << 8);
	default: return (uint16_t) (c[6] | (y2 & 0x3C0) << 4 | (y3 & 0x300) << 6);
	}
}

static unsigned pixelAt(struct GpArm* m, uint32_t row, unsigned bpp, unsigned i) {
	unsigned const bit = i * bpp;
	unsigned const v = (unsigned) gfxByte(m, row + bit / 8) << 8 | gfxByte(m, row + bit / 8 + 1);
	return v >> (16 - bpp - bit % 8) & ((1u << bpp) - 1);
}

// A 16-bit sprite pixel, 4 bits each of alpha, red, green and blue, over what's on the line
static inline void alphaPixel(uint16_t* to, uint16_t pixel) {
	unsigned const a = pixel >> 12, r = pixel >> 8 & 15, g = pixel >> 4 & 15, b = pixel & 15;
	if (!a) return;
	uint16_t const rgb = (uint16_t) ((r << 1 | r >> 3) << 10 | (g << 1 | g >> 3) << 5 | (b << 1 | b >> 3));
	*to = a == 15 ? rgb : rgbMix((*to & 0x8000) ? 0 : *to, rgb, a * 32 / 15);
}

// The formats of 16-bit and 32-bit sprite pixels
enum { SPRITE_PALETTE, SPRITE_RGBA, SPRITE_RGB565, SPRITE_BLEND, SPRITE_RGB555, SPRITE_ARGB32, SPRITE_YUYV };

// Pixel x of the row at the address onto the line
static inline __attribute__((always_inline)) void directPixel(struct GpArm* m, uint16_t* to, uint32_t row, unsigned x, unsigned format, unsigned base,
                        bool blend, unsigned level) {
	if (format == SPRITE_ARGB32) {
		alphaPixel32(m, to, row + 4 * x);
		return;
	}
	if (format == SPRITE_YUYV) {   // as the layers' of colour mode 3
		uint16_t rgb = 0x8000;
		layerYuv(m, &rgb, row, x);
		if (!(rgb & 0x8000)) *to = blend && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
		return;
	}
	uint16_t const pixel = gfxHalf(m, row + 2 * x);
	if (format == SPRITE_RGBA) {
		alphaPixel(to, pixel);
	} else if (format == SPRITE_RGB555) {   // as the palette's colours, the top bit transparent
		if (!(pixel & 0x8000)) *to = blend && !(*to & 0x8000) ? rgbMix(*to, pixel, level) : pixel;
	} else if (format == SPRITE_RGB565) {   // with one colour transparent, if the register's bit 24 is set
		uint32_t const clear = reg(m, 0x1F4);
		if (!(clear & 0x1000000) || pixel != (clear & 0xFFFF)) *to = (uint16_t) ((pixel >> 1 & 0x7FE0) | (pixel & 0x1F));
	} else {   // a colour's number and in the high byte's low 6 bits how much of it
		uint16_t const rgb = colour(m, (base + (pixel & 0xFF)) & 0x7FF);
		unsigned const level = ((pixel >> 8 & 0x3F) + 1) / 2;
		if (!(rgb & 0x8000) && level) *to = rgbMix((*to & 0x8000) ? 0 : *to, rgb, level);
	}
}

// Pairs of YUYV pixels to the line's colours, as layerYuv's; a loop for each order of the bytes
static inline __attribute__((always_inline)) void yuvPairs(uint8_t const* restrict p, unsigned pairs, unsigned sign, uint8_t const order[4], uint16_t* restrict to) {
	for (unsigned i = 0; i < pairs; i++) {
		int const u = (int) (p[4 * i + order[2]] ^ sign) - 128, v = (int) (p[4 * i + order[3]] ^ sign) - 128;
		int const red = (359 * v + 128) / 256, green = (88 * u + 183 * v) / 256, blue = (454 * u + 128) / 256;
		for (unsigned k = 0; k < 2; k++) {
			int const y = p[4 * i + order[k]];
			int const a = y + red, b = y - green, c = y + blue;
			to[2 * i + k] = (uint16_t) ((a < 0 ? 0 : a > 255 ? 31 : a >> 3) << 10 | (b < 0 ? 0 : b > 255 ? 31 : b >> 3) << 5 | (c < 0 ? 0 : c > 255 ? 31 : c >> 3));
		}
	}
}

static void yuvPairs0(uint8_t const* p, unsigned n, unsigned sign, uint16_t* to) { yuvPairs(p, n, sign, (uint8_t const[4]) { 0, 2, 1, 3 }, to); }
static void yuvPairs1(uint8_t const* p, unsigned n, unsigned sign, uint16_t* to) { yuvPairs(p, n, sign, (uint8_t const[4]) { 1, 3, 0, 2 }, to); }
static void yuvPairs2(uint8_t const* p, unsigned n, unsigned sign, uint16_t* to) { yuvPairs(p, n, sign, (uint8_t const[4]) { 0, 2, 3, 1 }, to); }
static void yuvPairs3(uint8_t const* p, unsigned n, unsigned sign, uint16_t* to) { yuvPairs(p, n, sign, (uint8_t const[4]) { 1, 3, 2, 0 }, to); }

// A row's bytes when all of them are in SDRAM
static uint8_t const* rowBytes(const struct GpArm* m, uint32_t row, unsigned bytes) {
	uint32_t const at = row & (GPARM_SDRAM - 1);
	return GPARM_IN_SDRAM(row) && GPARM_IN_SDRAM(row + bytes) && at + bytes <= GPARM_SDRAM ? m->sdram + at : NULL;
}

// alphaPixel32 for a row, every pixel taken the same way: none of the new one is all of the old, and all of it none
static inline __attribute__((always_inline)) void alphaPixels(uint8_t const* restrict p, unsigned w, unsigned red, uint16_t* restrict to) {
	uint32_t const apart = 0x03E07C1F;
	for (unsigned i = 0; i < w; i++) {
		uint32_t const level = (p[4 * i] * 32u + 127) * 32897 >> 23;   // (over 255)
		uint32_t const rgb = (uint32_t) (p[4 * i + red] >> 3) << 10 | (uint32_t) (p[4 * i + 2] >> 3) << 5 | p[4 * i + 4 - red] >> 3;
		uint32_t const was = to[i], under = was & 0x8000 ? 0 : was;
		uint32_t const v = ((32 - level) * ((under | under << 16) & apart) + level * ((rgb | rgb << 16) & apart)) >> 5 & apart;
		to[i] = (uint16_t) (level ? (v | v >> 16) & 0x7FFF : was);
	}
}

// The rows most sprites are: YUYV or 32-bit pixels, all of them on the line, not mixed as a whole or turned round
static bool quickRow(struct GpArm* m, unsigned from, unsigned w, uint32_t row, unsigned format) {
	if (from >= m->lineWidth || w > m->lineWidth - from || w > 1024 || from + w > 0x400) return false;
	uint16_t* const to = m->line + from;
	if (format == SPRITE_YUYV) {
		uint8_t const* const p = rowBytes(m, row, (w + 1) / 2 * 4);
		if (!p) return false;
		static void (*const pairs[4])(uint8_t const*, unsigned, unsigned, uint16_t*) = { yuvPairs0, yuvPairs1, yuvPairs2, yuvPairs3 };
		uint16_t rgb[1026], own[1024];
		pairs[reg(m, P_ENABLE) >> 20 & 3](p, (w + 1) / 2, (reg(m, P_ENABLE) >> 22 & 1) * 0x80, rgb);
		uint32_t const clear = reg(m, 0x1F4);
		if (clear & 0x1000000) {
			uint16_t const without = (uint16_t) clear;
			memcpy(own, p, w * 2);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
			for (unsigned i = 0; i < w; i++) own[i] = (uint16_t) (own[i] << 8 | own[i] >> 8);
#endif
			for (unsigned i = 0; i < w; i++) to[i] = own[i] == without ? to[i] : rgb[i];
		} else memcpy(to, rgb, w * 2);
		return true;
	}
	uint8_t const* const p = rowBytes(m, row, w * 4);
	if (!p) return false;
	if (m->cortex) alphaPixels(p, w, 3, to);
	else alphaPixels(p, w, 1, to);
	return true;
}

static inline __attribute__((always_inline)) void directRow(struct GpArm* m, unsigned from, unsigned w, uint32_t row, bool flipX,
                                                            unsigned format, unsigned base, bool blend, unsigned level) {
	for (unsigned i = 0; i < w; i++) {
		unsigned const x = (from + i) & 0x3FF;
		if (x < m->lineWidth) directPixel(m, &m->line[x], row, flipX ? w - 1 - i : i, format, base, blend, level);
	}
}

// Eight pixels that are a colour's number and how much of it, over what's there; in steps that each do one simple thing
static void blendEight(struct GpArm const* m, uint8_t const* restrict p, unsigned base, bool solid, uint16_t* restrict at) {
	uint16_t over[8], level[8], under[8];
	for (unsigned k = 0; k < 8; k++) over[k] = colour(m, (base + p[2 * k]) & 0x7FF);
	memcpy(under, at, sizeof under);
	if (solid) {
		for (unsigned k = 0; k < 8; k++) under[k] = over[k] & 0x8000 ? under[k] : over[k];
		memcpy(at, under, sizeof under);
		return;
	}
	for (unsigned k = 0; k < 8; k++) level[k] = (uint16_t) (((p[2 * k + 1] & 0x3F) + 1) >> 1);
	for (unsigned k = 0; k < 8; k++) {
		uint16_t const l = level[k], rest = (uint16_t) (32 - l), o = over[k], u = under[k] & 0x8000 ? 0 : under[k];
		uint16_t const r = (uint16_t) ((uint16_t) ((u >> 10) * rest + (o >> 10 & 31) * l) >> 5);
		uint16_t const g = (uint16_t) ((uint16_t) ((u >> 5 & 31) * rest + (o >> 5 & 31) * l) >> 5);
		uint16_t const b = (uint16_t) ((uint16_t) ((u & 31) * rest + (o & 31) * l) >> 5);
		uint16_t const made = (uint16_t) (r << 10 | g << 5 | b);
		under[k] = (o & 0x8000) || !l ? under[k] : made;
	}
	memcpy(at, under, sizeof under);
}

static bool blendRow(struct GpArm const* m, uint8_t const* p, unsigned w, bool flipX, unsigned base, uint16_t* to) {
	if (w & 7) return false;
	static uint8_t const levels[8] = { 0, 0x3F, 0, 0x3F, 0, 0x3F, 0, 0x3F };
	uint64_t mask;
	memcpy(&mask, levels, 8);
	for (unsigned i = 0; i < w; i += 8, p += 16) {
		uint64_t four[2];
		memcpy(four, p, 16);
		// (long stretches with nothing of them to see are common, and so are solid ones)
		if (!((four[0] | four[1]) & mask)) continue;
		bool const solid = (four[0] & four[1] & mask) == mask;
		if (!flipX) {
			blendEight(m, p, base, solid, to + i);
			continue;
		}
		uint16_t* const at = to + w - 8 - i;
		uint16_t turned[8];
		for (unsigned k = 0; k < 8; k++) turned[k] = at[7 - k];
		blendEight(m, p, base, solid, turned);
		for (unsigned k = 0; k < 8; k++) at[7 - k] = turned[k];
	}
	return true;
}

// directRow's 16-bit pixels that are a colour's number and how much of it, or RGB565, all of them on the line and in one piece
static bool halfRow(struct GpArm* m, unsigned from, unsigned w, uint32_t row, bool flipX, unsigned format, unsigned base) {
	if ((format != SPRITE_BLEND && format != SPRITE_RGB565) || (w & 3) || from + w > m->lineWidth || from + w > 0x400) return false;
	uint8_t const* p = rowBytes(m, row, w * 2);
	if (!p) return false;
	if (format == SPRITE_BLEND && blendRow(m, p, w, flipX, base, m->line + from)) return true;
	int const step = flipX ? -1 : 1;
	uint16_t* to = m->line + from + (flipX ? w - 1 : 0);
	uint32_t const clear = reg(m, 0x1F4), without = clear & 0x1000000 ? clear & 0xFFFF : ~0u;
	for (unsigned i = 0; i < w; i += 4, p += 8, to += 4 * step) {
		// (long stretches with nothing of them to see are common)
		if (format == SPRITE_BLEND && !((p[1] | p[3] | p[5] | p[7]) & 0x3F)) continue;
		for (int k = 0; k < 4; k++) {
			unsigned const pixel = p[2 * k] | (unsigned) p[2 * k + 1] << 8;
			uint16_t* const at = to + k * step;
			if (format == SPRITE_RGB565) {
				if (pixel != without) *at = (uint16_t) ((pixel >> 1 & 0x7FE0) | (pixel & 0x1F));
				continue;
			}
			uint16_t const rgb = colour(m, (base + (pixel & 0xFF)) & 0x7FF);
			unsigned const level = ((pixel >> 8 & 0x3F) + 1) / 2;
			if (rgb & 0x8000 || !level) continue;
			*at = level == 32 ? rgb : rgbMix((*at & 0x8000) ? 0 : *at, rgb, level);
		}
	}
	return true;
}

// A row of a sprite in 16 or 32 bits
static void directSprite(struct GpArm* m, unsigned x, unsigned w, uint32_t from, bool flipX, unsigned format, unsigned base, bool blend, unsigned level) {
	if (((format == SPRITE_YUYV && !blend) || format == SPRITE_ARGB32) && !flipX && quickRow(m, x & 0x3FF, w, from, format)) return;
	if (halfRow(m, x & 0x3FF, w, from, flipX, format, base)) return;
	switch (format) {   // (each a loop of its own)
#define ROW(format) case format: directRow(m, x, w, from, flipX, format, base, blend, level); break;
	ROW(SPRITE_RGBA) ROW(SPRITE_RGB565) ROW(SPRITE_BLEND) ROW(SPRITE_RGB555) ROW(SPRITE_ARGB32) ROW(SPRITE_YUYV)
#undef ROW
	default: break;
	}
}

static int sext10(unsigned v) {
	return (int) (v & 0x3FF) - (int) ((v & 0x200) << 1);
}

// The line just below a sprite y of 0, with y from the middle: 128 on screens of up
// to 272 lines and 256 on taller ones, whatever their height
static int middleLine(const struct GpArm* m) {
	return m->lineHeight > 272 ? 256 : 128;
}

// Sprite control bit 1 puts the origin at the top left, Y down. The one set seen with that bit and a screen
// size in the free size register (0x36C) still counts from the centre; the rest with the bit leave it 0.
static bool spritesTopLeft(struct GpArm* m, uint32_t ctrl) {
	return (ctrl & 2) && !reg(m, 0x36C);
}

// Where a 2.5D sprite's four corners are on the screen
static void corners25(struct GpArm* m, uint32_t const* e, uint32_t ctrl, int px[4], int py[4]) {
	unsigned const w0 = e[0] >> 16, w1 = e[1] & 0xFFFF, w2 = e[2] >> 16, w3 = e[3] & 0xFFFF, w4 = e[3] >> 16;
	px[0] = sext10(w0), px[1] = sext10(w2), px[2] = sext10(w3), px[3] = sext10(w4);
	py[0] = sext10(w1), py[1] = sext10(w0 >> 10 | (w3 >> 10 & 15) << 6), py[2] = sext10(w1 >> 10 | (w4 >> 10 & 15) << 6);
	py[3] = sext10(w2 >> 10 | (w3 >> 14) << 6 | (w4 >> 14) << 8);
	for (unsigned i = 1; i < 4; i++) {   // (a sprite across the edge of the 1024 wraps round it)
		px[i] = px[0] + sext10((unsigned) (px[i] - px[0]));
		py[i] = py[0] + sext10((unsigned) (py[i] - py[0]));
	}
	for (unsigned i = 0; i < 4; i++) {
		if (!spritesTopLeft(m, ctrl)) {   // from the centre of the screen, Y up
			px[i] = (int) m->lineWidth / 2 + px[i];
			py[i] = middleLine(m) - 1 - py[i];
		}
	}
}

// A 2.5D sprite, its picture stretched over the four corners
static void drawSprite25(struct GpArm* m, unsigned line, uint32_t const* e, uint32_t ctrl, uint32_t at,
                         unsigned w, unsigned h, unsigned bpp, unsigned bytesPerRow, unsigned attr, unsigned base,
                         unsigned level, unsigned format) {
	int px[4], py[4];
	corners25(m, e, ctrl, px, py);
	// Any four corners: the picture on two triangles, split from corner 0 to corner 2. Each corner is the
	// middle of a corner pixel, so an edge of length n covers n + 1 pixels
	int left = px[0], right = px[0], top = py[0], bottom = py[0];
	for (unsigned i = 1; i < 4; i++) {
		left = px[i] < left ? px[i] : left;
		right = px[i] > right ? px[i] : right;
		top = py[i] < top ? py[i] : top;
		bottom = py[i] > bottom ? py[i] : bottom;
	}
	if ((int) line < top || (int) line > bottom) return;
	if (px[0] == px[3] && px[1] == px[2] && py[0] == py[1] && py[2] == py[3] && px[1] > px[0] && py[3] > py[0]) {
		// Upright, as most are: what's below comes to a row of the picture and, from one pixel to the next, the same step along it
		unsigned const across = (unsigned) (px[1] - px[0]) + 1, down = (unsigned) (py[3] - py[0]) + 1;
		unsigned const ty = (2 * (line - (unsigned) py[0]) + 1) * h / (2 * down);
		uint32_t const row = at + bytesPerRow * ((attr & 8) ? h - 1 - ty : ty);
		if (across == w && left >= 0 && right < (int) m->lineWidth) {
			if (format) directSprite(m, (unsigned) left, w, row, attr & 4, format, base, attr & 0x4000, level);
			else strip(m, left, w, row, bpp, attr & 4, base, attr & 0x4000, level, 0x3FF);
			return;
		}
		int const first = left < 0 ? 0 : left;
		unsigned tx = (2 * (unsigned) (first - left) + 1) * w / (2 * across), part = (2 * (unsigned) (first - left) + 1) * w % (2 * across);
		for (int x = first; x <= right && x < (int) m->lineWidth; x++) {
			unsigned const in = (attr & 4) ? w - 1 - tx : tx;
			uint16_t* const to = &m->line[x];
			uint16_t const rgb = format ? 0x8000 : colour(m, (base + pixelAt(m, row, bpp, in)) & 0x7FF);
			if (format) directPixel(m, to, row, in, format, base, attr & 0x4000, level);
			else if (!(rgb & 0x8000)) *to = (attr & 0x4000) && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
			for (part += 2 * w; part >= 2 * across; part -= 2 * across) tx++;
		}
		return;
	}
	struct { int64_t ux, uy, vx, vy, det, ulen, vlen; } half[2];
	for (unsigned i = 0; i < 2; i++) {
		// Across: the edge 0 to 1 or 3 to 2; down: 1 to 2 or 0 to 3
		half[i].ux = i ? px[2] - px[3] : px[1] - px[0];
		half[i].uy = i ? py[2] - py[3] : py[1] - py[0];
		half[i].vx = i ? px[3] - px[0] : px[2] - px[1];
		half[i].vy = i ? py[3] - py[0] : py[2] - py[1];
		half[i].det = half[i].ux * half[i].vy - half[i].uy * half[i].vx;
		int64_t const ux = llabs(half[i].ux), uy = llabs(half[i].uy), vx = llabs(half[i].vx), vy = llabs(half[i].vy);
		half[i].ulen = ux > uy ? ux : uy;
		half[i].vlen = vx > vy ? vx : vy;
	}
	for (int x = left < 0 ? 0 : left; x <= right && x < (int) m->lineWidth; x++) {
		int64_t const dx = x - px[0], dy = (int) line - py[0];
		for (unsigned i = 0; i < 2; i++) {
			int64_t det = half[i].det, u = dx * half[i].vy - dy * half[i].vx, v = half[i].ux * dy - half[i].uy * dx;
			if (!det) continue;
			if (det < 0) {
				det = -det;
				u = -u;
				v = -v;
			}
			if (i ? u >= v : u < v) continue;
			int64_t const un = 2 * u * half[i].ulen + det, vn = 2 * v * half[i].vlen + det;
			int64_t const ud = 2 * det * (half[i].ulen + 1), vd = 2 * det * (half[i].vlen + 1);
			if (un < 0 || vn < 0 || un >= ud || vn >= vd) continue;
			unsigned tx = (unsigned) (un * w / ud), ty = (unsigned) (vn * h / vd);
			if (attr & 4) tx = w - 1 - tx;
			if (attr & 8) ty = h - 1 - ty;
			uint32_t const row = at + bytesPerRow * ty;
			if (format) {
				directPixel(m, &m->line[x], row, tx, format, base, attr & 0x4000, level);
				break;
			}
			uint16_t const rgb = colour(m, (base + pixelAt(m, row, bpp, tx)) & 0x7FF);
			if (rgb & 0x8000) break;
			uint16_t* const to = &m->line[x];
			*to = (attr & 0x4000) && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
			break;
		}
	}
}

// The sine of an angle in 64ths of a turn, 16384 for 1
static int sine(unsigned angle) {
	static const uint16_t quarter[17] = { 0, 1606, 3196, 4756, 6270, 7723, 9102, 10394, 11585, 12665, 13623, 14449,
	                                      15137, 15679, 16069, 16305, 16384 };
	unsigned const a = angle & 31, v = quarter[a > 16 ? 32 - a : a];
	return (angle & 32) ? -(int) v : (int) v;
}

// A plain sprite turned about its middle (cx, cy), clockwise by turn 64ths of a turn, and zoom 32nds of its size
static void drawTurned(struct GpArm* m, unsigned line, int cx, int cy, unsigned turn, unsigned zoom, uint32_t at,
                       unsigned w, unsigned h, unsigned bpp, unsigned bytesPerRow, unsigned attr, unsigned base,
                       unsigned level, unsigned format) {
	int const sin = sine(turn), cos = sine(turn + 16);
	int const reach = (int) ((w + h) * zoom / 64) + 1, dy = 2 * ((int) line - cy) + 1;
	if (dy < -2 * reach || dy > 2 * reach) return;
	int const scale = 1024 * (int) zoom;   // half pixels by 16384, over the zoom's 32nds
	for (int x = cx - reach < 0 ? 0 : cx - reach; x <= cx + reach && x < (int) m->lineWidth; x++) {
		int const dx = 2 * (x - cx) + 1;
		int const u = dx * cos + dy * sin + (int) w * scale / 2, v = dy * cos - dx * sin + (int) h * scale / 2;
		if (u < 0 || v < 0) continue;
		unsigned tx = (unsigned) u / (unsigned) scale, ty = (unsigned) v / (unsigned) scale;
		if (tx >= w || ty >= h) continue;
		if (attr & 4) tx = w - 1 - tx;
		if (attr & 8) ty = h - 1 - ty;
		uint32_t const row = at + bytesPerRow * ty;
		uint16_t* const to = &m->line[x];
		if (format) {
			directPixel(m, to, row, tx, format, base, attr & 0x4000, level);
			continue;
		}
		uint16_t const rgb = colour(m, (base + pixelAt(m, row, bpp, tx)) & 0x7FF);
		if (!(rgb & 0x8000)) *to = (attr & 0x4000) && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
	}
}

// The sprites as their registers have them, worked out before a picture is drawn: nothing changes them while it is
// Notes the lines a sprite can be on
static void spriteLines(struct GpArm* m, const struct GpArmSprite* s) {
	unsigned const depth = s->attr >> 12 & 3, i = (unsigned) (s - m->sprites[depth]);
	for (unsigned k = 0; k < s->rows; k++) {
		unsigned const line = ((unsigned) s->top + k) & 0x3FF;
		if (line < m->lineHeight) m->spritesOn[depth][line][i / 64] |= 1ull << (i & 63);
	}
}

static void readSprites(struct GpArm* m) {
	for (unsigned i = 0; i < 2048; i++) m->colours[i] = paletteAt(m, i);
	memset(m->spriteCount, 0, sizeof m->spriteCount);
	for (unsigned d = 0; d < 4; d++) memset(m->spritesOn[d], 0, m->lineHeight * sizeof m->spritesOn[d][0]);
	uint32_t const ctrl = reg(m, P_SPRITE_CTRL);
	if (!(ctrl & 1)) return;
	uint32_t const segment = reg(m, P_SPRITE_SEGMENT);
	// Fours of sprites, 0 all 512 of them. The memory past those is free: one program keeps sound in it
	unsigned const count = (ctrl >> 8 & 0xFF) ? (ctrl >> 8 & 0xFF) * 4 : 512;
	// With control bit 16 (special effects) an entry is twice as long, its second half the effect's (not drawn).
	// The chip that has it also counts its palette banks in 256 colours, not 512, and has two more formats
	bool const effects = ctrl & 0x10000;
	for (unsigned i = 0; i < count; i++) {
		unsigned const n = effects ? 2 * i : i;
		uint32_t const w0 = m->s.ppu[0x2000 / 4 + 4 * n], w1 = m->s.ppu[0x2000 / 4 + 4 * n + 1];
		uint32_t const w2 = m->s.ppu[0x2000 / 4 + 4 * n + 2];
		unsigned const extra = w2 & 0xFFFF;
		bool const corners = w2 >> 16 || m->s.ppu[0x2000 / 4 + 4 * n + 3];
		// With 2.5D sprites on, a plain sprite's flips are inverted; on the boards that set MISC bit 15 so are
		// a plain one's always, and a 2.5D one's X flip
		bool const later = reg(m, P_MISC) & 0x8000, mode25 = reg(m, P_ENABLE) & 0x200;
		unsigned const attr = w1 >> 16 ^ (corners ? (later ? 4u : 0u) : (later || mode25) ? 12u : 0u);
		uint32_t tile = (w0 & 0xFFFF) | (uint32_t) (extra & 0x7F) << 16;
		if (!tile) continue;
		// The extended entry's large size bit (bit 2 of its second halfword): sizes four times as big. Only with
		// the extended entries on: a program that leaves them off may have anything in that RAM
		unsigned const large = (ctrl & 0x7C0000) && (m->s.ppu[0x6000 / 4 + n] >> 16 & 4) ? 2 : 0;
		unsigned const w = 8u << ((attr >> 4 & 3) + large), h = 8u << ((attr >> 6 & 3) + large);
		unsigned const bpp = ((attr & 3) + 1) * 2;
		// The last colour mode covers several formats, told apart by the palette number: 11 is 16 bits a
		// pixel, on with MISC bit 3 (or 15), and so are 1, 7 (YUYV) and, 32 bits a pixel, 5
		unsigned const number = bpp == 8 ? attr >> 8 & 15 : 0;
		unsigned const format = number == 11 && (reg(m, P_MISC) & 0x8008) ? SPRITE_RGBA
		                      : number == 1 && (reg(m, P_MISC) & 0x8008)  ? SPRITE_RGB555
		                      : number == 5 && (reg(m, P_MISC) & 0x8008)  ? SPRITE_ARGB32
		                      : number == 7 && (reg(m, P_MISC) & 0x8008)  ? SPRITE_YUYV
		                      : number == 3 && (effects || m->oldNand || m->cortex) ? SPRITE_RGB565
		                      : (number == 9 && effects) || (number == 15 && (m->oldNand || m->cortex)) ? SPRITE_BLEND
		                                                                   : SPRITE_PALETTE;
		unsigned const bytesPerRow = format == SPRITE_ARGB32 ? w * 4 : format ? w * 2 : bpp * w / 8;
		// Direct addressing (control bit 4): the character number is the picture's offset from the
		// segment in halfwords (16-byte steps with control bit 18), not a count of whole pictures
		uint32_t const unit = (ctrl & 0x40000) ? 16 : 2;
		uint32_t const at = (ctrl & 0x10) ? segment + unit * tile : segment + bytesPerRow * h * tile;
		// The bank from attribute bit 15 and the extra word's bit 7; the second bank with palette control
		// bit 0
		unsigned base = ((attr & 0x0F00) >> 4) >> bpp << bpp;
		if (reg(m, P_PAL_CTRL) & 1) base |= (reg(m, P_MISC) & 0x8000) ? 0x100 : 0x200;
		base |= ((attr >> 15 & 1) << 1 | (extra >> 7 & 1)) * (effects ? 256 : 512);
		unsigned const level = ((extra >> 8 & 0x3F) + 1) / 2;
		struct GpArmSprite* const s = &m->sprites[attr >> 12 & 3][m->spriteCount[attr >> 12 & 3]++];
		*s = (struct GpArmSprite) { .n = n, .at = at, .w = w, .h = h, .bpp = bpp, .bytesPerRow = bytesPerRow, .attr = attr,
		                            .base = base, .level = level, .format = format, .rows = 0x400 };
		// 2.5D sprites; one whose corner words are clear is a plain one
		if (mode25 && corners) {
			s->tilted = true;
			int px[4], py[4];
			corners25(m, &m->s.ppu[0x2000 / 4 + 4 * n], ctrl, px, py);
			int top = py[0], bottom = py[0];
			for (unsigned k = 1; k < 4; k++) {
				top = py[k] < top ? py[k] : top;
				bottom = py[k] > bottom ? py[k] : bottom;
			}
			if (top < 0) top = 0;   // (it doesn't come back at the other side)
			if (bottom >= (int) m->lineHeight) bottom = (int) m->lineHeight - 1;
			s->top = top;
			s->rows = bottom < top ? 0 : (unsigned) (bottom - top) + 1;
			spriteLines(m, s);
			continue;
		}
		// Control bit 6 turns sprites and bit 7 zooms them (a zoom of 0 is taken as none: not known)
		unsigned const turn = (ctrl & 0x40) ? w0 >> 26 : 0, zoomed = (ctrl & 0x80) ? w1 >> 10 & 63 : 32;
		unsigned const zoom = !zoomed ? 32 : zoomed <= 32 ? zoomed : 32 + (zoomed - 32) * 8;   // 32nds to full size, then quarters
		int x = (int) (w0 >> 16 & 0x3FF), y = (int) (w1 & 0x3FF);
		x = x >= 0x200 ? x - 0x400 : x;
		y = y >= 0x200 ? y - 0x400 : y;
		if (!spritesTopLeft(m, ctrl)) {   // from the centre of the screen, Y up
			x = (int) m->lineWidth / 2 + x - (int) w / 2;
			y = middleLine(m) - 1 - y - (int) h / 2;
		}
		s->x = x;
		s->y = y;
		if (turn || zoom != 32) {   // about its middle
			int const reach = (int) ((w + h) * zoom / 64) + 2;
			s->turn = turn;
			s->zoom = zoom;
			if (2 * reach < 0x400) {   // (not across the screen's own wrap: drawTurned has none)
				s->top = y + (int) h / 2 - reach;
				s->rows = 2 * (unsigned) reach;
			}
		} else {
			s->top = y;
			s->rows = h;
		}
		spriteLines(m, s);
	}
}

static void drawSprites(struct GpArm* m, unsigned line, unsigned depth) {
	unsigned const wrap = 0x3FF;
	for (unsigned k = 0; k < 8; k++) for (uint64_t on = m->spritesOn[depth][line][k]; on; on &= on - 1) {
		struct GpArmSprite const* const s = &m->sprites[depth][64 * k + (unsigned) __builtin_ctzll(on)];
		unsigned const w = s->w, h = s->h, attr = s->attr;
		bool const blend = attr & 0x4000;
		if (s->tilted) {
			drawSprite25(m, line, &m->s.ppu[0x2000 / 4 + 4 * s->n], reg(m, P_SPRITE_CTRL), s->at, w, h, s->bpp, s->bytesPerRow,
			             attr, s->base, s->level, s->format);
			continue;
		}
		if (s->zoom) {
			drawTurned(m, line, s->x + (int) w / 2, s->y + (int) h / 2, s->turn, s->zoom, s->at, w, h, s->bpp, s->bytesPerRow,
			           attr, s->base, s->level, s->format);
			continue;
		}
		unsigned const row = (line - (unsigned) s->y) & wrap;
		uint32_t const from = s->at + s->bytesPerRow * ((attr & 8) ? h - 1 - row : row);
		if (!s->format) {
			strip(m, (int) ((unsigned) s->x & wrap), w, from, s->bpp, attr & 4, s->base, blend, s->level, wrap);
			continue;
		}
		directSprite(m, (unsigned) s->x, w, from, attr & 4, s->format, s->base, blend, s->level);
	}
}

static void composeLine(struct GpArm* m, unsigned line) {
	memset(m->line, 0, m->lineWidth * sizeof *m->line);
	for (unsigned depth = 0; depth < 4; depth++) {
		for (unsigned layer = 0; layer < 4; layer++) drawLayer(m, line, depth, layer);
		drawSprites(m, line, depth);
	}
}

static inline uint16_t rgb565(uint16_t c) {
	unsigned const r = c >> 10 & 31, g = c >> 5 & 31, b = c & 31;
	return (uint16_t) (r << 11 | g << 6 | (g >> 4) << 5 | b);
}

// 32 pairs of the line's pixels in YUV, again in steps that each do one simple thing
static void yuvOf(uint16_t const* restrict line, uint8_t* restrict to, uint8_t const* order, unsigned sign) {
	int16_t r[2][YUV_PAIRS], g[2][YUV_PAIRS], b[2][YUV_PAIRS];
	uint8_t made[4][YUV_PAIRS];
	uint16_t half[2][YUV_PAIRS];
	for (unsigned i = 0; i < YUV_PAIRS; i++) half[0][i] = line[2 * i], half[1][i] = line[2 * i + 1];
	for (unsigned k = 0; k < 2; k++) {
		for (unsigned i = 0; i < YUV_PAIRS; i++) {   // (five bits to eight: times 255 over 31)
			uint16_t const c = half[k][i];
			r[k][i] = (int16_t) ((uint16_t) ((c >> 10 & 31) * 1053) >> 7);
			g[k][i] = (int16_t) ((uint16_t) ((c >> 5 & 31) * 1053) >> 7);
			b[k][i] = (int16_t) ((uint16_t) ((c & 31) * 1053) >> 7);
		}
		for (unsigned i = 0; i < YUV_PAIRS; i++) made[k][i] = (uint8_t) ((77 * r[k][i] + 150 * g[k][i] + 29 * b[k][i] + 128) >> 8);   // (255 at the most)
	}
	for (unsigned i = 0; i < YUV_PAIRS; i++) {
		int const rr = r[0][i] + r[1][i], gg = g[0][i] + g[1][i], bb = b[0][i] + b[1][i];
		int const u = (-43 * rr - 85 * gg + 128 * bb) / 512 + 128, v = (128 * rr - 107 * gg - 21 * bb) / 512 + 128;
		made[2][i] = (uint8_t) ((u < 0 ? 0 : u > 255 ? 255 : u) ^ (int) sign);
		made[3][i] = (uint8_t) ((v < 0 ? 0 : v > 255 ? 255 : v) ^ (int) sign);
	}
	uint8_t by[4][YUV_PAIRS];   // whose turn each byte is
	for (unsigned i = 0; i < 4; i++) memcpy(by[order[i]], made[i], YUV_PAIRS);
	for (unsigned i = 0; i < YUV_PAIRS; i++) to[4 * i] = by[0][i], to[4 * i + 1] = by[1][i], to[4 * i + 2] = by[2][i], to[4 * i + 3] = by[3][i];
}

static void writeYuvLine(struct GpArm* m, uint32_t at, unsigned w) {
	uint8_t const* const order = yuvOrder[reg(m, P_ENABLE) >> 20 & 3];
	unsigned const sign = (reg(m, P_ENABLE) >> 22 & 1) * 0x80;
	uint8_t* const p = (uint8_t*) (uintptr_t) rowBytes(m, at, w * 2);
	unsigned const pairs = w / 2;
	for (unsigned i = 0; i < pairs; i += YUV_PAIRS) {
		unsigned const n = pairs - i < YUV_PAIRS ? pairs - i : YUV_PAIRS;
		uint16_t in[2 * YUV_PAIRS] = { 0 };
		uint8_t out[4 * YUV_PAIRS];
		memcpy(in, m->line + 2 * i, 4 * n);
		yuvOf(in, out, order, sign);
		if (p) memcpy(p + 4 * i, out, 4 * n);
		else for (unsigned k = 0; k < 4 * n; k++) m->sdram[(at + 4 * i + k) & (GPARM_SDRAM - 1)] = out[k];
	}
}

// FB go: the frame drawn into the buffer at FBO, all at once; in interlaced VGA one field of it, the even
// lines and the odd ones in turn (bit 14 of the go register set after the even ones)
void gpArmPpuDraw(struct GpArm* m) {
	unsigned w, h, first = 0, step = 1;
	gpArmPpuSize(m, &w, &h);
	m->lineWidth = w;
	m->lineHeight = h;
	if ((reg(m, P_ENABLE) & 0x30) == 0x10) {
		m->s.ppu[P_GO / 4] ^= 0x4000;
		first = (reg(m, P_GO) & 0x4000) ? 0 : 1;
		step = 2;
	} else {
		m->s.ppu[P_GO / 4] &= ~0x4000u;
	}
	bool const yuv = yuvBuffer(m);
	uint32_t const to = reg(m, P_FBO);
	readSprites(m);
	for (unsigned line = first; line < h; line += step) {
		composeLine(m, line);
		uint32_t const at = to + line * w * 2;
		if (at + w * 2 > 0x10000000) break;
		gpArmWrote(m, at, w * 2);
		if (yuv) {
			writeYuvLine(m, at, w);
			continue;
		}
		uint8_t* const p = (uint8_t*) (uintptr_t) wholeRow(m, at, w * 2);
		if (p) {
			uint16_t made[GPARM_LINE_MAX];
			for (unsigned x = 0; x < w; x++) made[x] = rgb565(m->line[x]);
			memcpy(p, made, w * 2);
			continue;
		}
		for (unsigned x = 0; x < w; x++) {
			uint16_t const c = rgb565(m->line[x]);
			m->sdram[(at + 2 * x) & (GPARM_SDRAM - 1)] = (uint8_t) c;
			m->sdram[(at + 2 * x + 1) & (GPARM_SDRAM - 1)] = (uint8_t) (c >> 8);
		}
	}
}

static inline __attribute__((always_inline)) uint32_t faded(uint16_t c565, int fade) {
	int const r = c565 >> 11, g = c565 >> 5 & 63, b = c565 & 31;
	int const r8 = (r << 3 | r >> 2) - fade, g8 = (g << 2 | g >> 4) - fade, b8 = (b << 3 | b >> 2) - fade;
	return (uint32_t) (r8 > 0 ? r8 : 0) << 16 | (uint32_t) (g8 > 0 ? g8 : 0) << 8 | (uint32_t) (b8 > 0 ? b8 : 0);
}

static uint32_t rgb888(const struct GpArm* m, uint16_t c565) { return faded(c565, (int) (reg(m, P_FADE) & 0xFF)); }

// A row of RGB565 as the picture has it
static void fadedRow(const struct GpArm* m, uint32_t* restrict to, uint8_t const* restrict from, unsigned w) {
	int const fade = (int) (reg(m, P_FADE) & 0xFF);
	for (unsigned x = 0; x < w; x++) {
		uint16_t c;
		memcpy(&c, from + 2 * x, 2);
		to[x] = faded(c, fade);
	}
}

// The picture the TV shows, at most 640 by 480 (wider or taller pictures are sampled down to it)
void gpArmPicture(struct GpArm* m, uint32_t* picture) {
	struct GpArmShown* const shown = m->shown;
	bool const same = shown->picture == picture;
	shown->picture = NULL;
	if (gpArmPanelShown(m)) {
		struct GpArmPanel const* const p = &m->s.panel;
		m->width = p->shownW;
		m->height = p->shownH;
		for (unsigned y = 0; y < p->shownH; y++) {
			uint16_t const* const row = p->pixels + (p->shownY + y) * GPARM_PANEL + p->shownX;
			fadedRow(m, picture + y * p->shownW, (uint8_t const*) row, p->shownW);
		}
		return;
	}
	unsigned w, h;
	gpArmPpuSize(m, &w, &h);
	bool const ppu = reg(m, P_ENABLE) & 1, tv = reg(m, P_TV_CTRL) & 1, tft = reg(m, P_TFT_CTRL) & 1;
	if (m->cortex) {   // the later chip's HDMI, which brings the buffer up to the TV's size itself
		m->width = w;
		m->height = h > PLUG_MAX_HEIGHT ? PLUG_MAX_HEIGHT : h;
		bool const on = reg(m, P_HDMI) & 1, yuv = yuvBuffer(m);
		int const fade = (int) (reg(m, P_FADE) & 0xFF);
		for (unsigned y = 0; y < m->height; y++) {
			uint32_t const row = reg(m, P_FBI) + y * w * 2;
			if (on && yuv) {
				readYuvRow(m, row, w, fade, picture + y * w);
				continue;
			}
			uint8_t const* const whole = on ? wholeRow(m, row, w * 2) : NULL;
			if (whole) {
				fadedRow(m, picture + y * w, whole, w);
				continue;
			}
			for (unsigned x = 0; x < w; x++) picture[y * w + x] = on ? rgb888(m, gfxHalf(m, row + x * 2)) : 0;
		}
		return;
	}
	if (!ppu && tft) {
		// The panel's own size, from its period registers (a size less 1), for a program that draws
		// without the picture unit
		unsigned const pw = (reg(m, 0x154) & 0x7FF) + 1, ph = (reg(m, 0x144) & 0x7FF) + 1;
		if (pw >= 64 && pw <= GPARM_LINE_MAX && ph >= 64 && ph <= 1024) {
			w = pw;
			h = ph;
		}
	}
	unsigned const outW = w > 640 ? 640 : w, outH = h > 480 ? 480 : h;
	m->width = outW;
	m->height = outH;
	if (!(tv || tft) || (!ppu && !tft)) {
		memset(picture, 0, outW * outH * sizeof *picture);
		return;
	}
	if (ppu && !(reg(m, P_ENABLE) & 0x80)) {   // line mode: drawn as shown
		m->lineWidth = w;
		m->lineHeight = h;
		readSprites(m);
		for (unsigned y = 0; y < outH; y++) {
			composeLine(m, y * h / outH);
			uint16_t made[GPARM_LINE_MAX];
			for (unsigned x = 0; x < outW; x++) made[x] = rgb565(m->line[outW == w ? x : x * w / outW]);
			fadedRow(m, picture + y * outW, (uint8_t const*) made, outW);
		}
		return;
	}
	uint32_t const from = tv ? reg(m, P_FBI) : reg(m, P_TFT_FBI);
	uint16_t column[640];   // where each pixel shown is in a wider row
	for (unsigned x = 0; x < outW; x++) column[x] = (uint16_t) (x * w / outW);
	// (pairs of YUV pixels are only a row's own bytes if its pixels are even and it starts on a pair)
	bool const keep = !m->turned && w <= GPARM_LINE_MAX && !(w & 1) && !(from & 3);
	uint32_t const enable = reg(m, P_ENABLE), fade = reg(m, P_FADE) & 0xFF;
	bool const still = keep && same && shown->enable == enable && shown->fade == fade && shown->w == w && shown->h == h && shown->ppu == ppu;
	if (keep) {
		shown->picture = picture;
		shown->enable = enable, shown->fade = fade, shown->w = w, shown->h = h, shown->ppu = ppu;
	}
	for (unsigned y = 0; y < outH; y++) {
		uint32_t const row = from + (y * h / outH) * w * 2;
		if (keep) {
			uint8_t const* const bytes = wholeRow(m, row, w * 2);
			if (!bytes) shown->picture = NULL;   // (the next picture is made whole)
			else if (still && !memcmp(shown->rows[y], bytes, w * 2)) continue;
			else memcpy(shown->rows[y], bytes, w * 2);
		}
		if (ppu && outW == w && yuvBuffer(m)) {
			readYuvRow(m, row, w, (int) (reg(m, P_FADE) & 0xFF), picture + y * outW);
			continue;
		}
		uint8_t const* const whole = outW == w && !(ppu && yuvBuffer(m)) ? wholeRow(m, row, w * 2) : NULL;
		if (whole) {
			fadedRow(m, picture + y * outW, whole, w);
			continue;
		}
		uint8_t const* const wide = outW == w || (ppu && yuvBuffer(m)) ? NULL : wholeRow(m, row, w * 2);
		if (wide) {
			uint16_t made[640];
			unsigned x = 0;
			for (; x + 4 <= outW; x += 4) {   // (four on their way at once)
				uint16_t four[4];
				memcpy(&four[0], wide + 2 * column[x], 2), memcpy(&four[1], wide + 2 * column[x + 1], 2);
				memcpy(&four[2], wide + 2 * column[x + 2], 2), memcpy(&four[3], wide + 2 * column[x + 3], 2);
				memcpy(made + x, four, 8);
			}
			for (; x < outW; x++) memcpy(&made[x], wide + 2 * column[x], 2);
			fadedRow(m, picture + y * outW, (uint8_t const*) made, outW);
			continue;
		}
		for (unsigned x = 0; x < outW; x++) {
			unsigned const px = column[x];
			picture[y * outW + x] = ppu && yuvBuffer(m) ? readYuv(m, row, px, (int) (reg(m, P_FADE) & 0xFF)) : rgb888(m, gfxHalf(m, row + px * 2));
		}
	}
}
