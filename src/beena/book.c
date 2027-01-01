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
	uint32_t shown[BEENA_WIDTH * BEENA_HEIGHT];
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

static void decode(const uint8_t* data, size_t size, uint32_t* to) {
	static uint8_t const sign[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
	if (size < 45 || memcmp(data, sign, 8) || memcmp(data + 12, "IHDR", 4)) return;
	struct Png png = { data + 33, data + size, be32(data + 16), be32(data + 20), data[25] == 2 ? 3 : 4 };
	if (data[24] != 8 || (data[25] != 2 && data[25] != 6) || data[28] || png.width < HALF || png.height < TALL || png.width > 16384 || png.height > 16384) return;
	size_t const n = (size_t) png.width * png.depth;
	uint8_t* const rows = calloc(2, n + 1);
	uint32_t (*const sums)[4] = calloc(HALF, sizeof *sums);
	uint16_t* const column = malloc(png.width * sizeof *column);
	z_stream z;
	memset(&z, 0, sizeof z);
	if (rows && sums && column && inflateInit(&z) == Z_OK) {
		for (uint32_t x = 0; x < png.width; x++) column[x] = (uint16_t) ((uint64_t) x * HALF / png.width);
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
			uint32_t const line = (uint32_t) ((uint64_t) y * TALL / png.height);
			if (y + 1 == png.height || (uint64_t) (y + 1) * TALL / png.height != line) {
				for (unsigned x = 0; x < HALF; x++) {
					const uint32_t* const s = sums[x];
					if (s[3]) to[line * BEENA_WIDTH + x] = s[0] / s[3] << 16 | s[1] / s[3] << 8 | s[2] / s[3];
				}
				memset(sums, 0, HALF * sizeof *sums);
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

static void* load(void* v) {
	struct BeenaBook* const b = v;
	unsigned const opening = b->asked - 1;
	for (size_t i = 0; i < sizeof b->pages / sizeof *b->pages; i++) b->pages[i] = BLANK;
	for (unsigned side = 0; side < 2; side++) {
		if (!opening && !side) continue;     // the cover has nothing beside it
		size_t size;
		uint8_t* const data = plugPicture(b->path, opening * 2 + side - 1, &size);
		if (data) decode(data, size, b->pages + side * HALF);
		free(data);
	}
	atomic_store(&b->done, true);
	return NULL;
}

struct BeenaBook* beenaBookOpen(const char* path) {
	if (!plugPicture(path, 0, NULL)) return NULL;
	struct BeenaBook* const b = calloc(1, sizeof *b);
	if (b && !(b->path = strdup(path))) {
		free(b);
		return NULL;
	}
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
	if (b->started && atomic_load(&b->done)) beenaBookWait(b);
	if (!b->started && b->asked != opening + 1) {
		b->asked = opening + 1;
		atomic_store(&b->done, false);
		b->started = !pthread_create(&b->thread, NULL, load, b);
		if (!b->started) b->asked = 0;
	}
	bool const ready = !b->started && b->asked == opening + 1;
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
