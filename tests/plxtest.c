/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "../src/pollux/pollux.c"

// plxtest [programs] [seed]: arqPALM's test of its processor, for the Pollux. Programs of random instructions, ARM's and Thumb's, are
// run by the interpreter, by the operations that stand in for a recompiler, and by the recompiler, side by side: registers must be the same after each stretch, and memory at the end.
// Loads and stores mostly reach a few KB, some of it the programs' own code; what goes astray faults alike.
// With an even seed there are page tables: all but the RAM faults, and r8 to r10 at times reach the data where it is only to be
// read, is the system's alone, or isn't; with an odd one they at times reach registers: timers, interrupts, the flash, serial ports

#define RAM 0u
#define CODE 0x100000u
#define DATA 0x80000u
#define PROGRAM 512
#define WAYS 3
static const char* const ways[WAYS] = { "step", "0", "1" };

static uint32_t seed = 1;
static uint32_t any(void) {
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}
static uint32_t below(uint32_t n) { return (any() >> 8) % n; }

// Registers: r8 to r10 are addresses of data most of the time
static uint32_t base(void) { return below(12) ? 8 + below(3) : below(16); }
static uint32_t reg(void) { return below(24) ? below(8) : below(16); }

static uint32_t armInstruction(void) {
	uint32_t const cond = (below(3) ? 14 : below(15)) << 28;
	// (what is done with r15 where the architecture doesn't say is left out)
	uint32_t const low = below(15) << 12, d = reg() << 12, n = reg() << 16, m = reg(), s = reg() << 8;
	switch (below(20)) {
	case 0:
		return cond | 0x00000090 | below(4) << 20 | below(15) << 16 | low | below(15) << 8 | below(15);   // MUL, MLA
	case 1:
		return cond | 0x00800090 | below(8) << 20 | below(15) << 16 | low | below(15) << 8 | below(15);   // the long ones
	case 2:
		return cond | 0x01000080 | below(4) << 21 | below(15) << 16 | low | below(15) << 8 | below(4) << 5 | below(15);   // the halfwords'
	case 3:
		return below(2) ? cond | 0x016f0f10 | low | below(15) : cond | 0x01000050 | below(4) << 21 | below(15) << 16 | low | below(15);   // CLZ, QADD
	case 4:
		if (!below(3)) {   // interrupts off or on, in the system's mode; or from a register, which mostly changes the mode as well
			return below(8) ? 0xe321f01f | below(4) << 6 : 0xe121f000 | below(15);
		}
		return below(2) ? cond | 0x010f0000 | low : cond | (below(2) ? 0x0128f000 | below(15) : 0x0328f000 | below(4096));   // MRS, MSR
	case 5:
	case 6:
	case 7:
		// LDR, STR and the byte's, by a constant or a shifted register
		return cond | 0x04000000 | (below(2) ? below(256) : 0x02000000 | below(5) << 7 | below(4) << 5 | below(8)) | below(32) << 20 | base() << 16 | d;
	case 8:
	case 9:
		return cond | 0x00400090 | (1 + below(3)) << 5 | below(2) << 24 | below(2) << 23 | below(4) << 20 | base() << 16 | below(7) << 13 | below(16) << 8 | below(15);
	case 10:
	case 11:
		return cond | 0x08000000 | below(4) << 23 | below(4) << 20 | base() << 16 | (below(8) ? any() & 0x70ff : any() & 0xffff);
	case 12:
		return cond | 0x01000090 | below(2) << 22 | below(15) << 16 | low | below(15);   // SWP
	case 13:
		return cond | 0x0a000000 | below(2) << 24 | ((below(3) ? below(12) : 0u - 3 - below(10)) & 0xffffff);   // B and BL, some back
	default: {
		uint32_t const how = below(3) == 0 ? 0x02000000 | below(4096) : below(4) ? below(32) << 7 | below(4) << 5 | m : s | 0x10 | below(4) << 5 | m;
		uint32_t op = below(16) << 21 | below(2) << 20;
		if ((op >> 23) == 2) {
			op |= 1u << 20;
		}
		return cond | how | op | n | d;
	}
	}
}

