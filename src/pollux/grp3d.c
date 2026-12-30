/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "pollux.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// The 3D unit (C001A000): commands from a queue in RAM, each a header and the values for its registers

static uint32_t word(const struct Plx* m, uint32_t a) {
	uint32_t v = 0;
	if (a < PLX_RAM - 3) memcpy(&v, m->ram + a, 4);
	return v;
}

typedef float V4[4];
typedef float F4 __attribute__((vector_size(16)));
typedef int32_t I4 __attribute__((vector_size(16)));

// A segment of picture memory: 2048 bytes across and 1024 rows, two of them side by side in each 4 MB
static uint8_t* pixelAt(struct Plx* m, unsigned segment, unsigned x, unsigned y) {
	size_t const at = (((uint32_t) segment >> 1 << 22) | (segment & 1) << 16 | (y & 0x3E0) << 12 | (x & 0x7C0) << 5 | (y & 31) << 6 | (x & 62)) & (PLX_RAM - 1);
	if (m->codePages && m->codePages[at >> 12]) plxWrote(m, at, 2);
	return m->ram + at;
}

// A texture's tiles have their rows in pairs, taking turns every four bytes
static size_t textureAt(unsigned segment, unsigned x, unsigned y) {
	return (((uint32_t) segment >> 1 << 22) | (segment & 1) << 16 | (y & 0x3E0) << 12 | (x & 0x7C0) << 5 | (y & 30) << 6 | (x & 60) << 1 | (y & 1) << 2 | (x & 3)) & (PLX_RAM - 1);
}

static uint8_t byteAt(struct Plx* m, unsigned segment, unsigned x, unsigned y) { return m->ram[textureAt(segment, x, y)]; }

static uint16_t halfAt(struct Plx* m, unsigned segment, unsigned x, unsigned y) {
	uint16_t v;
	memcpy(&v, m->ram + textureAt(segment, x * 2, y), 2);   // (both bytes are in the same four)
	return v;
}

// Pictures sit in squares of 256 by 256, which two bits each put elsewhere in the segment
static unsigned moved(unsigned map, unsigned v) {
	return (map >> (v >> 8 & 3) * 2 & 3) << 8 | (v & 255);
}

// The vertex programs: 32-bit instructions on registers of four numbers (docs/notes/pollux.md)
struct Vertex {
	V4 at, colour, uv[2];
};

static float number(uint32_t v) {
	float f;
	memcpy(&f, &v, 4);
	return f;
}

static void unknown(struct Plx* m, char const* what, uint32_t v) {
	static uint32_t seen[64];
	static unsigned n;
	if (!m->debug) return;
	for (unsigned i = 0; i < n; i++) if (seen[i] == v) return;
	if (n < 64) seen[n++] = v;
	fprintf(stderr, "3d: %s %08x isn't known\n", what, v);
}

static inline F4 all(float v) { return (F4) { v, v, v, v }; }

static inline F4 pick(I4 which, F4 yes, F4 no) { return (F4) (((I4) yes & which) | ((I4) no & ~which)); }

// Its results are the four from 28 on
static void runProgram(struct Plx* m, F4 const in[16], F4 out[32]) {
	static I4 const masks[16] = { { 0, 0, 0, 0 }, { -1, 0, 0, 0 }, { 0, -1, 0, 0 }, { -1, -1, 0, 0 }, { 0, 0, -1, 0 }, { -1, 0, -1, 0 }, { 0, -1, -1, 0 }, { -1, -1, -1, 0 },
		{ 0, 0, 0, -1 }, { -1, 0, 0, -1 }, { 0, -1, 0, -1 }, { -1, -1, 0, -1 }, { 0, 0, -1, -1 }, { -1, 0, -1, -1 }, { 0, -1, -1, -1 }, { -1, -1, -1, -1 } };
	uint32_t const* const r = &m->s.reg[0x1A000 / 4];
	F4 t[16], product = { 0 };   // the last multiplication, for the add after it
	float inverse = 0;
	memset(t, 0, sizeof t);
	unsigned page = 0;
	for (unsigned pc = 0x200; pc < 0x400; pc++) {
		uint32_t const w = r[pc];
		unsigned const op = w >> 27, to = w >> 22 & 31, b = w >> 17 & 31, a = w >> 12 & 31, how = w >> 7 & 31, mask = w >> 3 & 15;
		if (op == 1) return;
		if (op == 31) { page = (w >> 8 & 15) * 16; continue; }
		if (op == 4) continue;   // the vertex is out
		F4 x, y = b < 16 ? t[b] : in[b - 16], v;
		if (a < 16) x = t[a];
		else memcpy(&x, &r[0x400 + (page + a - 16) * 4], 16);
		if (how >> 3 == 3 && op != 7 && op != 8 && op != 10) {   // one number for all four
			y = all(y[how & 3]);
			if (op != 18) x = all(x[how & 3]);
		}
		switch (op) {
		case 6: v = all(y[0] > 0 ? 1 / sqrtf(y[0]) : 0); break;
		case 7: v = x * y; v = all(v[0] + v[1] + v[2] + v[3]); break;
		case 8: case 10: v = x * y; v = all(v[0] + v[1] + v[2]); break;
		case 11: v = x + product; break;
		case 12: v = y + x; break;
		case 13: v = y - x; break;
		case 14: v = pick(y >= x, all(1), all(0)); break;
		case 15: v = pick(y < x, all(1), all(0)); break;
		case 16: for (int i = 0; i < 4; i++) v[i] = fmaxf(y[i], x[i]); break;
		case 17: for (int i = 0; i < 4; i++) v[i] = fminf(y[i], x[i]); break;
		case 18: product = v = x * y; break;
		case 19: inverse = y[0] != 0 ? 1 / y[0] : 0; continue;   // fetched by 22
		case 20: v = y; break;
		case 21: v = x; break;
		case 22: v = all(inverse); break;
		case 23: v = all(1); break;
		case 24: v = all(0); break;
		default: unknown(m, "instruction", w); continue;
		}
		F4* const o = to < 16 ? &t[to] : &out[to];
		*o = pick(masks[mask], v, *o);
	}
}

