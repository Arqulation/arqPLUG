/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "w90.h"

#include <string.h>

// The display unit at FFF04000 (docs/notes/w90.md). Four layers, each a bitmap or tiles, 0 in front, and 128 sprites among
// them. Bytes in tiles are the big end first in each word; a colour is 1:5:5:5 with the top bit set for none
enum {
	SRAM_LAYER_COLOURS = 0x3400, SRAM_SPRITE_COLOURS = 0x3600, SRAM_SPRITES = 0x3800, SRAM_MAPS = 0x6000, SPRITES = 128,
	NONE = 0x8000,
};

static uint32_t reg(struct W90* m, uint32_t a) {
	return *w90RegAt(m, 0xFFF04000 + a);
}

static uint32_t half(uint8_t const* p) {
	return p[0] | (uint32_t) p[1] << 8;
}

static uint8_t dram(const struct W90* m, uint32_t a) {
	return m->s.sdram[a & (W90_SDRAM - 1)];
}

static uint32_t layerPixel(struct W90* m, unsigned layer, unsigned x, unsigned y) {
	struct W90State const* const s = &m->s;
	uint32_t const r = 0x40 + 0x20 * layer, control = reg(m, r), base = reg(m, r + 8) << 8;
	uint32_t const wide = ((reg(m, r + 12) & 0xFF) + 1) * 8, high = ((reg(m, r + 16) & 0xFF) + 1) * 8;
	x = (x + reg(m, r + 20)) & 1023;
	y = (y + reg(m, r + 24)) & 1023;
	if (x >= wide || y >= high) return NONE;
	if (control & 0x400) {   // a bitmap
		uint32_t const i = y * wide + x;
		if (control & 0x200) return dram(m, base + 2 * i) | (uint32_t) dram(m, base + 2 * i + 1) << 8;
		return half(s->sram + SRAM_LAYER_COLOURS + 2 * dram(m, base + (i ^ 3)));
	}
	bool const deep = control & 1, large = control & 2;   // 256 colours, tiles of 16 by 16
	unsigned const side = large ? 16 : 8;
	uint32_t const map = SRAM_MAPS + ((reg(m, r + 4) & 0xFF) << 7) + 2 * (y / side * (wide / side) + x / side);
	uint32_t const entry = half(s->sram + (map & (W90_SRAM - 2))), turn = deep ? entry >> 13 : entry >> 9;
	x %= side;
	y %= side;
	if (turn & 1) y = side - 1 - y;
	if (turn & 2) x = side - 1 - x;
	uint32_t const i = (entry & (deep ? 0x1FFF : 0x1FF)) * side * side + y * side + x;
	unsigned colour;
	if (deep) colour = dram(m, base + (i ^ 3));
	else colour = (dram(m, base + (i / 2 ^ 3)) >> (i & 1 ? 0 : 4) & 15) | (entry >> 12) << 4;
	return half(s->sram + SRAM_LAYER_COLOURS + 2 * colour);
}

// The sine of an angle of 2048 to a turn, by a parabola and its square, near enough for a sprite: of 4096
static int32_t sine(unsigned at) {
	int32_t const t = (int32_t) (at & 1023), q = t * (1024 - t) / 64;   // 0 to 4096 to 0
	int32_t const v = (775 * q + 225 * (q * (q >> 4) >> 8)) / 1000;
	return at & 1024 ? -v : v;
}

static void drawSprite(struct W90* m, uint16_t line[W90_WIDTH * W90_HEIGHT], uint32_t w0, uint32_t w1) {
	struct W90State const* const s = &m->s;
	int const high = 8 << (w0 >> 10 & 3), wide = 8 << (w1 >> 22 & 3);
	int32_t const top = (int32_t) (w0 << 22) >> 22, left = (int32_t) (w0 << 6) >> 22;
	bool const deep = w1 >> 31, turned = w0 & 0x4000;
	uint32_t const tile = w1 & (deep ? 0xFFFF : 0x7FF), bank = w1 >> 11 & 15;
	int32_t xx = 4096, xy = 0, yx = 0, yy = 4096;
	if (turned) {
		uint8_t const* const p = s->sram + 0x3FF4 - 12 * (w1 >> 16 & 15);
		int32_t const sx = p[0] & 31, sy = p[2] & 31;
		unsigned const angle = half(p + 8) & 2047;
		if (!sx || !sy) return;
		int32_t const si = sine(angle), co = sine(angle + 512);
		xx = co * 31 / sx, xy = si * 31 / sx, yx = -si * 31 / sy, yy = co * 31 / sy;
	}
	for (int y = 0; y < high; y++) {
		if (top + y < 0 || top + y >= W90_HEIGHT) continue;
		for (int x = 0; x < wide; x++) {
			if (left + x < 0 || left + x >= W90_WIDTH) continue;
			int u = x, v = y;
			if (turned) {
				int32_t const dx = 2 * x + 1 - wide, dy = 2 * y + 1 - high;
				u = ((dx * xx + dy * xy) / 4096 + wide) >> 1;
				v = ((dx * yx + dy * yy) / 4096 + high) >> 1;
				if (u < 0 || u >= wide || v < 0 || v >= high) continue;
			} else {
				if (w0 & 0x1000) v = high - 1 - v;
				if (w0 & 0x2000) u = wide - 1 - u;
			}
			// The tiles lie in one sheet of lines 128 bytes long, a tile number 4 bytes along or 8 lines down
			uint32_t const i = (tile & 31) * 4 + ((tile >> 5) * 8 + (uint32_t) v) * 128 + (uint32_t) (deep ? u : u / 2);
			uint32_t const c0 = reg(m, 0xC0);
			uint8_t const b = s->sram[(SRAM_MAPS + ((c0 & 0xFF) << 8) + (i ^ 3)) & (W90_SRAM - 1)];
			unsigned const colour = deep ? b : (b >> (u & 1 ? 0 : 4) & 15) | bank << 4;
			uint32_t const c = half(s->sram + SRAM_SPRITE_COLOURS + 2 * colour);
			if (!(c & NONE)) line[(top + y) * W90_WIDTH + left + x] = (uint16_t) c;
		}
	}
}

void w90Compose(struct W90* m, uint32_t on) {
	uint16_t* const to = m->s.shown;
	memset(to, 0, sizeof m->s.shown);
	m->s.composed = true;
	for (int level = 3; level >= 0; level--) {
		if (on >> (8 + level) & 1) {
			for (unsigned y = 0; y < W90_HEIGHT; y++) for (unsigned x = 0; x < W90_WIDTH; x++) {
				uint32_t const c = layerPixel(m, (unsigned) level, x, y);
				if (!(c & NONE)) to[y * W90_WIDTH + x] = (uint16_t) c;
			}
		}
		if (!(on & 0x1000)) continue;
		for (int i = SPRITES - 1; i >= 0; i--) {
			uint8_t const* const p = m->s.sram + SRAM_SPRITES + 8 * i;
			uint32_t const w0 = half(p) | half(p + 2) << 16, w1 = half(p + 4) | half(p + 6) << 16;
			if ((w0 & 0x8000) && (int) (w1 >> 24 & 3) == level) drawSprite(m, to, w0, w1);
		}
	}
}
