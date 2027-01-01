/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "beena.h"

#include <string.h>

// The picture, a line at a time: 704x480, or 352x240 with 0x40000010's bit 9 clear. Two layers of 64x64 tiles, each 16x16
// of a byte a pixel, 0 for clear; the screen starts ten tiles right and two down in them

enum { TILES = 0x100000, SPRITE_TILES = 0x180000, MAP_FRONT = 0xC8000, MAP_BACK = 0xCA000, SCROLL_X = 0xC6000, BITMAP_END = 0xC6000 };

static uint32_t rgb(uint32_t v) {
	uint32_t const r = v & 31, g = v >> 5 & 31, b = v >> 10 & 31;
	return (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
}

void beenaColour(struct Beena* m, unsigned n) {
	m->s.colours[n] = rgb(beenaGet16(m->s.palette + n * 2));
}

static int signed10(uint32_t v) { return (int) ((v & 0x3FF) ^ 0x200) - 0x200; }

// A layer's line, its tiles that go over the sprites or the others
static void layer(const struct Beena* m, uint32_t* out, unsigned line, bool back, bool over) {
	uint32_t const control = beenaGet32(m->s.video + 0x10);
	const uint8_t* const map = m->ram + (back ? MAP_BACK : MAP_FRONT);
	unsigned const pair = back ? 2 : 0;
	unsigned const row = (control & 0x30) == 0x30 ? line : control & 0x20 ? line / 16 : 0;
	int const moveX = signed10(beenaGet16(m->ram + SCROLL_X + row * 4 + pair));
	unsigned const startX = (unsigned) (moveX + 160) & 1023;
	for (int x = -(int) (startX & 15); x < (int) m->width; x += 16) {
		unsigned const column = control & 0x40 && x > 0 ? (unsigned) x / 16 : 0;
		uint32_t const moveY = beenaGet16(m->s.scrollY + column * 4 + pair);
		unsigned const y = (line + 32 - (unsigned) signed10(moveY)) & 1023;
		uint32_t const tile = beenaGet16(map + (y / 16 * 64 + ((startX + (unsigned) (x + 16)) / 16 - 1) % 64) * 2);
		if (((tile & 0x4000) != 0) != over) continue;
		const uint8_t* const pixels = m->ram + (tile & 0x800 ? SPRITE_TILES : TILES) + (tile & 0x7FF) * 256 +
			(tile & 0x2000 ? 15 - (y & 15) : y & 15) * 16;
		unsigned const flip = tile & 0x1000 ? 15 : 0;
		for (int i = x < 0 ? -x : 0; i < 16 && x + i < (int) m->width; i++) {
			uint8_t const p = pixels[(unsigned) i ^ flip];
			if (p) out[x + i] = m->s.colours[p];
		}
	}
}

// 128 sprites, the first on top, of up to 4x4 tiles. The second halfword's low byte is 0 for one under the layers' raised tiles
static void sprites(const struct Beena* m, uint32_t* out, unsigned line, bool over) {
	for (int n = 127; n >= 0; n--) {
		const uint8_t* const e = m->s.sprites + n * 8;
		if ((e[3] != 0) != over) continue;
		uint32_t const place = beenaGet32(e), shape = beenaGet16(e + 4);
		if (!(shape & 0x7FF) && !(place & 0x7FF7FF00)) continue;
		int const y = (int) line - ((int) (place >> 20 & 0x7FF) - 128), x = (int) (place >> 8 & 0x7FF) - 128;
		int const width = (int) ((shape >> 12 & 3) + 1) * 16, height = (int) ((shape >> 14) + 1) * 16;
		if (y < 0 || y >= height || x >= (int) m->width || x + width <= 0) continue;
		int const v = place & 0x80000000 ? height - 1 - y : y;
		for (int i = x < 0 ? -x : 0; i < width && x + i < (int) m->width; i++) {
			int const u = place & 0x80000 ? width - 1 - i : i;
			unsigned const tile = ((shape & 0x7FF) + (unsigned) (v / 16 * (width / 16) + u / 16)) & 0x7FF;
			uint8_t const p = m->ram[SPRITE_TILES + tile * 256 + (unsigned) (v & 15) * 16 + (unsigned) (u & 15)];
			if (p) out[x + i] = m->s.colours[p];
		}
	}
}

static void bitmap(const struct Beena* m, uint32_t* out, unsigned line) {
	uint32_t const control = beenaGet32(m->s.video + 0x20), from = beenaGet32(m->s.video + 0x24);
	uint32_t const at = beenaGet32(m->s.video + 0x28), size = beenaGet32(m->s.video + 0x2C);
	unsigned const stride = (control >> 8 & 0xFF) * 16, y = line - (at >> 16 & 0x3FF), x0 = at & 0x3FF;
	if (y >= (size >> 16 & 0x3FF) || y >= (control >> 16 & 0xFF) * 16) return;
	unsigned const width = (size & 0x3FF) < stride ? size & 0x3FF : stride;
	size_t place = (((from >> 16 & 0x3FF) + y) * (size_t) stride + (from & 0x3FF)) * 2;
	for (unsigned x = x0; x < x0 + width && x < m->width && place + 1 < BITMAP_END; x++, place += 2) {
		uint32_t const v = beenaGet16(m->ram + place);
		if (v) out[x] = rgb(v);
	}
}

// Each colour's level: 0 as it is to 31 white, and from 32 black to 63 as it is
static void fade(const struct Beena* m, uint32_t* out) {
	uint32_t const steps = beenaGet32(m->s.video + 0x30);
	unsigned const step[3] = { steps & 63, steps >> 8 & 63, steps >> 16 & 63 };
	if ((step[0] == 0 || step[0] == 63) && (step[1] == 0 || step[1] == 63) && (step[2] == 0 || step[2] == 63)) return;
	for (unsigned x = 0; x < m->width; x++) {
		uint32_t v = 0;
		for (int c = 0; c < 3; c++) {
			unsigned const p = out[x] >> (16 - c * 8) & 255, n = step[c];
			v = v << 8 | (n < 32 ? p + (255 - p) * n / 31 : p * (n - 32) / 31);
		}
		out[x] = v;
	}
}

void beenaLine(struct Beena* m, unsigned line) {
	uint32_t const control = beenaGet32(m->s.video + 0x10), plane = beenaGet32(m->s.video + 0x20);
	uint32_t* const out = m->picture + line * m->width;
	for (unsigned x = 0; x < m->width; x++) out[x] = m->s.colours[0];
	if (control & 1) {
		// The bitmap's place, from the front: 0 and 1 by its own bit 4 also over their sprites
		unsigned const depth = (control >> 12 & 3) * 2 - (plane & 0x10 && !(control & 0x2000) ? 1 : 0);
		bool const shown = plane & 1, back = control & 4, front = control & 2;
		if (shown && depth == 6) bitmap(m, out, line);
		if (back) layer(m, out, line, true, false);
		if (shown && depth == 4) bitmap(m, out, line);
		if (front) layer(m, out, line, false, false);
		if (shown && depth == 2) bitmap(m, out, line);
		sprites(m, out, line, false);
		if (back) layer(m, out, line, true, true);
		if (shown && depth == 0) bitmap(m, out, line);
		if (front) layer(m, out, line, false, true);
		if (shown && depth == 1) bitmap(m, out, line);
		sprites(m, out, line, true);
		if (shown && depth == ~0u) bitmap(m, out, line);
	}
	fade(m, out);
}