static void loadVertex(struct Plx* m, uint32_t index, struct Vertex* o) {
	uint32_t const* const r = &m->s.reg[0x1A000 / 4];
	F4 in[16], out[32];
	memcpy(in, &r[0x400], sizeof in);
	unsigned const streams = r[0x40] >> 8 & 0xFF;
	for (unsigned s = 0; s < 8; s++) {
		if (!(streams >> s & 1)) continue;
		uint32_t const* const d = &r[0x48 + s * 3];
		uint32_t at = d[0] + index * d[1];
		unsigned const type = d[2] & 0xFF, n = (d[2] >> 8 & 3) + 1, to = d[2] >> 22 & 15;
		for (unsigned k = 0; k < 4; k++) {
			float v = k == 3 ? 1 : 0;
			if (k < n) {
				uint32_t const w = word(m, at & ~3u) >> (at & 3) * 8;
				switch (type) {
				case 0: case 1: v = (float) (w & 255) / 255; at += 1; break;
				case 2: v = (int8_t) w; at += 1; break;
				case 3: v = (int16_t) w; at += 2; break;
				case 5: v = (float) (int32_t) w / 65536; at += 4; break;
				case 7: v = number(w); at += 4; break;
				default: unknown(m, "vertex type", d[2]); break;
				}
			}
			in[to][k] = v;
		}
	}
	memset(out, 0, sizeof out);
	runProgram(m, in, out);
	memcpy(o->at, &out[28], sizeof(V4));
	memcpy(o->colour, &out[29], sizeof(V4));
	memcpy(o->uv, &out[30], 2 * sizeof(V4));
}

typedef struct { int c[4]; } Colour;   // red, green, blue, opacity: 0 to 255

static Colour from565(uint32_t h) {
	return (Colour) { { (int) ((h >> 11) * 255 / 31), (int) ((h >> 5 & 63) * 255 / 63), (int) ((h & 31) * 255 / 31), 255 } };
}

static Colour from16(unsigned kind, uint32_t h) {
	switch (kind) {
	case 0: return from565(h);
	case 1: return (Colour) { { (int) (h >> 12) * 17, (int) (h >> 8 & 15) * 17, (int) (h >> 4 & 15) * 17, (int) (h & 15) * 17 } };
	default: return (Colour) { { (int) (h >> 11) * 255 / 31, (int) (h >> 6 & 31) * 255 / 31, (int) (h >> 1 & 31) * 255 / 31, h & 1 ? 255 : 0 } };
	}
}

struct Texture {
	unsigned segment, format, x, y, across, down;
	bool stopX, stopY;
	uint16_t const* palette;
};