static uint16_t thumbInstruction(void) {
	switch (below(12)) {
	case 0:
		return (uint16_t) (0x4000 | below(16) << 6 | below(64));   // register operations
	case 1:
		return (uint16_t) (0x4400 | (below(8) ? below(3) : 3) << 8 | below(256));   // with the high registers, some of them BX and BLX
	case 2:
		return (uint16_t) (0xd000 | below(14) << 8 | (below(4) ? below(12) : 253 - below(10)));   // conditional branches
	case 3:
		return (uint16_t) (0xc000 | below(2) << 11 | below(8) << 8 | below(256));   // LDMIA, STMIA
	case 4:
		return (uint16_t) (0xb400 | below(2) << 11 | below(256));   // PUSH, POP
	case 5:
	case 6:
		return (uint16_t) (0x5000 + below(0x5000));   // loads and stores
	case 7:
		return (uint16_t) (0xf000 | below(2) << 11 | below(16));   // the halves of BL
	default:
		return (uint16_t) below(0x4000);   // shifts, sums and constants
	}
}

// (The tables are out of the programs' reach: a change to them counts only once the buffers are cleared)
enum { TABLES = 0x01F00000, READ_ONLY = 0x02000000, SYSTEMS = 0x02100000, NOTHING = 0x02200000 };

static void map(struct Plx* m) {
	uint32_t* const table = (uint32_t*) (void*) (m->ram + TABLES);
	for (uint32_t i = 0; i < TABLES >> 20; ++i) {
		table[i] = i << 20 | 3 << 10 | 0x12;
	}
	table[READ_ONLY >> 20] = 2 << 10 | 0x12;
	table[SYSTEMS >> 20] = 1 << 10 | 0x12;
	m->s.ttb = TABLES;
	m->s.dac = 1;
	m->s.control = 3;
	plxLoaded(m);
}

// What the programs did to the chip besides its processor and memory
static bool sameChip(const struct PlxState* a, const struct PlxState* b) {
	return a->dfsr == b->dfsr && a->ifsr == b->ifsr && a->far == b->far && a->irqLines == b->irqLines && a->nandAt == b->nandAt && a->nandCmd == b->nandCmd && a->spiIn == b->spiIn && !memcmp(a->timerCount, b->timerCount, sizeof a->timerCount) && !memcmp(a->reg, b->reg, sizeof a->reg);
}

static bool same(struct Plx* const* m, int program, int stretch, bool say) {
	const struct PlxCpu* const a = &m[0]->s.cpu;
	for (int w = 1; w < WAYS; ++w) {
		const struct PlxCpu* const b = &m[w]->s.cpu;
		if (!memcmp(a->r, b->r, sizeof(a->r)) && a->cpsr == b->cpsr && a->spsr == b->spsr && a->mode == b->mode && a->irqMasked == b->irqMasked && !memcmp(a->prefetch, b->prefetch, sizeof(a->prefetch)) && !memcmp(m[0]->ram + DATA, m[w]->ram + DATA, 0x4000) && sameChip(&m[0]->s, &m[w]->s)) {
			continue;
		}
		if (say) {
			printf("program %d, stretch %d: not the same with PLX_JIT=%s\n", program, stretch, ways[w]);
			for (int i = 0; i < 16; ++i) {
				printf("r%-2d %08x %08x%s\n", i, (unsigned) a->r[i], (unsigned) b->r[i], a->r[i] != b->r[i] ? " *" : "");
			}
			printf("cpsr %08x %08x, spsr %08x %08x, fetched %08x %08x, %08x %08x\n", (unsigned) a->cpsr, (unsigned) b->cpsr, (unsigned) a->spsr, (unsigned) b->spsr, (unsigned) a->prefetch[0], (unsigned) b->prefetch[0], (unsigned) a->prefetch[1], (unsigned) b->prefetch[1]);
			struct PlxState const *const c = &m[0]->s, *const d = &m[w]->s;
			printf("faults %x %x, %x %x at %08x %08x, interrupts %llx %llx, flash at %x %x\n", (unsigned) c->dfsr, (unsigned) d->dfsr, (unsigned) c->ifsr, (unsigned) d->ifsr, (unsigned) c->far, (unsigned) d->far, (unsigned long long) c->irqLines, (unsigned long long) d->irqLines, (unsigned) c->nandAt, (unsigned) d->nandAt);
			for (unsigned i = 0; i < sizeof c->reg / 4; ++i) {
				if (c->reg[i] != d->reg[i]) {
					printf("register %05x: %08x %08x\n", i * 4, (unsigned) c->reg[i], (unsigned) d->reg[i]);
				}
			}
		}
		return false;
	}
	return true;
}

