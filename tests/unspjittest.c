/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Checks the µ'nSP's recompiler against its interpreter: random programs run on both, from the same random state for
// the same random times, and must leave the same registers, memory and clock. Exits 1 at the first that doesn't.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unsp/jit.h"

enum { BIG = 0x20000 };

struct Bus {
	uint16_t ram[0x7000], big[BIG], rom[0x8000];
	const uint16_t* readPage[128];
	uint16_t* writePage[128];
	const uint8_t* flagPage[128];
	uint16_t reads; // what a register gives, a new one each time
	uint32_t written; // all that was written to them, mixed
	struct UnspJit* jit;
};

static uint16_t busRead(struct Bus* m, uint32_t a) {
	if (a < 0x7000) {
		return m->ram[a];
	}
	uint16_t const* const page = m->readPage[a >> 15 & 127];
	return page ? page[a & 0x7FFF] : (m->reads = (uint16_t) (m->reads * 25173 + 13849));
}

static void busWrite(struct Bus* m, uint32_t a, uint16_t v) {
	if (a < 0x7000) {
		m->ram[a] = v;
		return;
	}
	uint16_t* const page = m->writePage[a >> 15 & 127];
	if (!page) {
		m->written = m->written * 31 + a * 7 + v;
		return;
	}
	uint16_t* const at = &page[a & 0x7FFF];
	if (m->jit && unspJitFlags(m->jit)[(at - m->big) / UNSP_JIT_GRAIN]) {
		unspJitWritten(m->jit, at, v);
	}
	*at = v;
}

#define UNSP_NAME(x) cpu##x
#define UNSP_BUS struct Bus
#define UNSP_READ(m, a) busRead(m, a)
#define UNSP_WRITE(m, a, v) busWrite(m, a, v)
#define UNSP_FIQ(m) false
#define UNSP_IRQ(m) 0u
#define UNSP_ISA 20
#include "unsp/unsp.inc"

static uint32_t seed;

static uint32_t rnd(void) {
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}

static uint16_t anyWord(void) {
	static uint16_t const edges[] = { 0, 1, 0x7FFF, 0x8000, 0xFFFF, 0x6FFF, 0x7000 };
	uint32_t const r = rnd();
	return (r & 3) ? (uint16_t) (r >> 8) : edges[(r >> 2) % 7];
}

// An instruction, mostly one a program would have
static uint16_t anyIns(void) {
	uint32_t const r = rnd();
	uint16_t const w = (uint16_t) (rnd() >> 7);
	switch (r & 15) {
	case 0: return (uint16_t) ((w & 0xF07F) | 0x0E00);               // branches, near
	case 1: return (uint16_t) (0x9080 | (w & 0x0E3F));               // POP
	case 2: return (uint16_t) (0xD080 | (w & 0x0E3F));               // PUSH
	case 3: return 0xFF80;
	case 4: return (uint16_t) (0xE000 | (w & 0x0FFF));
	case 5: return (uint16_t) (0xF000 | (w & 0x0FFF));
	case 6: return (r & 0x100) ? 0x9A90 : (uint16_t) (0xF040 | (w & 0x3F));
	case 7: return (uint16_t) (0xF162 | (w & 1));
	default:
		// R1 to R4 as what's changed, more often than not
		return (uint16_t) ((r & 0x30) ? (w & 0xF1FF) | ((w >> 9 & 3) + 1) << 9 : w);
	}
}

static struct Bus one, two;

static void fill(struct Bus* m) {
	for (unsigned p = 0; p < 128; p++) {
		m->readPage[p] = p == 0 || p % 13 == 12 ? NULL : p % 5 == 4 ? m->rom : &m->big[(p % 4) * 0x8000];
		m->writePage[p] = m->readPage[p] && m->readPage[p] != m->rom ? &m->big[(p % 4) * 0x8000] : NULL;
	}
}