static struct Texture textureOf(struct Plx* m, unsigned unit) {
	uint32_t const* const r = &m->s.reg[0x1A000 / 4];
	uint32_t const a = r[0x14 + unit * 2], b = r[0x15 + unit * 2];
	unsigned const format = a >> 19 & 63;   // how big a texel is: positions and widths count in pairs of bytes
	return (struct Texture) {
		.segment = r[0xE] >> (unit ? 16 : 0) & 15, .format = format,
		.x = (a >> 25 & 1) << 9 | (b & 255) << 1, .y = (a >> 26 & 1) << 9 | (b >> 8 & 255) << 1,
		.across = ((b >> 16 & 255) + 1) * (format < 16 ? 8 : format < 40 ? 4 : 2), .down = ((b >> 24) + 1) * 2, .stopX = a & 2, .stopY = a & 1, .palette = m->s.palette[unit],
	};
}

static Colour texel(struct Plx* m, struct Texture const* t, int u, int v) {
	if (t->stopX) u = u < 0 ? 0 : u >= (int) t->across ? (int) t->across - 1 : u;
	else u &= (int) t->across - 1;
	if (t->stopY) v = v < 0 ? 0 : v >= (int) t->down ? (int) t->down - 1 : v;
	else v &= (int) t->down - 1;
	unsigned const x = t->x + (unsigned) u, y = t->y + (unsigned) v, b = t->x * 2 + (unsigned) u;   // (where it starts counts in pairs of bytes)
	switch (t->format) {
	case 0: case 1: case 2: { unsigned const p = byteAt(m, t->segment, t->x * 2 + ((unsigned) u >> 1), y); return from16(t->format, t->palette[u & 1 ? p & 15 : p >> 4]); }
	case 16: case 17: case 18: return from16(t->format - 16, t->palette[byteAt(m, t->segment, b, y)]);
	case 27: { int const p = byteAt(m, t->segment, b, y); return (Colour) { { p, p, p, 255 } }; }
	case 30: return (Colour) { { 0, 0, 0, byteAt(m, t->segment, b, y) } };
	case 40: case 41: case 42: return from16(t->format - 40, halfAt(m, t->segment, x, y));
	case 43: { unsigned const p = halfAt(m, t->segment, x, y); int const l = p & 255; return (Colour) { { l, l, l, (int) (p >> 8) } }; }
	default: unknown(m, "texture format", t->format); return (Colour) { { 255, 255, 255, 255 } };
	}
}

static Colour textured(struct Plx* m, struct Texture const* t, float u, float v, bool smooth) {
	if (!smooth) return texel(m, t, (int) floorf(u), (int) floorf(v));
	int const fu = (int) floorf(u * 256) - 128, fv = (int) floorf(v * 256) - 128, a = fu & 255, b = fv & 255;
	Colour const p = texel(m, t, fu >> 8, fv >> 8), q = texel(m, t, (fu >> 8) + 1, fv >> 8), w = texel(m, t, fu >> 8, (fv >> 8) + 1), z = texel(m, t, (fu >> 8) + 1, (fv >> 8) + 1);
	Colour o;
	for (int i = 0; i < 4; i++) o.c[i] = ((p.c[i] * (256 - a) + q.c[i] * a) * (256 - b) + (w.c[i] * (256 - a) + z.c[i] * a) * b) >> 16;
	return o;
}