static void begin(struct Plx* const* m, bool flush, uint32_t at, const uint8_t* code, const uint32_t* regs, uint32_t cpsr) {
	for (int w = 0; w < WAYS; ++w) {
		struct Plx* const t = m[w];
		if (flush) {
			plxJitFlush(t);
		}
		memset(t->ram, 0, 4096);   // (where faults go: what strays there would end most programs early)
		plxWrote(t, 0, 4096);
		memcpy(t->ram + at, code, PROGRAM);
		plxWrote(t, at, PROGRAM);
		t->s.cpu.halted = false;
		plx_cpuWriteCpsr(t, cpsr);
		t->s.cpu.irqMasked = true;
		memcpy(t->s.cpu.r, regs, 15 * sizeof(*regs));
		t->s.cpu.r[15] = RAM + at + (cpsr & PSR_T ? 2 : 4);
		plxRefetch(t);
	}
}

// The first instructions of a program that come out otherwise, one by one as the interpreter goes through them
static void narrow(struct Plx* const* m, const struct PlxState* chip, uint32_t at, const uint8_t* code, const uint32_t* regs, uint32_t cpsr) {
	unsigned count = 0;
	do {
		for (int w = 0; w < WAYS; ++w) {
			m[w]->s = *chip;
		}
		begin(m, true, at, code, regs, cpsr);
		++count;
		for (int w = 0; w < WAYS; ++w) {
			run(m[w], count);
		}
	} while (count < 400 && same(m, 0, 0, false));
	same(m, 0, (int) count, true);
	m[0]->s = *chip;
	begin(m, true, at, code, regs, cpsr);
	for (unsigned i = 0; i < count; ++i) {
		const struct PlxCpu* const cpu = &m[0]->s.cpu;
		bool const thumb = cpu->cpsr & PSR_T;
		printf("%08x %0*x cpsr %08x\n", (unsigned) (cpu->r[15] - (thumb ? 2 : 4)), thumb ? 4 : 8, (unsigned) cpu->prefetch[0], (unsigned) cpu->cpsr);
		run(m[0], 1);
	}
}

// Runs the interpreter, but no further than where the program has changed one of the next two instructions, which it has
// fetched: what is run then is for a flush to settle, and there is none here
static bool stepRuns(struct Plx* m, unsigned count) {
	for (unsigned i = 0; i < count; ++i) {
		run(m, 1);
		uint32_t const size = m->s.cpu.cpsr & PSR_T ? 2 : 4;
		for (uint32_t k = 0; k < 2; ++k) {
			uint32_t at = (m->s.cpu.r[15] + k * size - size) & ~(size - 1);
			if (at >> 30 && at >> 17 != 0xC0000000 >> 17) {   // (code from the flash's port: it moves on with every look at what comes next)
				return false;
			}
			if (m->s.control & 1 && at >= READ_ONLY && at < NOTHING) {   // (the first MB again)
				at &= 0xFFFFF;
			}
			uint32_t now = 0;
			if (at < PLX_RAM) {
				memcpy(&now, m->ram + at, size);
				if (now != m->s.cpu.prefetch[k]) {
					return false;
				}
			}
		}
	}
	return true;
}

// What is written to the flash is beside the state
static void shareFlash(struct Plx* const* m) {
	for (int w = 1; w < WAYS; ++w) {
		*m[w]->flash = *m[0]->flash;
		memcpy(m[w]->taken, m[0]->taken, sizeof m[w]->taken);
		m[w]->nextPage = m[0]->nextPage;
		m[w]->flashSeen = m[0]->flashSeen;
		m[w]->powerOn = m[0]->powerOn;
	}
}

// The others go on from where the interpreter is
static void follow(struct Plx* const* m) {
	shareFlash(m);
	for (int w = 1; w < WAYS; ++w) {
		plxLoading(m[w], m[0]->ram);
		m[w]->s = m[0]->s;
		memcpy(m[w]->ram, m[0]->ram, PLX_RAM);
		plxLoaded(m[w]);
		plxRefetch(m[w]);
	}
	plxRefetch(m[0]);
}