int main(int argc, char** argv) {
	unsigned const cases = argc > 1 ? (unsigned) atoi(argv[1]) : 20000;
	unsigned const first = argc > 2 ? (unsigned) atoi(argv[2]) : 1;
	fill(&one);
	fill(&two);
	struct UnspJitMemory const memory = { two.ram, two.big, BIG, two.readPage, two.writePage, two.flagPage };
	two.jit = unspJitNew(&memory);
	if (!two.jit) {
		printf("no recompiler here\n");
		return 0;
	}
	for (unsigned p = 0; p < 128; p++) {
		two.flagPage[p] = two.writePage[p] ? unspJitFlags(two.jit) + (two.writePage[p] - two.big) / UNSP_JIT_GRAIN : NULL;
	}
	uint64_t compiled = 0, all = 0;
	for (unsigned n = first; n < first + cases; n++) {
		seed = n * 2654435761u | 1;
		if ((n - first) % 64 == 0) {
			for (unsigned i = 0; i < BIG; i++) {
				one.big[i] = anyIns();
			}
			for (unsigned i = 0; i < 0x8000; i++) {
				one.rom[i] = two.rom[i] = anyIns();
			}
			for (unsigned i = 0; i < 0x7000; i++) {
				one.ram[i] = two.ram[i] = anyWord();
			}
			memcpy(two.big, one.big, sizeof one.big);
			unspJitFlush(two.jit);
		}
		struct Unsp a;
		memset(&a, 0, sizeof a);
		for (unsigned i = 0; i < 16; i++) {
			a.r[i] = anyWord();
		}
		a.r[UNSP_SP] = (uint16_t) (0x100 + rnd() % 0x6E00);
		a.r[UNSP_BP] = (uint16_t) (rnd() % 0x6F00);
		for (unsigned i = 0; i < 3; i++) {
			a.sb[i] = rnd() & 15;
		}
		a.firMove = rnd() & 1;
		a.aq = rnd() & 1;
		a.fraction = !(rnd() & 63);
		a.inIrq = rnd() & 1;
		struct Unsp b = a;
		one.reads = two.reads = (uint16_t) n;
		int64_t const until = 1 + rnd() % 400;
		int64_t ta = 0, tb = 0;
		struct Unsp const start = a;
		while (ta < until) {
			ta += cpuStep(&one, &a);
			all++;
		}
		while (tb < until) {
			bool tail;
			uint32_t const used = unspJitRun(two.jit, &b, (uint32_t) (until - tb), &tail);
			tb += used;
			compiled += used;
			do {
				if (tb >= until) {
					break;
				}
				tb += cpuStep(&two, &b);
			} while (tail);
		}
		if (ta != tb || memcmp(&a, &b, sizeof a) || one.written != two.written || one.reads != two.reads ||
		    memcmp(one.ram, two.ram, sizeof one.ram) || memcmp(one.big, two.big, sizeof one.big)) {
			printf("case %u: %lld cycles, not %lld (of %lld); from %02x:%04x\n", n, (long long) tb, (long long) ta, (long long) until,
			       start.r[UNSP_SR] & 0x3F, start.r[UNSP_PC]);
			for (unsigned i = 0; i < 16; i++) {
				printf(" r%u %04x: %04x, not %04x%s\n", i, start.r[i], b.r[i], a.r[i], a.r[i] == b.r[i] ? "" : " <--");
			}
			printf(" sb %u %u %u, not %u %u %u; hold %d, not %d; aq %d, not %d\n", b.sb[0], b.sb[1], b.sb[2], a.sb[0], a.sb[1], a.sb[2], b.hold,
			       a.hold, b.aq, a.aq);
			for (unsigned i = 0; i < 0x7000; i++) {
				if (one.ram[i] != two.ram[i]) {
					printf(" ram %04x: %04x, not %04x\n", i, two.ram[i], one.ram[i]);
				}
			}
			return 1;
		}
	}
	printf("%u programs the same, %llu instructions, %llu cycles compiled\n", cases, (unsigned long long) all, (unsigned long long) compiled);
	unspJitFree(two.jit);
	return 0;
}
