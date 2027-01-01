/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "book.h"
#include "beena.h"
#include "sets.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

enum { HALF = BEENA_WIDTH / 2, TALL = BEENA_HEIGHT, BLANK = 0xE8E4D8, SMALL_X = 240, SMALL_Y = 160 };

struct BeenaBook {
	char* path;
	pthread_t thread;
	bool started;
	unsigned asked;                          // the opening the thread has or had, and one more; 0 for none
	atomic_bool done;
	uint32_t pages[BEENA_WIDTH * TALL];      // the thread's until done
	const struct PlugReader* reader;         // these are its cards, not pages
	unsigned width, height;                  // a card's picture
	uint32_t small[SMALL_X * SMALL_Y];
};

// A PNG of 8-bit colour, averaged down into half of pages
struct Png {
	const uint8_t* at;
	const uint8_t* end;
	uint32_t width, height;
	unsigned depth;                          // bytes a pixel
};

static uint32_t be32(const uint8_t* p) { return (uint32_t) p[0] << 24 | (uint32_t) (p[1] << 16 | p[2] << 8 | p[3]); }

static void unfilter(uint8_t* row, const uint8_t* above, size_t n, unsigned depth, unsigned how) {
	for (size_t i = 0; i < n; i++) {
		int const a = i >= depth ? row[i - depth] : 0, b = above[i], c = i >= depth ? above[i - depth] : 0;
		switch (how) {
		case 1: row[i] = (uint8_t) (row[i] + a); break;
		case 2: row[i] = (uint8_t) (row[i] + b); break;
		case 3: row[i] = (uint8_t) (row[i] + (a + b) / 2); break;
		case 4: {
			int const p = a + b - c, da = abs(p - a), db = abs(p - b), dc = abs(p - c);
			row[i] = (uint8_t) (row[i] + (da <= db && da <= dc ? a : db <= dc ? b : c));
			break;
		}
		default: return;
		}
	}
}