static int within(int v) {
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

static int mix(unsigned op, int a, int b, int c) {
	switch (op) {
	case 0: return a;
	case 1: return a * b / 255;
	case 2: return within(a + b);
	case 3: return within(a + b - 128);
	case 4: return (a * c + b * (255 - c)) / 255;
	case 5: return within(a - b);
	default: return a;
	}
}

// One texture's part: each side of the sum is the texture, the constant, the vertex's colour or what came before
static Colour blendTexture(uint32_t how, Colour const from[4]) {
	Colour o;
	unsigned const op = how >> 12 & 7;
	int arg[3][3], dot = 0;
	for (int i = 0; i < 3; i++) {
		unsigned const w = how >> (24 - 4 * i) & 15;
		Colour const* const c = &from[w >> 2];
		for (int k = 0; k < 3; k++) arg[i][k] = (w & 2 ? c->c[3] : c->c[k]) ^ (w & 1 ? 255 : 0);
	}
	for (int k = 0; k < 3; k++) o.c[k] = mix(op, arg[0][k], arg[1][k], arg[2][k]), dot += (arg[0][k] - 128) * (arg[1][k] - 128);
	if (op >= 6) o.c[0] = o.c[1] = o.c[2] = within(dot / 64);
	int alpha[3];
	for (int i = 0; i < 3; i++) {
		unsigned const w = how >> (9 - 3 * i) & 7;
		alpha[i] = from[w >> 1].c[3] ^ (w & 1 ? 255 : 0);
	}
	o.c[3] = mix(how & 7, alpha[0], alpha[1], alpha[2]);
	return o;
}

static int factor(unsigned f, int colour, int alpha) {
	int const v = (f & 2 ? colour : f & 4 ? alpha : f & 8 ? 255 : 0);
	return f & 16 ? 255 - v : v;
}

static bool passes(unsigned test, int v, int with) {
	return (test & 1 && v < with) || (test & 2 && v == with) || (test & 4 && v > with);
}

struct Point {
	float x, y, z, w;   // on the screen, with w one over the distance
	float v[8];         // colour and both textures' places, each times w
};

enum { PERSPECTIVE = 1, TEXTURE = 2, SECOND = 4, KEYED = 8, SHADE = 0x10, SMOOTH = 0x20, BLEND = 0x80, DEPTH = 0x100, DEPTH_WRITE = 0x200, FOG = 0x400, CULL = 0x1000, CLOCKWISE = 0x2000, ALPHA_TEST = 0x4000 };

// One side of a triangle. How far a point is to its side only grows or only falls along a row, so a row's part inside is in one piece
struct Edge {
	float x, y, across, down, row;
	bool positive, on;
};

static inline float across(struct Edge const* e, int x) { return e->row - ((float) x - e->x) * e->down; }

static inline bool inside(struct Edge const* e, int x) {
	float const v = across(e, x), s = e->positive ? v : -v;
	return !(s < 0 || (s == 0 && !e->on));
}

static void narrow(struct Edge const* e, int* from, int* to) {
	if (*from > *to) return;
	if (e->down == 0) {
		if (!inside(e, *from)) *to = *from - 1;
		return;
	}
	float const at = e->x + e->row / e->down;   // about where it is crossed
	int x = at > (float) *from ? at < (float) *to ? (int) at : *to : *from;
	if (e->positive == (e->down < 0)) {   // what's right of it is inside
		while (x > *from && inside(e, x - 1)) x--;
		while (x <= *to && !inside(e, x)) x++;
		*from = x;
	} else {
		while (x < *to && inside(e, x + 1)) x++;
		while (x >= *from && !inside(e, x)) x--;
		*to = x;
	}
}

// Rows of what games draw nearly all the time, the texture times the vertices' colour, not smoothed; either solid or by its opacity.
// The same sums as the rest, four at a time
struct Row {
	struct Plx* m;
	struct Point const* corner[3];
	F4 colour[3], rest[3];   // each corner's; the rest being the texture's place, the depth and one over the distance
	struct Edge edge[3];
	float inverse;
	struct Texture const* texture;
	uint32_t depth, target;
	unsigned zTest, alphaTest;
	int alphaWith;
	bool depthTest, depthWrite, tested;
};

typedef void RowDrawn(struct Row const*, int y, int from, int to);

static inline I4 over255(I4 v) { return (v + 1 + (v >> 8)) >> 8; }   // (exact up to 255 * 255)

static inline I4 wide(unsigned kind, unsigned h) {
	switch (kind) {
	case 0: return (I4) { (int) (h >> 11) * 539087 >> 16, (int) (h >> 5 & 63) * 265265 >> 16, (int) (h & 31) * 539087 >> 16, 255 };
	case 1: return (I4) { (int) (h >> 12), (int) (h >> 8 & 15), (int) (h >> 4 & 15), (int) (h & 15) } * 17;
	default: return (I4) { (int) (h >> 11) * 539087 >> 16, (int) (h >> 6 & 31) * 539087 >> 16, (int) (h >> 1 & 31) * 539087 >> 16, h & 1 ? 255 : 0 };
	}
}

static inline size_t rowOf(unsigned segment, unsigned y) { return ((segment >> 1 << 22) | (segment & 1) << 16 | (y & 0x3E0) << 12 | (y & 31) << 6) & (PLX_RAM - 1); }

static inline __attribute__((always_inline)) void rowDrawn(struct Row const* given, int y, int from, int to, unsigned format, bool blend) {
	struct Row const here = *given, *const row = &here;   // (copies, which no pixel written can be thought to change)
	struct Texture const texture = *row->texture, *const t = &texture;
	struct Plx* const m = row->m;
	uint8_t* const ram = m->ram;
	uint8_t const* const codePages = m->codePages;
	size_t const zRow = rowOf(row->depth >> 16 & 15, moved(row->depth >> 8 & 255, (unsigned) y)), oRow = rowOf(row->target >> 16 & 15, moved(row->target >> 8 & 255, (unsigned) y));
	for (int x = from; x <= to; x++) {
		float const a = across(&row->edge[0], x) * row->inverse, b = across(&row->edge[1], x) * row->inverse, c = across(&row->edge[2], x) * row->inverse;
		F4 const rest = a * row->rest[0] + b * row->rest[1] + c * row->rest[2];
		float const z = rest[2], w = 1 / rest[3];
		uint16_t const zv = (uint16_t) (z < 0 ? 0 : z > 65535 ? 65535 : z);
		unsigned const zx = moved(row->depth & 255, (unsigned) x) * 2;
		size_t const zAt = zRow | (zx & 0x7C0) << 5 | (zx & 62);
		if (row->depthTest) {
			uint16_t old;
			memcpy(&old, ram + zAt, 2);
			if (!passes(row->zTest, zv, old)) continue;
		}
		int u = (int) floorf(rest[0] * w), v = (int) floorf(rest[1] * w);
		if (t->stopX) u = u < 0 ? 0 : u >= (int) t->across ? (int) t->across - 1 : u;
		else u &= (int) t->across - 1;
		if (t->stopY) v = v < 0 ? 0 : v >= (int) t->down ? (int) t->down - 1 : v;
		else v &= (int) t->down - 1;
		unsigned const ty = t->y + (unsigned) v;
		unsigned h;
		if (format < 16) {
			unsigned const p = byteAt(m, t->segment, t->x * 2 + ((unsigned) u >> 1), ty);
			h = t->palette[u & 1 ? p & 15 : p >> 4];
		} else if (format < 40) h = t->palette[byteAt(m, t->segment, t->x * 2 + (unsigned) u, ty)];
		else h = halfAt(m, t->segment, t->x + (unsigned) u, ty);
		if (!(format % 8 == 1 ? h & 15 : format % 8 == 2 ? h & 1 : 1)) {   // clear
			if (row->tested ? row->alphaTest == 4 && row->alphaWith >= 0 : blend && !row->depthWrite) continue;
		}
		I4 now = __builtin_convertvector((a * row->colour[0] + b * row->colour[1] + c * row->colour[2]) * w, I4);
		now &= ~(now < 0);
		now = (now & (now <= 255)) | (255 & (now > 255));
		now = over255(now * wide(format % 8, h));
		if (row->tested && !passes(row->alphaTest, now[3], row->alphaWith)) continue;
		unsigned const ox = moved(row->target & 255, (unsigned) x) * 2;
		size_t const oAt = oRow | (ox & 0x7C0) << 5 | (ox & 62);
		if (blend) {
			uint16_t old;
			memcpy(&old, ram + oAt, 2);
			int const alpha = now[3];
			now = over255(now * alpha + wide(0, old) * (255 - alpha));
		}
		uint16_t const h16 = (uint16_t) (now[0] >> 3 << 11 | now[1] >> 2 << 5 | now[2] >> 3);
		if (codePages && codePages[oAt >> 12]) plxWrote(m, oAt, 2);
		memcpy(ram + oAt, &h16, 2);
		if (row->depthWrite) {
			if (codePages && codePages[zAt >> 12]) plxWrote(m, zAt, 2);
			memcpy(ram + zAt, &zv, 2);
		}
	}
}

#define ROWS(format) \
	static void solid##format(struct Row const* r, int y, int from, int to) { rowDrawn(r, y, from, to, format, false); } \
	static void blended##format(struct Row const* r, int y, int from, int to) { rowDrawn(r, y, from, to, format, true); }
ROWS(0) ROWS(1) ROWS(2) ROWS(16) ROWS(17) ROWS(18) ROWS(40) ROWS(41) ROWS(42)

static RowDrawn* quickRow(uint32_t state, uint32_t how, unsigned factors, unsigned format) {
	if (!(state & TEXTURE) || state & (SECOND | SMOOTH | FOG) || (how & 0xFFF7FFF) != 0x8081821) return NULL;
	bool const blend = state & BLEND;
	if (blend && factors != 0x284) return NULL;   // by its opacity
	switch (format) {
#define PICK(format) case format: return blend ? blended##format : solid##format;
	PICK(0) PICK(1) PICK(2) PICK(16) PICK(17) PICK(18) PICK(40) PICK(41) PICK(42)
#undef PICK
	default: return NULL;
	}
}

static void triangle(struct Plx* m, struct Point const* a, struct Point const* b, struct Point const* c) {
	uint32_t const* const r = &m->s.reg[0x1A000 / 4];
	uint32_t const state = r[0xA] & 0xFFFFFF;
	float const area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
	if (area == 0 || area != area) return;
	if (state & CULL && (area > 0) == !!(state & CLOCKWISE)) return;
	uint32_t const target = r[0x2C], depth = r[0x30];
	int x0 = (int) (r[0x2D] & 0xFFFF), y0 = (int) (r[0x2D] >> 16), x1 = (int) (r[0x2E] & 0xFFFF), y1 = (int) (r[0x2E] >> 16);
	float const l = fminf(a->x, fminf(b->x, c->x)), h = fmaxf(a->x, fmaxf(b->x, c->x)), t = fminf(a->y, fminf(b->y, c->y)), u = fmaxf(a->y, fmaxf(b->y, c->y));
	if (h < (float) x0 || l > (float) x1 || u < (float) y0 || t > (float) y1) return;
	if (l > (float) x0) x0 = (int) ceilf(l);
	if (t > (float) y0) y0 = (int) ceilf(t);
	if (h < (float) x1) x1 = (int) floorf(h);
	if (u < (float) y1) y1 = (int) floorf(u);
	if (x1 > 1023) x1 = 1023;
	if (y1 > 1023) y1 = 1023;
	struct Texture const first = textureOf(m, 0), second = textureOf(m, 1);
	uint32_t const still = r[0x23];
	Colour from[4] = { [1] = { { (int) (still >> 16 & 255), (int) (still >> 8 & 255), (int) (still & 255), (int) (still >> 24) } } };
	unsigned const alphaTest = r[0x22] & 7, factors = r[0xC] & 0x3FF, zTest = depth >> 28 & 7;
	int const alphaWith = r[0x22] >> 8 & 255;
	float const inverse = 1 / area, fogEnd = number(r[0x25]);
	struct Row row = { .m = m, .corner = { a, b, c }, .inverse = inverse, .texture = &first, .depth = depth, .target = target, .zTest = zTest, .alphaTest = alphaTest, .alphaWith = alphaWith, .depthTest = state & DEPTH, .depthWrite = (state & (DEPTH | DEPTH_WRITE)) == (DEPTH | DEPTH_WRITE), .tested = state & ALPHA_TEST };
	for (int i = 0; i < 4; i++) {
		row.colour[0][i] = a->v[i], row.colour[1][i] = b->v[i], row.colour[2][i] = c->v[i];
	}
	row.rest[0] = (F4) { a->v[4], a->v[5], a->z, a->w }, row.rest[1] = (F4) { b->v[4], b->v[5], b->z, b->w }, row.rest[2] = (F4) { c->v[4], c->v[5], c->z, c->w };
	RowDrawn* const quick = quickRow(state, r[0x18], factors, first.format);
	struct Edge edge[3];
	for (int i = 0; i < 3; i++) {
		struct Point const *e = row.corner[(i + 1) % 3], *f = row.corner[(i + 2) % 3];
		float const dx = area > 0 ? f->x - e->x : e->x - f->x, dy = area > 0 ? f->y - e->y : e->y - f->y;
		// a point just on an edge belongs to the triangle below it or to its right
		edge[i] = (struct Edge) { .x = e->x, .y = e->y, .across = f->x - e->x, .down = f->y - e->y, .positive = area > 0, .on = dy < 0 || (dy == 0 && dx > 0) };
	}
	for (int y = y0; y <= y1; y++) {
		int from0 = x0, to = x1;
		for (int i = 0; i < 3; i++) {
			edge[i].row = edge[i].across * ((float) y - edge[i].y);
			narrow(&edge[i], &from0, &to);
		}
		if (from0 > to) continue;
		if (quick) {
			for (int i = 0; i < 3; i++) row.edge[i] = edge[i];
			quick(&row, y, from0, to);
			continue;
		}
		for (int x = from0; x <= to; x++) {
			float k[3];
			for (int i = 0; i < 3; i++) k[i] = across(&edge[i], x) * inverse;
			unsigned const mx = moved(depth & 255, (unsigned) x) * 2, my = moved(depth >> 8 & 255, (unsigned) y);
			float const z = k[0] * a->z + k[1] * b->z + k[2] * c->z;
			uint16_t const zv = (uint16_t) (z < 0 ? 0 : z > 65535 ? 65535 : z);
			uint8_t* const zAt = pixelAt(m, depth >> 16 & 15, mx, my);
			if (state & DEPTH) {
				uint16_t old;
				memcpy(&old, zAt, 2);
				if (!passes(zTest, zv, old)) continue;
			}
			float const w = 1 / (k[0] * a->w + k[1] * b->w + k[2] * c->w);
			float v[8];
			for (int i = 0; i < 8; i++) v[i] = (k[0] * a->v[i] + k[1] * b->v[i] + k[2] * c->v[i]) * w;
			Colour now;
			for (int i = 0; i < 4; i++) now.c[i] = within((int) v[i]);
			from[2] = from[3] = now;
			if (state & TEXTURE) {
				from[0] = textured(m, &first, v[4], v[5], state & SMOOTH);
				from[3] = blendTexture(r[0x18], from);
				if (state & SECOND) {
					from[0] = textured(m, &second, v[6], v[7], state & SMOOTH);
					from[3] = blendTexture(r[0x1A], from);
				}
			}
			now = from[3];
			if (state & ALPHA_TEST && !passes(alphaTest, now.c[3], alphaWith)) continue;
			if (state & FOG && fogEnd > 0) {
				float const at = w / fogEnd * 64;
				unsigned const i = at >= 63 ? 63 : at < 0 ? 0 : (unsigned) at;
				int const f = (int) (r[0x100 + i / 2] >> (i & 1) * 16 & 255);
				for (int j = 0; j < 3; j++) now.c[j] += ((int) (r[0x24] >> (16 - 8 * j) & 255) - now.c[j]) * f / 255;
			}
			uint8_t* const o = pixelAt(m, target >> 16 & 15, moved(target & 255, (unsigned) x) * 2, moved(target >> 8 & 255, (unsigned) y));
			if (state & BLEND) {
				uint16_t old;
				memcpy(&old, o, 2);
				Colour const under = from565(old), over = now;
				for (int i = 0; i < 3; i++) now.c[i] = within((over.c[i] * factor(factors & 31, under.c[i], over.c[3]) + under.c[i] * factor(factors >> 5 & 31, over.c[i], over.c[3])) / 255);
			}
			uint16_t const h16 = (uint16_t) (now.c[0] >> 3 << 11 | now.c[1] >> 2 << 5 | now.c[2] >> 3);
			memcpy(o, &h16, 2);
			if ((state & (DEPTH | DEPTH_WRITE)) == (DEPTH | DEPTH_WRITE)) memcpy(zAt, &zv, 2);
		}
	}
}

static struct Point project(struct Plx* m, struct Vertex const* v) {
	uint32_t const* const r = &m->s.reg[0x1A000 / 4];
	float const w = 1 / v->at[3];
	struct Point p = { .x = v->at[0] * w * number(r[0x3F]) + number(r[0x3E]), .y = number(r[0x3C]) - v->at[1] * w * number(r[0x3D]), .z = v->at[2] * w * number(r[0x32]), .w = w };
	for (int i = 0; i < 4; i++) p.v[i] = v->colour[i] * w, p.v[4 + i] = v->uv[i >> 1][i & 1] * w;
	return p;
}

// What's behind the eye is cut off first
static void clipped(struct Plx* m, struct Vertex const* const t[3]) {
	struct Vertex in[4];
	unsigned n = 0;
	for (int i = 0; i < 3; i++) {
		struct Vertex const *a = t[i], *b = t[(i + 1) % 3];
		float const da = fminf(a->at[2], a->at[3] - 1e-5f), db = fminf(b->at[2], b->at[3] - 1e-5f);
		if (da >= 0) in[n++] = *a;
		if ((da >= 0) != (db >= 0)) {
			float const k = da / (da - db);
			float const *fa = a->at, *fb = b->at;
			float* const o = in[n++].at;
			for (int j = 0; j < 16; j++) o[j] = fa[j] + (fb[j] - fa[j]) * k;
		}
	}
	if (n < 3) return;
	struct Point p[4];
	for (unsigned i = 0; i < n; i++) p[i] = project(m, &in[i]);
	for (unsigned i = 2; i < n; i++) triangle(m, &p[0], &p[i - 1], &p[i]);
}

static void drawPrimitive(struct Plx* m) {
	uint32_t const* const r = &m->s.reg[0x1A000 / 4];
	unsigned const kind = r[0x40] >> 6 & 3;   // no indices, or how big they are
	unsigned const size = kind == 1 ? 2 : kind == 0 ? 0 : 1;
	uint32_t const first = r[0x41], last = r[0x42], loop = r[0x43] & 0xFFFF;
	struct Vertex v[3];
	unsigned have = 0, made = 0;
	enum { KEPT = 32 };   // corners worked out, by their number: triangles share them
	struct Vertex kept[KEPT];
	uint32_t keptIndex[KEPT];
	memset(keptIndex, 0xFF, sizeof keptIndex);
	if (m->debug) {
		static unsigned told;
		if (told++ < 4000) fprintf(stderr, "3d: draw %u %03x %x-%x state %x tex %08x %08x to %08x\n", m->frames, loop, first, last, r[0xA], r[0x14], r[0xE], r[0x2C]);
	}
	if (loop != 2 && loop != 0x203 && loop != 0x207) { unknown(m, "primitive", loop | r[0x40] << 16); return; }
	for (uint32_t at = first; at <= last && at - first < 1 << 18; at += size ? size : 1) {
		uint32_t index = at;
		if (size) index = word(m, at & ~3u) >> (at & 3) * 8 & (size == 2 ? 0xFFFF : 0xFF);
		if (size) {
			struct Vertex* const k = &kept[index % KEPT];
			if (keptIndex[index % KEPT] != index) loadVertex(m, index, k), keptIndex[index % KEPT] = index;
			v[have++] = *k;
		} else loadVertex(m, index, &v[have++]);
		if (have < 3) continue;
		struct Vertex const* const a[3] = { &v[made & 1 && loop == 0x207 ? 1 : 0], &v[made & 1 && loop == 0x207 ? 0 : 1], &v[2] };
		clipped(m, a);
		made++;
		if (loop == 2) have = 0;
		else {
			if (loop == 0x207) v[0] = v[1];
			v[1] = v[2];
			have = 2;
		}
	}
}

// A rectangle of one colour, or depth, in a segment
static void fill(struct Plx* m) {
	uint32_t const* const r = &m->s.reg[0x1A000 / 4];
	uint32_t const how = r[0x28];
	unsigned const x0 = r[0x29] & 0xFFFF, y0 = r[0x29] >> 16, x1 = r[0x2A] & 0xFFFF, y1 = r[0x2A] >> 16;
	uint16_t const v = (uint16_t) how;
	for (unsigned y = y0; y <= y1 && y < 1024; y++) for (unsigned x = x0; x <= x1 && x < 1024; x++) memcpy(pixelAt(m, how >> 16 & 15, x * 2, y), &v, 2);
}

// A command's register written: some set work going
static void done(struct Plx* m, unsigned at) {
	uint32_t* const r = &m->s.reg[0x1A000 / 4];
	uint32_t const v = r[at];
	switch (at) {
	case 0x08:
		switch (v & 0x1F) {
		case 0x00: drawPrimitive(m); break;
		case 0x04: case 0x1B: case 0x13: break;   // nothing, the texture cache emptied, an interrupt
		case 0x0B: fill(m); break;
		default: unknown(m, "work", v); break;
		}
		break;
	case 0x12: {   // a palette read: 16 colours, or 256, in rows of 8
		unsigned const unit = v >> 16 & 1, n = v & 0x20000 ? 256 : 16, bank = v >> 21 & 15;
		unsigned const x = (v >> 25 & 1) << 9 | (v & 255) << 1, y = (v >> 26 & 1) << 9 | (v >> 8 & 255) << 1;
		for (unsigned i = 0; i < n; i++) m->s.palette[unit][(bank * 16 + i) & 255] = halfAt(m, r[0xE] >> (unit ? 16 : 0) & 15, x + (i & 7), y + (i >> 3));
		break;
	}
	case 0x26:   // this picture on the screen
		m->s.reg[0x406C / 4] = 0x20000000 | ((v >> 16 & 15) >> 1 << 22) | (v >> 16 & 1) << 11 | moved(v >> 8 & 255, 0) << 12 | moved(v & 255, 0) << 1;
		break;
	}
}

// How many values follow a header, and the register they start at
static unsigned shape(uint32_t head, unsigned* at) {
	static uint8_t const count[16] = { [8] = 1, [10] = 1, [11] = 1, [14] = 5 };
	unsigned const kind = head >> 28;
	if (kind == 15) {
		*at = head & 0x7FF;
		return (head >> 16 & 0x7FF) + 1;
	}
	*at = kind * 2;   // the header's own register, and those after it
	return count[kind];
}

// A register written without the queue
void plx3dWritten(struct Plx* m, unsigned at) {
	if (at >= 8) done(m, at);
}

void plx3dRun(struct Plx* m) {
	uint32_t* const r = &m->s.reg[0x1A000 / 4];
	uint32_t const start = r[1], end = r[2], rear = r[3];
	uint32_t at = r[4];
	if (!(r[0] & 1)) return;
	for (unsigned left = 1 << 20; at != rear && left; left--) {
		uint32_t const h = word(m, at);
		unsigned to, count = shape(h, &to);
		at += 4;
		if (at > end) at = start;
		if (h >> 28 < 4) { unknown(m, "command", h); continue; }
		if (h >> 28 != 15) {
			r[to] = h;
			if (!count) done(m, to);
			to++;
		}
		for (unsigned i = 0; i < count; i++) {
			r[(to + i) & 0x7FF] = word(m, at);
			at += 4;
			if (at > end) at = start;
			if (h >> 28 == 15) done(m, (to + i) & 0x7FF);
		}
	}
	r[4] = at;
}
