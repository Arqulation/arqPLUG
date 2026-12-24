/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gparm.h"

#include <stdio.h>
#include <string.h>

// The picture unit at D0500000: the GPL16250's (four tile layers, sprites), its registers a 32-bit word
// each, its maps and graphics anywhere in SDRAM by byte address. Its own RAM (four palette banks of
// 512 colours at +0x1000, two to a word; sprites at +0x2000, 16 bytes each; their extra words at
// +0x6000) is filled by its DMA from SDRAM. In frame mode it draws a frame into the buffer at FBO when told to, and the TV
// shows the buffer at FBI (RGB565); in line mode the TV shows what it draws as it goes.

enum {
	P_BLEND = 0xA8, P_FADE = 0xC0, P_PAL_CTRL = 0xE8, P_TV_CTRL = 0xF0, P_SPRITE_CTRL = 0x108, P_TFT_CTRL = 0x140,
	P_FBI = 0x1E0, P_FBO = 0x1E8, P_ENABLE = 0x1FC, P_TFT_FBI = 0x33C, P_FREE_SIZE = 0x36C,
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
	return a < 0x10000000 ? m->sdram[a & (GPARM_SDRAM - 1)] : 0;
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
	if (free & 0x80000000) {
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

static uint16_t rgbMix(uint16_t under, uint16_t over, unsigned level) {
	uint16_t r = 0;
	for (unsigned shift = 0; shift < 15; shift += 5) {
		unsigned const a = under >> shift & 31, b = over >> shift & 31;
		r |= (uint16_t) ((((32 - level) * a + level * b) >> 5) << shift);
	}
	return r;
}

// A row of a tile or sprite: w pixels of bpp bits from the byte at addr on, top bit first, onto the line
// from x on (wrapping at wrap), through the palette from base
static void strip(struct GpArm* m, int x, unsigned w, uint32_t addr, unsigned bpp, bool flipX, unsigned base,
                  bool blend, unsigned level, unsigned wrap) {
	uint32_t bits = 0;
	unsigned have = 0;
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
		uint16_t const rgb = (uint16_t) (m->s.ppu[0x1000 / 4 + i / 2] >> (i & 1) * 16);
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

static bool debugOnce(struct GpArm* m, unsigned what) {
	if (!m->debug || (m->warned & (1u << what))) return false;
	m->warned |= 1u << what;
	return true;
}

static void drawLayer(struct GpArm* m, unsigned line, unsigned depth, unsigned layer) {
	uint32_t const attr = reg(m, layerAttr[layer]), ctrl = reg(m, layerAttr[layer] + 4);
	if (!(ctrl & 8) || (attr >> 12 & 3) != depth) return;
	uint32_t const xpos = reg(m, layerX[layer]), ypos = reg(m, layerX[layer] + 4);
	uint32_t const numbers = reg(m, layerAttr[layer] + 8), attrs = reg(m, layerAttr[layer] + 12);
	uint32_t const segment = reg(m, layerSegment[layer]);
	unsigned const bpp = ((attr & 3) + 1) * 2;
	unsigned const bank = (attr >> 22 & 3) * 512;
	if (ctrl & 1) {
		if (debugOnce(m, layer)) fprintf(stderr, "gp: text%u bitmap mode, ctrl %08x attr %08x (not drawn)\n", layer + 1, ctrl, attr);
		return;
	}
	unsigned const size = attr >> 14 & 7;
	unsigned const wide = 512u << (size / 2), high = 256u << ((size + 1) / 2);
	unsigned const tileW = 8u << (attr >> 4 & 3), tileH = 8u << (attr >> 6 & 3);
	unsigned const across = wide / tileW, bytesPerRow = bpp * tileW / 8;
	bool const direct = reg(m, P_ENABLE) & 4;
	unsigned const bytesPerTile = direct ? 16 : bytesPerRow * tileH;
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

static void drawSprites(struct GpArm* m, unsigned line, unsigned depth) {
	uint32_t const ctrl = reg(m, P_SPRITE_CTRL);
	if (!(ctrl & 1)) return;
	uint32_t const segment = reg(m, P_SPRITE_SEGMENT);
	unsigned const count = (ctrl >> 8 & 0xFF) ? (ctrl >> 8 & 0xFF) * 4 : 1024;
	unsigned const wrap = 0x3FF;
	for (unsigned n = 0; n < count; n++) {
		uint32_t const w0 = m->s.ppu[0x2000 / 4 + 4 * n], w1 = m->s.ppu[0x2000 / 4 + 4 * n + 1];
		uint32_t const w2 = m->s.ppu[0x2000 / 4 + 4 * n + 2];
		unsigned const attr = w1 >> 16, extra = w2 & 0xFFFF;
		uint32_t tile = (w0 & 0xFFFF) | (uint32_t) (extra & 0x7F) << 16;
		if (!tile || (attr >> 12 & 3) != depth) continue;
		unsigned const w = 8u << (attr >> 4 & 3), h = 8u << (attr >> 6 & 3);
		int x = (int) (w0 >> 16 & 0x3FF), y = (int) (w1 & 0x3FF);
		x = x >= 0x200 ? x - 0x400 : x;
		y = y >= 0x200 ? y - 0x400 : y;
		if (!(ctrl & 2)) {   // from the centre of the screen, Y up
			x = (int) m->lineWidth / 2 + x - (int) w / 2;
			y = (int) m->lineHeight / 2 - y - (int) h / 2;
		}
		unsigned const row = (line - (unsigned) y) & wrap;
		if (row >= h) continue;
		unsigned const bpp = ((attr & 3) + 1) * 2, bytesPerRow = bpp * w / 8;
		unsigned const bytesPerTile = (ctrl & 0x10) ? 16 : bytesPerRow * h;
		// The bank from attribute bit 15 and the extra word's bit 7; the upper half of it with palette
		// control bit 0
		unsigned base = ((attr & 0x0F00) >> 4) >> bpp << bpp;
		if (reg(m, P_PAL_CTRL) & 1) base |= 0x100;
		base |= ((attr >> 15 & 1) << 1 | (extra >> 7 & 1)) * 512;
		unsigned const level = ((extra >> 8 & 0x3F) + 1) / 2;
		unsigned const r = (attr & 8) ? h - 1 - row : row;
		strip(m, (int) ((unsigned) x & wrap), w, segment + bytesPerTile * tile + bytesPerRow * r, bpp, attr & 4, base,
		      attr & 0x4000, level, wrap);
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

// FB go: the frame drawn into the buffer at FBO, all at once
void gpArmPpuDraw(struct GpArm* m) {
	unsigned w, h;
	gpArmPpuSize(m, &w, &h);
	m->lineWidth = w;
	m->lineHeight = h;
	uint32_t const to = reg(m, P_FBO);
	for (unsigned line = 0; line < h; line++) {
		composeLine(m, line);
		uint32_t const at = to + line * w * 2;
		if (at + w * 2 > 0x10000000) break;
		for (unsigned x = 0; x < w; x++) {
			uint16_t const c = rgb565(m->line[x]);
			m->sdram[(at + 2 * x) & (GPARM_SDRAM - 1)] = (uint8_t) c;
			m->sdram[(at + 2 * x + 1) & (GPARM_SDRAM - 1)] = (uint8_t) (c >> 8);
		}
	}
}

static uint32_t rgb888(const struct GpArm* m, uint16_t c565) {
	unsigned const r = c565 >> 11, g = c565 >> 5 & 63, b = c565 & 31;
	int ch[3] = { (int) (r << 3 | r >> 2), (int) (g << 2 | g >> 4), (int) (b << 3 | b >> 2) };
	int const fade = (int) (reg(m, P_FADE) & 0xFF);
	for (int i = 0; i < 3; i++) ch[i] = ch[i] > fade ? ch[i] - fade : 0;
	return (uint32_t) ch[0] << 16 | (uint32_t) ch[1] << 8 | (uint32_t) ch[2];
}

// The picture the TV shows, at most 640 by 480 (wider or taller pictures are sampled down to it)
void gpArmPicture(struct GpArm* m, uint32_t* picture) {
	unsigned w, h;
	gpArmPpuSize(m, &w, &h);
	bool const ppu = reg(m, P_ENABLE) & 1, tv = reg(m, P_TV_CTRL) & 1, tft = reg(m, P_TFT_CTRL) & 1;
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
		for (unsigned y = 0; y < outH; y++) {
			composeLine(m, y * h / outH);
			for (unsigned x = 0; x < outW; x++) picture[y * outW + x] = rgb888(m, rgb565(m->line[x * w / outW]));
		}
		return;
	}
	uint32_t const from = tv ? reg(m, P_FBI) : reg(m, P_TFT_FBI);
	for (unsigned y = 0; y < outH; y++) {
		uint32_t const row = from + (y * h / outH) * w * 2;
		for (unsigned x = 0; x < outW; x++) picture[y * outW + x] = rgb888(m, gfxHalf(m, row + (x * w / outW) * 2));
	}
}