int main(int argc, char** argv) {
	int const programs = argc > 1 ? atoi(argv[1]) : 6000;
	seed = argc > 2 ? (uint32_t) atoi(argv[2]) * 2654435761u | 1 : 1;
	setvbuf(stdout, NULL, _IOLBF, 0);
	uint8_t* const nand = calloc(PLX_BLOCKS, PLX_BLOCK);
	struct PlxState* const chip = malloc(sizeof *chip);   // as it was before the program
	struct Plx* m[WAYS];
	for (int w = 0; w < WAYS; ++w) {
		setenv("PLX_JIT", ways[w], 1);
		m[w] = malloc(sizeof(**m));
		if (!nand || !chip || !m[w] || !plxInit(m[w], nand, (size_t) PLX_BLOCKS * PLX_BLOCK, NULL, 0)) {
			puts("no memory");
			return 1;
		}
	}
	printf("%s\n", m[1]->jit && m[2]->jit ? m[2]->jit->native ? "all three ways" : "no recompiler for this host, the operations twice" : "not all ways are there");
	int left = 0;
	bool const mapped = argc > 2 && !(atoi(argv[2]) & 1);
	for (int w = 0; mapped && w < WAYS; ++w) {
		map(m[w]);
	}
	for (int p = 0; p < programs; ++p) {
		bool const thumb = p & 1;
		uint8_t code[PROGRAM];
		for (int i = 0; i < PROGRAM; i += thumb ? 2 : 4) {
			uint32_t const it = thumb ? thumbInstruction() : armInstruction();
			memcpy(code + i, &it, thumb ? 2 : 4);
		}
		uint32_t regs[15];
		for (int i = 0; i < 15; ++i) {
			regs[i] = below(3) ? any() : below(64);
		}
		uint32_t const at = CODE + (uint32_t) p % 4096 * PROGRAM;
		for (int i = 8; i < 11; ++i) {
			regs[i] = RAM + (below(6) ? DATA + (below(4096) & ~3u) : at + (below(PROGRAM) & ~3u));
			if (mapped && !below(5)) {
				static const uint32_t places[3] = { READ_ONLY, SYSTEMS, NOTHING };
				regs[i] = places[below(3)] + DATA + (below(4096) & ~3u);
			}
			if (!mapped && !below(5)) {
				static const uint32_t places[5] = { 0xC0001800, 0xC0000800, 0xAC000000, 0xC0007800, 0xC0016000 };
				regs[i] = places[below(5)] + (below(256) & ~3u);
			}
		}
		regs[13] = RAM + DATA + 0x2000 + (below(1024) & ~3u);
		if (thumb) {
			for (int i = 0; i < 4; ++i) {
				regs[i] = regs[8 + below(3)];
			}
		}
		if (p % 64 == 1) {   // to the last address there is
			uint16_t const bx = 0x4700;
			memcpy(code, &bx, 2);
			regs[0] = ~0u;
		}
		uint32_t const cpsr = (any() & 0xf0000000u) | (p & 2 ? MODE_SYSTEM : MODE_USER) | PSR_I | PSR_F | (thumb ? PSR_T : 0);
		*chip = m[0]->s;
		begin(m, p % 4096 == 0, at, code, regs, cpsr);
		for (int s = 0; s < 6; ++s) {
			unsigned const count = 1 + below(60);
			if (!stepRuns(m[0], count)) {
				++left;
				follow(m);
				break;
			}
			for (int w = 1; w < WAYS; ++w) {
				run(m[w], count);
			}
			if (!same(m, p, s, true)) {
				narrow(m, chip, at, code, regs, cpsr);
				return 1;
			}
		}
	}
	for (int w = 1; w < WAYS; ++w) {
		if (memcmp(m[0]->ram, m[w]->ram, PLX_RAM)) {
			printf("memory isn't the same with PLX_JIT=%s\n", ways[w]);
			return 1;
		}
		if (memcmp(m[0]->flash, m[w]->flash, sizeof *m[0]->flash)) {
			printf("the flash isn't the same with PLX_JIT=%s\n", ways[w]);
			return 1;
		}
	}
	printf("%d programs, all the same; %d of them left when they changed what was already fetched\n", programs, left);
	for (int w = 0; w < WAYS; ++w) {
		plxFree(m[w]);
		free(m[w]);
	}
	free(nand);
	free(chip);
	return 0;
}
