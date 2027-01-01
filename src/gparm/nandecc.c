/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nandecc.h"

#include <string.h>

enum { ERRORS = 24, WORDS = 6 };

struct NandEccCode {
	unsigned order, field;             // the field: its elements but 0, and its polynomial from a codeword's first bit on
	unsigned errors;                   // the bits a chunk's code corrects
	unsigned chunks, data, spare;      // a page's chunks, and a chunk's bytes from the page and from its spare part
	unsigned parity, unused;           // the parity's bytes, and the bits at their end that aren't any of it
	int spareStep, parityStep;         // the chunks' spare bytes and parities: from the first one's place to the next
	unsigned spareAt, parityAt;
	uint8_t mask[20];                  // XORed onto the parity
	uint64_t generator[WORDS];         // its coefficients below the highest, the higher ones first
};

// Bytes go through the codes from their lowest bit
static const struct NandEccCode codes[NAND_ECC_KINDS] = {
	{.order = 8191, .field = 0x25AF, .errors = 8, .chunks = 4, .data = 515, .spare = 0, .parity = 13,
	 .spareStep = 0, .spareAt = 0, .parityStep = -13, .parityAt = 2060 + 3 * 13,
	 .mask = {0x4E, 0x8C, 0x9D, 0x52, 0x2D, 0x6C, 0x7C, 0xCB, 0xC3, 0x12, 0x14, 0x19, 0x37},
	 .generator = {0x97DCB25B4C3D56AC, 0x0000008B6AC10939, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000}},
	{.order = 16383, .field = 0x5803, .errors = 16, .chunks = 2, .data = 1024, .spare = 4, .parity = 28,
	 .spareStep = 32, .spareAt = 2048, .parityStep = 32, .parityAt = 2052,
	 .generator = {0xDA68CE87911F681A, 0xFA5EDB6DE609484B, 0xDB9E761ACAEA3D37, 0x00000000DF0BEEE1, 0x0000000000000000, 0x0000000000000000}},
	{.order = 16383, .field = 0x5803, .errors = 24, .chunks = 2, .data = 1024, .spare = 6, .parity = 42,
	 .spareStep = 48, .spareAt = 2048, .parityStep = 48, .parityAt = 2054,
	 .generator = {0x37171A00D80321A7, 0x1C81C2D7B67DCFBB, 0x0F2DDF6EC63EDE98, 0x2303C4889114ADEA, 0x1A4111058FD9F3F4, 0x000000000000A0F4}},
	{.order = 16383, .field = 0x5803, .errors = 24, .chunks = 4, .data = 1024, .spare = 6, .parity = 42,
	 .spareStep = 48, .spareAt = 4096, .parityStep = 48, .parityAt = 4102,
	 .generator = {0x37171A00D80321A7, 0x1C81C2D7B67DCFBB, 0x0F2DDF6EC63EDE98, 0x2303C4889114ADEA, 0x1A4111058FD9F3F4, 0x000000000000A0F4}},
	{.order = 8191, .field = 0x25AF, .errors = 12, .chunks = 8, .data = 516, .spare = 0, .parity = 20, .unused = 4,
	 .spareStep = 0, .spareAt = 0, .parityStep = -20, .parityAt = 4128 + 7 * 20,
	 .mask = {0x82, 0xA5, 0x16, 0xEF, 0xA3, 0x22, 0xCD, 0x1C, 0x44, 0xBE, 0x16, 0x4C, 0xF5, 0x6A, 0x80, 0x97, 0x87, 0x2E, 0x04, 0x04},
	 .generator = {0x28FC83FFACAC6CFD, 0xA3BB0E37E8CC8BDD, 0x000000000BE7CFDC, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000}},
	{.order = 8191, .field = 0x25AF, .errors = 8, .chunks = 8, .data = 515, .spare = 0, .parity = 13,
	 .spareStep = 0, .spareAt = 0, .parityStep = -13, .parityAt = 4120 + 7 * 13,
	 .mask = {0x4E, 0x8C, 0x9D, 0x52, 0x2D, 0x6C, 0x7C, 0xCB, 0xC3, 0x12, 0x14, 0x19, 0x37},
	 .generator = {0x97DCB25B4C3D56AC, 0x0000008B6AC10939, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000}},
};

void nandEccInit(struct NandEcc* e, enum NandEccKind kind) {
	struct NandEccCode const* const c = &codes[kind];
	unsigned x = 1;
	memset(e, 0, sizeof *e);
	e->code = c;
	for (unsigned i = 0; i < c->order; i++) {
		e->power[i] = e->power[i + c->order] = (uint16_t) x;
		e->log[x] = (uint16_t) i;
		x <<= 1;
		if (x > c->order) x ^= c->field;
	}
	for (unsigned i = 0; i < 256; i++) {
		uint64_t* const r = e->table[i];
		r[0] = i;
		for (unsigned b = 0; b < 8; b++) {
			bool const out = r[0] & 1;
			for (unsigned w = 0; w < WORDS; w++) {
				r[w] = r[w] >> 1 | (w + 1 < WORDS ? r[w + 1] << 63 : 0);
				if (out) r[w] ^= c->generator[w];
			}
		}
	}
}

unsigned nandEccBytes(const struct NandEcc* e) {
	struct NandEccCode const* const c = e->code;
	return (c->data + c->spare + c->parity) * c->chunks;
}