static void decode(const uint8_t* data, size_t size, uint32_t* to, unsigned wide, unsigned tall) {
	static uint8_t const sign[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
	if (size < 45 || memcmp(data, sign, 8) || memcmp(data + 12, "IHDR", 4)) return;
	struct Png png = { data + 33, data + size, be32(data + 16), be32(data + 20), data[25] == 2 ? 3 : 4 };
	if (data[24] != 8 || (data[25] != 2 && data[25] != 6) || data[28] || png.width < wide || png.height < tall || png.width > 16384 || png.height > 16384) return;
	size_t const n = (size_t) png.width * png.depth;
	uint8_t* const rows = calloc(2, n + 1);
	uint32_t (*const sums)[4] = calloc(wide, sizeof *sums);
	uint16_t* const column = malloc(png.width * sizeof *column);
	z_stream z;
	memset(&z, 0, sizeof z);
	if (rows && sums && column && inflateInit(&z) == Z_OK) {
		for (uint32_t x = 0; x < png.width; x++) column[x] = (uint16_t) ((uint64_t) x * wide / png.width);
		uint8_t* row = rows;
		uint8_t* above = rows + n + 1;
		uint32_t y = 0;
		for (; y < png.height; y++) {
			z.next_out = row;
			z.avail_out = (uInt) (n + 1);
			while (z.avail_out) {
				while (!z.avail_in) {        // the next piece
					if (png.end - png.at < 12) break;
					uint32_t const length = be32(png.at);
					bool const mine = !memcmp(png.at + 4, "IDAT", 4);
					if (length > (size_t) (png.end - png.at) - 12) break;
					if (mine) z.next_in = (Bytef*) (uintptr_t) (png.at + 8), z.avail_in = length;
					png.at += length + 12;
				}
				if (!z.avail_in) break;
				int const r = inflate(&z, Z_NO_FLUSH);
				if (r != Z_OK && r != Z_BUF_ERROR) break;
			}
			if (z.avail_out) break;
			unfilter(row + 1, above + 1, n, png.depth, row[0]);
			const uint8_t* p = row + 1;
			for (uint32_t x = 0; x < png.width; x++, p += png.depth) {
				uint32_t* const s = sums[column[x]];
				s[0] += p[0], s[1] += p[1], s[2] += p[2], s[3]++;
			}
			uint32_t const line = (uint32_t) ((uint64_t) y * tall / png.height);
			if (y + 1 == png.height || (uint64_t) (y + 1) * tall / png.height != line) {
				for (unsigned x = 0; x < wide; x++) {
					const uint32_t* const s = sums[x];
					if (s[3]) to[line * BEENA_WIDTH + x] = s[0] / s[3] << 16 | s[1] / s[3] << 8 | s[2] / s[3];
				}
				memset(sums, 0, wide * sizeof *sums);
			}
			uint8_t* const t = row;
			row = above;
			above = t;
		}
		inflateEnd(&z);
	}
	free(column);
	free(sums);
	free(rows);
}

static void loadCard(struct BeenaBook* b, uint32_t crc) {
	size_t size;
	uint8_t* const data = crc ? plugFile(b->path, crc, &size) : NULL;
	for (size_t i = 0; i < sizeof b->pages / sizeof *b->pages; i++) b->pages[i] = BLANK;
	b->width = 480;
	b->height = 330;
	if (data && size > 45) {
		uint32_t const w = be32(data + 16), h = be32(data + 20);
		if (w && h && h < w * 8ull) b->height = (unsigned) ((uint64_t) h * b->width / w);
		if (b->height > 440) b->width = b->width * 440 / b->height, b->height = 440;
		decode(data, size, b->pages, b->width, b->height);
	}
	free(data);
}

static void* load(void* v) {
	struct BeenaBook* const b = v;
	unsigned const opening = b->asked - 1;
	if (b->reader) {
		loadCard(b, plugCards[b->reader->first + opening].picture);
		atomic_store(&b->done, true);
		return NULL;
	}
	for (size_t i = 0; i < sizeof b->pages / sizeof *b->pages; i++) b->pages[i] = BLANK;
	for (unsigned side = 0; side < 2; side++) {
		if (!opening && !side) continue;     // the cover has nothing beside it
		size_t size;
		uint8_t* const data = plugPicture(b->path, opening * 2 + side - 1, &size);
		if (data) decode(data, size, b->pages + side * HALF, HALF, TALL);
		free(data);
	}
	atomic_store(&b->done, true);
	return NULL;
}

struct BeenaBook* beenaBookOpen(const char* path, const struct PlugReader* reader) {
	if (!reader && !plugPicture(path, 0, NULL)) return NULL;
	struct BeenaBook* const b = calloc(1, sizeof *b);
	if (b && !(b->path = strdup(path))) {
		free(b);
		return NULL;
	}
	if (b) b->reader = reader;
	return b;
}

void beenaBookWait(struct BeenaBook* b) {
	if (b->started) pthread_join(b->thread, NULL);
	b->started = false;
}

void beenaBookClose(struct BeenaBook* b) {
	if (!b) return;
	beenaBookWait(b);
	free(b->path);
	free(b);
}

// Whether these pages, or this card, are there; has them fetched if not
static bool have(struct BeenaBook* b, unsigned which) {
	if (b->started && atomic_load(&b->done)) beenaBookWait(b);
	if (!b->started && b->asked != which + 1) {
		b->asked = which + 1;
		atomic_store(&b->done, false);
		b->started = !pthread_create(&b->thread, NULL, load, b);
		if (!b->started) b->asked = 0;
	}
	return !b->started && b->asked == which + 1;
}

// A number in white on black, its digits 3 by 5 dots
static void number(unsigned n, unsigned left, unsigned top, unsigned dot, uint32_t* picture, unsigned width) {
	static uint16_t const digits[10] = { 0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF };
	unsigned const count = n > 99 ? 3 : n > 9 ? 2 : 1;
	for (unsigned y = 0; y < 7 * dot; y++) {
		for (unsigned x = 0; x < (4 * count + 1) * dot; x++) {
			unsigned const row = y / dot, column = x / dot, at = column / 4;
			unsigned digit = n;
			for (unsigned i = at + 1; i < count; i++) digit /= 10;
			bool const on = row > 0 && row < 6 && column % 4 && digits[digit % 10] >> (14 - (row - 1) * 3 - (column % 4 - 1)) & 1;
			picture[(top + y) * width + left + x] = on ? 0xFFFFFF : 0x101010;
		}
	}
}

void beenaCardDraw(struct BeenaBook* b, unsigned card, bool reading, uint32_t* picture, unsigned width, unsigned height) {
	bool const ready = have(b, card);
	unsigned const scale = BEENA_WIDTH / width, w = (ready ? b->width : 480) / scale, h = (ready ? b->height : 330) / scale;
	unsigned const left = (width - w) / 2, top = reading ? 0 : (height - h) / 2;   // (up as it goes through)
	for (unsigned v = 0; v < h; v++) {
		for (unsigned u = 0; u < w; u++) picture[(top + v) * width + left + u] = ready ? b->pages[v * scale * BEENA_WIDTH + u * scale] : BLANK;
	}
	number(card + 1, left + 8 / scale, top + 8 / scale, 4 / scale, picture, width);
}

static void mix(uint32_t* p, uint32_t v) { *p = (*p >> 1 & 0x7F7F7F) + (v >> 1 & 0x7F7F7F); }

void beenaPenDraw(int x, int y, bool down, uint32_t* picture, unsigned width, unsigned height) {
	unsigned const scale = BEENA_WIDTH / width;
	int const px = (x + 32768) * (int) width / 65536, py = (y + 32768) * (int) height / 65536;
	// The pen: a ring, filled while it presses
	int const size = 14 / (int) scale;
	for (int v = -size; v <= size; v++) {
		for (int u = -size; u <= size; u++) {
			int const r = u * u + v * v, qx = px + u, qy = py + v;
			if (r > size * size || qx < 0 || qy < 0 || qx >= (int) width || qy >= (int) height) continue;
			uint32_t* const p = picture + qy * (int) width + qx;
			if (r >= (size - 3) * (size - 3)) *p = 0xE02020;
			else if (r >= (size - 5) * (size - 5)) *p = 0xFFFFFF;
			else if (down) mix(p, 0xE02020);
		}
	}
}

void beenaBookDraw(struct BeenaBook* b, unsigned opening, int x, int y, bool down, uint32_t* picture, unsigned width, unsigned height) {
	bool const ready = have(b, opening);
	unsigned const scale = BEENA_WIDTH / width;
	for (unsigned v = 0; v < SMALL_Y; v++) {
		for (unsigned u = 0; u < SMALL_X; u++) b->small[v * SMALL_X + u] = picture[v * height / SMALL_Y * width + u * width / SMALL_X];
	}
	for (unsigned v = 0; v < height; v++) {
		for (unsigned u = 0; u < width; u++) picture[v * width + u] = ready ? b->pages[v * scale * BEENA_WIDTH + u * scale] : BLANK;
	}
	int const px = (x + 32768) * (int) width / 65536, py = (y + 32768) * (int) height / 65536;
	// The television's picture, in the corner away from the pen
	unsigned const sx = SMALL_X / scale, sy = SMALL_Y / scale, edge = 8 / scale, left = px < (int) width / 2 ? width - sx - edge : edge;
	unsigned const top = py < (int) height / 2 ? height - sy - edge : edge;
	for (unsigned v = 0; v < sy; v++) {
		for (unsigned u = 0; u < sx; u++) picture[(top + v) * width + left + u] = b->small[v * scale * SMALL_X + u * scale];
	}
	beenaPenDraw(x, y, down, picture, width, height);
}