unsigned nandEccPage(const struct NandEcc* e) {
	return e->code->chunks * e->code->data & ~2047u;
}

// A chunk as the code runs through it: its bytes, its spare ones, its parity
static uint8_t* place(const struct NandEccCode* c, uint8_t* page, unsigned chunk, unsigned at) {
	if (at < c->data) return page + chunk * c->data + at;
	at -= c->data;
	if (at < c->spare) return page + c->spareAt + (int) chunk * c->spareStep + at;
	return page + c->parityAt + (int) chunk * c->parityStep + (at - c->spare);
}

static void divide(const struct NandEcc* e, uint64_t* r, const uint8_t* data, unsigned n) {
	unsigned const words = (e->code->parity + 7) / 8;
	for (unsigned i = 0; i < n; i++) {
		uint64_t const* const t = e->table[(r[0] ^ data[i]) & 0xFF];
		for (unsigned w = 0; w + 1 < words; w++) r[w] = (r[w] >> 8 | r[w + 1] << 56) ^ t[w];
		r[words - 1] = r[words - 1] >> 8 ^ t[words - 1];
	}
}

// What a chunk's parity is off by; false when it is clean
static bool difference(const struct NandEcc* e, const uint8_t* page, unsigned chunk, uint8_t* out) {
	struct NandEccCode const* const c = e->code;
	uint64_t r[WORDS] = {0};
	uint8_t any = 0;
	divide(e, r, page + chunk * c->data, c->data);
	divide(e, r, page + c->spareAt + (int) chunk * c->spareStep, c->spare);
	uint8_t const* const parity = page + c->parityAt + (int) chunk * c->parityStep;
	for (unsigned i = 0; i < c->parity; i++) {
		out[i] = (uint8_t) ((r[i / 8] >> (8 * (i & 7))) ^ parity[i] ^ (i < sizeof c->mask ? c->mask[i] : 0));
		if (i == c->parity - 1) out[i] &= 0xFF >> c->unused;
		any |= out[i];
	}
	return any;
}

bool nandEccClean(const struct NandEcc* e, const uint8_t* page) {
	uint8_t d[42];
	for (unsigned i = 0; i < e->code->chunks; i++) if (difference(e, page, i, d)) return false;
	return true;
}

static unsigned times(const struct NandEcc* e, unsigned a, unsigned b) {
	return a && b ? e->power[e->log[a] + e->log[b]] : 0;
}

static unsigned correctChunk(const struct NandEcc* e, uint8_t* page, unsigned chunk) {
	struct NandEccCode const* const code = e->code;
	unsigned const order = code->order, most = 2 * code->errors;
	uint8_t d[42], erased = 0xFF;
	for (unsigned i = 0; i < code->parity; i++) erased &= *place(code, page, chunk, code->data + code->spare + i);
	if (erased == 0xFF || !difference(e, page, chunk, d)) return 0;   // never written, or clean
	// The syndromes, then the polynomial whose roots are the wrong bits' places (Berlekamp and Massey)
	unsigned s[2 * ERRORS + 1] = {0};
	for (unsigned b = 0; b < code->parity * 8; b++) {
		if (!(d[b / 8] >> (b & 7) & 1)) continue;
		for (unsigned j = 1; j <= most; j++) s[j] ^= e->power[(code->parity * 8 - 1 - b) * j % order];
	}
	unsigned c[2 * ERRORS + 2] = {1}, was[2 * ERRORS + 2] = {1}, length = 0, gap = 1, last = 1;
	for (unsigned n = 0; n < most; n++) {
		unsigned off = s[n + 1];
		for (unsigned i = 1; i <= length; i++) off ^= times(e, c[i], s[n + 1 - i]);
		if (!off) {
			gap++;
			continue;
		}
		unsigned const by = times(e, off, e->power[order - e->log[last]]);
		unsigned before[2 * ERRORS + 2];
		memcpy(before, c, sizeof c);
		for (unsigned i = 0; i + gap < 2 * ERRORS + 2; i++) c[i + gap] ^= times(e, by, was[i]);
		if (2 * length <= n) {
			length = n + 1 - length;
			memcpy(was, before, sizeof was);
			last = off;
			gap = 1;
		} else {
			gap++;
		}
	}
	if (length > code->errors) return 0;
	// Its roots among the chunk's bits, the first of which has the highest power
	unsigned const bits = (code->data + code->spare + code->parity) * 8;
	unsigned at[ERRORS], found = 0;
	for (unsigned power = 0; power < bits; power++) {
		unsigned v = 1;
		for (unsigned i = 1; i <= length; i++) {
			if (c[i]) v ^= e->power[(e->log[c[i]] + (order - power) * i) % order];
		}
		if (v) continue;
		if (found == length) return 0;
		at[found++] = bits - 1 - power;
	}
	if (found != length) return 0;
	for (unsigned i = 0; i < found; i++) *place(code, page, chunk, at[i] / 8) ^= (uint8_t) (1u << (at[i] & 7));
	return found;
}

unsigned nandEccCorrect(const struct NandEcc* e, uint8_t* page) {
	unsigned n = 0;
	for (unsigned i = 0; i < e->code->chunks; i++) n += correctChunk(e, page, i);
	return n;
}
