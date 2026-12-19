/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Checks the µ'nSP against the worked examples in Sunplus's Programmer's Guide and the rules its
// instruction pages state. Built once per ISA (UNSP_ISA 10, 11, 12 or 20); prints each failure and exits 1
// if there was one.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unsp/unsp.h"

struct Bus {
	uint16_t mem[1 << 22];
	unsigned irq;
	bool fiq;
};

#define UNSP_NAME(x) cpu##x
#define UNSP_BUS struct Bus
#define UNSP_READ(m, a) ((m)->mem[(a) & 0x3FFFFF])
#define UNSP_WRITE(m, a, v) ((m)->mem[(a) & 0x3FFFFF] = (v))
#define UNSP_FIQ(m) ((m)->fiq)
#define UNSP_IRQ(m) ((m)->irq)
#include "unsp/unsp.inc"

static struct Bus bus;
static struct Unsp cpu;
static int failures;
static int cycles;

#define CHECK(what, got, want)                                                                           \
	do {                                                                                                 \
		unsigned long const g_ = (unsigned long) (got), w_ = (unsigned long) (want);                      \
		if (g_ != w_) {                                                                                  \
			printf("ISA %d: %s: %s is %lx, not %lx\n", UNSP_ISA, test, what, g_, w_);                     \
			failures++;                                                                                  \
		}                                                                                                \
	} while (0)

// Encodings, from the instruction set summary
enum { SP, R1, R2, R3, R4, BP, SR, PC };
#define ALU(op, rd, mode, low) ((uint16_t) ((op) << 12 | (rd) << 9 | (mode) << 6 | (low)))
#define IM6(op, rd, v) ALU(op, rd, 1, v)
#define REG(op, rd, rs) ALU(op, rd, 4, rs)
#define IM16(op, rd, rs) ALU(op, rd, 4, 1 << 3 | (rs))
#define A16R(op, rd, rs) ALU(op, rd, 4, 2 << 3 | (rs))
#define A16W(op, rd, rs) ALU(op, rd, 4, 3 << 3 | (rs))
#define AT(op, rd, d, at, rs) ALU(op, rd, 3, (d) << 5 | (at) << 3 | (rs))
#define SHIFT(op, rd, sft, n, rs) ((uint16_t) ((op) << 12 | (rd) << 9 | 1 << 8 | (sft) << 5 | ((n) - 1) << 3 | (rs)))
#define BRANCH(cond, back, v) ((uint16_t) ((cond) << 12 | 7 << 9 | (back) << 6 | (v)))
#define PUSH(rd, n, rs) ((uint16_t) (0xD000 | (rd) << 9 | 2 << 6 | (n) << 3 | (rs)))
#define POP(rd, n, rs) ((uint16_t) (0x9000 | (rd) << 9 | 2 << 6 | (n) << 3 | (rs)))
#define HALT BRANCH(14, 1, 1)
enum {
	ADD = 0, ADC = 1, SUB = 2, SBC = 3, CMP = 4, NEG = 6, XOR = 8, LOAD = 9, OR = 10, AND = 11, TEST = 12,
	STORE = 13, RETF = 0x9A90, RETI = 0x9A98, BREAK = 0xF160, NOP = 0xF165, DIVS = 0xF162, DIVQ = 0xF163,
	EXP = 0xF164, INT_BOTH = 0xF143, INT_OFF = 0xF140,
};

static const char* test;

// Runs code put at 0x8000 from reset until it reaches HALT (a jump to itself) or 10000 instructions
static void run(const char* name, const uint16_t* code, unsigned words) {
	test = name;
	memset(bus.mem, 0, sizeof(bus.mem));
	memcpy(&bus.mem[0x8000], code, words * 2);
	bus.mem[0xFFF7] = 0x8000;
	bus.mem[0xFFF5] = 0xB000;
	bus.mem[0xB000] = HALT;
	bus.irq = 0;
	bus.fiq = false;
	cpuReset(&bus, &cpu);
	cycles = 0;
	for (int n = 0; n < 10000; n++) {
		uint16_t const pc = cpu.r[PC];
		unsigned const cs = cpu.r[SR] & 63;
		if (bus.mem[cs << 16 | pc] == HALT) {
			return;
		}
		cycles += cpuStep(&bus, &cpu);
	}
	printf("ISA %d: %s: never halted\n", UNSP_ISA, name);
	failures++;
}

#define RUN(name, ...)                                                                                   \
	do {                                                                                                 \
		static const uint16_t c_[] = {__VA_ARGS__, HALT};                                                 \
		run(name, c_, sizeof(c_) / 2);                                                                   \
	} while (0)

static void arithmetic(void) {
	// 0x7FFF + 1: N set, S clear (the true sum is positive), no carry
	RUN("add overflow", IM16(LOAD, R1, R1), 0x7FFF, IM6(ADD, R1, 1));
	CHECK("R1", cpu.r[R1], 0x8000);
	CHECK("flags", cpu.r[SR] & 0x3C0, UNSP_N);
	// 0xFFFF + 1: zero with a carry
	RUN("add carry", IM16(LOAD, R1, R1), 0xFFFF, IM6(ADD, R1, 1));
	CHECK("flags", cpu.r[SR] & 0x3C0, UNSP_Z | UNSP_C);
	// 3 - 5 borrows: C clear, N and S set
	RUN("sub borrow", IM6(LOAD, R1, 3), IM6(SUB, R1, 5));
	CHECK("R1", cpu.r[R1], 0xFFFE);
	CHECK("flags", cpu.r[SR] & 0x3C0, UNSP_N | UNSP_S);
	// A 32-bit add from ADD then ADC: 0x0001FFFF + 0x00000001
	RUN("adc", IM16(LOAD, R1, R1), 0xFFFF, IM6(LOAD, R2, 1), IM6(ADD, R1, 1), IM6(ADC, R2, 0));
	CHECK("R1", cpu.r[R1], 0);
	CHECK("R2", cpu.r[R2], 2);
	// SBC is X + ~Y + C: 10 - 3 with C clear is 6
	RUN("sbc", IM6(LOAD, R1, 3), IM6(SUB, R1, 5), IM6(LOAD, R2, 10), IM6(SBC, R2, 3));
	CHECK("R2", cpu.r[R2], 6);
	// CMP keeps Rd, NEG and the logic operations leave S and C as they were
	RUN("cmp neg logic", IM6(LOAD, R1, 3), IM6(CMP, R1, 5), IM6(NEG, R2, 1), IM16(OR, R3, R2), 0x00F0,
	    IM16(XOR, R4, R3), 0xFFFF);
	CHECK("R1", cpu.r[R1], 3);
	CHECK("R2", cpu.r[R2], 0xFFFF);
	CHECK("R3", cpu.r[R3], 0xFFFF);
	CHECK("R4", cpu.r[R4], 0);
	CHECK("flags", cpu.r[SR] & 0x3C0, UNSP_Z | UNSP_S);
	// TEST sets Z without writing
	RUN("test", IM6(LOAD, R1, 0x10), IM6(TEST, R1, 0x0F));
	CHECK("R1", cpu.r[R1], 0x10);
	CHECK("flags", cpu.r[SR] & 0x3C0, UNSP_Z);
	// A result written to SR is SR, flags and all
	RUN("to sr", IM16(LOAD, SR, SR), 0x0040);
	CHECK("SR", cpu.r[SR], 0x0040);
}

static void branches(void) {
	// Signed against unsigned after CMP 1, -1: below as signed is false, above as unsigned is false
	RUN("signed compare", IM6(LOAD, R1, 1), IM16(CMP, R1, R1), 0xFFFF, BRANCH(11, 0, 1), IM6(LOAD, R2, 1),
	    BRANCH(9, 0, 1), IM6(LOAD, R3, 1));
	CHECK("R2 (JG taken)", cpu.r[R2], 0);
	CHECK("R3 (JA not taken)", cpu.r[R3], 1);
	// A count down loop: R1 from 5, R2 counts the passes
	RUN("loop", IM6(LOAD, R1, 5), IM6(ADD, R2, 1), IM6(SUB, R1, 1), BRANCH(4, 1, 3));
	CHECK("R2", cpu.r[R2], 5);
	// A taken and an untaken branch's cycles
	RUN("branch cycles", IM6(CMP, R1, 0), BRANCH(4, 0, 0));
	CHECK("cycles", cycles, UNSP_T_IM6 + UNSP_T_SKIP);
	// An ALU write to PC jumps and leaves the flags
	RUN("pc write", IM6(CMP, R1, 1), IM16(LOAD, PC, PC), 0x8005, IM6(LOAD, R2, 1), IM6(LOAD, R2, 2),
	    IM6(LOAD, R3, 3));
	CHECK("R2", cpu.r[R2], 0);
	CHECK("R3", cpu.r[R3], 3);
	CHECK("flags", cpu.r[SR] & 0x3C0, UNSP_S);
}

static void memory(void) {
	// [BP+IM6], [A6], [A16] both ways and [Rs++]
	RUN("addressing", IM16(LOAD, BP, BP), 0x1000, IM6(LOAD, R1, 7), ALU(STORE, R1, 0, 2), IM6(LOAD, R2, 9),
	    ALU(STORE, R2, 7, 0x30), ALU(LOAD, R3, 0, 2), ALU(ADD, R3, 7, 0x30), A16W(ADD, R3, R1), 0x2000,
	    IM16(LOAD, R4, R4), 0x2000, AT(LOAD, R1, 0, 2, R4), AT(ADD, R1, 0, 0, R4));
	CHECK("[BP+2]", bus.mem[0x1002], 7);
	CHECK("[0x30]", bus.mem[0x30], 9);
	CHECK("R3", cpu.r[R3], 16);
	CHECK("[0x2000]", bus.mem[0x2000], 23);
	CHECK("R1", cpu.r[R1], 23);
	CHECK("R4", cpu.r[R4], 0x2001);
	// [A16] = Rs - Rd: Rs is the first operand
	RUN("a16 sub", IM6(LOAD, R1, 10), IM6(LOAD, R3, 3), A16W(SUB, R3, R1), 0x2100);
	CHECK("[0x2100]", bus.mem[0x2100], 7);
	// D:[Rs++] at 0xFFFF in page 2: ISA 1.0 wraps in the page, later ones carry into DS
	RUN("ds carry", IM16(LOAD, SR, SR), 2 << 10, IM16(LOAD, R1, R1), 0xFFFF, AT(LOAD, R2, 1, 2, R1));
	CHECK("R1", cpu.r[R1], 0);
	CHECK("DS", cpu.r[SR] >> 10, UNSP_ISA == 10 ? 2 : 3);
	// ++Rs and Rs--
	RUN("pre and post", IM16(LOAD, R1, R1), 0x3000, IM6(LOAD, R2, 5), AT(STORE, R2, 0, 3, R1),
	    AT(STORE, R2, 0, 1, R1));
	CHECK("[0x3001]", bus.mem[0x3001], 5);
	CHECK("R1", cpu.r[R1], 0x3000);
}

static void shifts(void) {
	// R2 = R1 ASR 2, LSL 2, LSR 2 and ROR 1 through the shift buffer
	RUN("asr", IM16(LOAD, R1, R1), 0x8003, SHIFT(LOAD, R2, 1, 2, R1));
	CHECK("R2", cpu.r[R2], 0xE000);
	CHECK("SB", cpu.sb[UNSP_SB_USER], 0xC);
	RUN("lsl", IM16(LOAD, R1, R1), 0xC001, SHIFT(LOAD, R2, 2, 2, R1));
	CHECK("R2", cpu.r[R2], 0x0004);
	CHECK("SB", cpu.sb[UNSP_SB_USER], 0x3);
	RUN("lsr then rol", IM16(LOAD, R1, R1), 0x0003, SHIFT(LOAD, R2, 3, 2, R1), IM6(LOAD, R3, 0),
	    SHIFT(LOAD, R4, 4, 2, R3));
	CHECK("R2", cpu.r[R2], 0);
	CHECK("R4", cpu.r[R4], 3);
	RUN("ror", IM6(LOAD, R1, 1), SHIFT(LOAD, R2, 5, 1, R1), SHIFT(LOAD, R3, 5, 4, R1));
	CHECK("R2", cpu.r[R2], 0);
	CHECK("R3", cpu.r[R3], 0x8000);
	// Shifting into an add: R3 += R1 LSL 4
	RUN("shift add", IM6(LOAD, R1, 1), IM6(LOAD, R3, 1), SHIFT(ADD, R3, 2, 4, R1));
	CHECK("R3", cpu.r[R3], 17);
}

static void stack(void) {
	// PUSH R1, R4 then POP them back in other registers' places, SP back where it was
	RUN("push pop", IM16(LOAD, SP, SP), 0x0800, IM6(LOAD, R1, 1), IM6(LOAD, R2, 2), IM6(LOAD, R3, 3),
	    IM6(LOAD, R4, 4), PUSH(R4, 4, SP), IM6(LOAD, R1, 0), IM6(LOAD, R4, 0), POP(SP, 4, SP));
	CHECK("[0x800]", bus.mem[0x800], 4);
	CHECK("[0x7FD]", bus.mem[0x7FD], 1);
	CHECK("SP", cpu.r[SP], 0x800);
	CHECK("R1", cpu.r[R1], 1);
	CHECK("R4", cpu.r[R4], 4);
	// POP sets N and Z from the last register
	RUN("pop flags", IM16(LOAD, SP, SP), 0x0800, PUSH(R1, 1, SP), IM6(LOAD, R1, 1), POP(SP, 1, SP));
	CHECK("flags", cpu.r[SR] & 0x3C0, UNSP_Z);
	// CALL to page 1 and RETF back
	static const uint16_t code[] = {IM16(LOAD, SP, SP), 0x0800, 0xF041, 0x0000, IM6(LOAD, R2, 2), HALT};
	test = "call retf";
	memset(bus.mem, 0, sizeof(bus.mem));
	memcpy(&bus.mem[0x8000], code, sizeof(code));
	bus.mem[0x10000] = IM6(LOAD, R1, 1);
	bus.mem[0x10001] = RETF;
	bus.mem[0xFFF7] = 0x8000;
	cpuReset(&bus, &cpu);
	for (int n = 0; n < 8; n++) {
		cpuStep(&bus, &cpu);
	}
	CHECK("R1", cpu.r[R1], 1);
	CHECK("R2", cpu.r[R2], 2);
	CHECK("SP", cpu.r[SP], 0x800);
	CHECK("CS", cpu.r[SR] & 63, 0);
}

static void multiply(void) {
	// MR = R1 * R2: -2 * 3 signed, 0xFFFE * 3 with R1 unsigned
	RUN("mul ss", IM16(LOAD, R1, R1), 0xFFFE, IM6(LOAD, R2, 3), (uint16_t) (0xF108 | R1 << 9 | R2));
	CHECK("MR", (unsigned) cpu.r[R4] << 16 | cpu.r[R3], 0xFFFFFFFA);
	RUN("mul us", IM16(LOAD, R1, R1), 0xFFFE, IM6(LOAD, R2, 3), (uint16_t) (0xF008 | R1 << 9 | R2));
	CHECK("MR", (unsigned) cpu.r[R4] << 16 | cpu.r[R3], 0x2FFFA);
	// MR = [R1] * [R2], 3: 1*4 + 2*5 + 3*6, with FIR_MOV's move of R1's words
	RUN("muls", IM16(LOAD, R1, R1), 0x1000, IM16(LOAD, R2, R2), 0x2000, IM6(LOAD, R3, 1),
	    AT(STORE, R3, 0, 2, R1), IM6(LOAD, R3, 2), AT(STORE, R3, 0, 2, R1), IM6(LOAD, R3, 3),
	    AT(STORE, R3, 0, 2, R1), IM6(LOAD, R3, 4), AT(STORE, R3, 0, 2, R2), IM6(LOAD, R3, 5),
	    AT(STORE, R3, 0, 2, R2), IM6(LOAD, R3, 6), AT(STORE, R3, 0, 2, R2), IM16(LOAD, R1, R1), 0x1000,
	    IM16(LOAD, R2, R2), 0x2000, (uint16_t) (0xF180 | R1 << 9 | 3 << 3 | R2));
	CHECK("MR", (unsigned) cpu.r[R4] << 16 | cpu.r[R3], 32);
	CHECK("R1", cpu.r[R1], 0x1003);
	CHECK("[0x1000..2]", bus.mem[0x1000] << 8 | bus.mem[0x1001] << 4 | bus.mem[0x1002], 0x112);
}

static void interrupts(void) {
	// IRQ3 and IRQ5 together: IRQ3 is taken, with PC and SR pushed, and RETI comes back
	static const uint16_t code[] = {IM16(LOAD, SP, SP), 0x0800, INT_BOTH, NOP, IM6(LOAD, R2, 2), HALT};
	test = "irq";
	memset(bus.mem, 0, sizeof(bus.mem));
	memcpy(&bus.mem[0x8000], code, sizeof(code));
	bus.mem[0xFFF7] = 0x8000;
	bus.mem[0xFFFB] = 0x9000;
	bus.mem[0x9000] = IM6(ADD, R1, 1);
	bus.mem[0x9001] = RETI;
	cpuReset(&bus, &cpu);
	cpuStep(&bus, &cpu);
	cpuStep(&bus, &cpu);
	bus.irq = 0x28;
	CHECK("entry cycles", cpuStep(&bus, &cpu), 8);
	CHECK("PC", cpu.r[PC], 0x9000);
	CHECK("[0x800] (PC)", bus.mem[0x800], 0x8003);
	CHECK("inIrq", cpu.inIrq, 1);
	cpuStep(&bus, &cpu);
	CHECK("PC (IRQ5 waits)", cpu.r[PC], 0x9001);
	bus.irq = 0;
	cpuStep(&bus, &cpu);
	CHECK("PC after RETI", cpu.r[PC], 0x8003);
	CHECK("inIrq after RETI", cpu.inIrq, 0);
	CHECK("SP", cpu.r[SP], 0x800);
	// FIQ interrupts an IRQ handler
	bus.irq = 0x01;
	bus.mem[0xFFF8] = 0x9000;
	bus.mem[0xFFF6] = 0xA000;
	bus.mem[0xA000] = RETI;
#if UNSP_ISA >= 20
	// 2.0 runs an instruction after RETI before the next interrupt
	cpuStep(&bus, &cpu);
	CHECK("PC (ran after RETI)", cpu.r[PC], 0x8004);
#endif
	cpuStep(&bus, &cpu);
	bus.fiq = true;
	cpuStep(&bus, &cpu);
	CHECK("PC in FIQ", cpu.r[PC], 0xA000);
	CHECK("inFiq", cpu.inFiq, 1);
	bus.fiq = false;
	cpuStep(&bus, &cpu);
	CHECK("PC back in IRQ", cpu.r[PC], 0x9000);
	CHECK("still inIrq", cpu.inIrq, 1);
	// BREAK goes through 0xFFF5
	RUN("break", IM16(LOAD, SP, SP), 0x0800, BREAK);
	CHECK("PC", cpu.r[PC], 0xB000);
}

#if UNSP_ISA >= 12
static void isa12(void) {
	// The guide's unsigned division example: 0x00031713 / 0x0625 is 0x80
	RUN("divq", IM6(LOAD, R4, 3), IM16(LOAD, R3, R3), 0x1713, IM16(LOAD, R2, R2), 0x0625, IM6(LOAD, R1, 1),
	    (uint16_t) (0xE000 | R4 << 9 | 0x100 | 2 << 4 | 8 | R1), (uint16_t) (0xE000 | R3 << 9 | 0x100 | 3 << 4 | 8 | R1),
	    IM6(LOAD, R1, 0), DIVQ, IM6(ADD, R1, 1), IM6(CMP, R1, 16), BRANCH(4, 1, 4));
	CHECK("quotient", cpu.r[R3], 0x80);
	// The signed one: 0xFFFF1713 / 0x0625 is -38
	RUN("divs", IM16(LOAD, R4, R4), 0xFFFF, IM16(LOAD, R3, R3), 0x1713, IM16(LOAD, R2, R2), 0x0625,
	    IM6(LOAD, R1, 1), (uint16_t) (0xE000 | R4 << 9 | 0x100 | 2 << 4 | 8 | R1),
	    (uint16_t) (0xE000 | R3 << 9 | 0x100 | 3 << 4 | 8 | R1), IM6(LOAD, R1, 0), DIVS, DIVQ, IM6(ADD, R1, 1),
	    IM6(CMP, R1, 15), BRANCH(4, 1, 4));
	CHECK("quotient", cpu.r[R3], 0xFFDA);
	// EXP's examples: 1111_0111_0111_0000 gives 3, 0000_0000_0100_1111 gives 8
	RUN("exp", IM16(LOAD, R4, R4), 0xF770, EXP, REG(LOAD, R1, R2), IM16(LOAD, R4, R4), 0x004F, EXP);
	CHECK("R1", cpu.r[R1], 3);
	CHECK("R2", cpu.r[R2], 8);
	// SETB, CLRB, INVB and TSTB on a register and in memory
	RUN("bits", IM6(LOAD, R1, 0), (uint16_t) (0xE000 | R1 << 9 | 0x40 | 1 << 4 | 10),
	    (uint16_t) (0xE000 | R1 << 9 | 0x40 | 3 << 4 | 0), IM16(LOAD, R2, R2), 0x1000,
	    (uint16_t) (0xE000 | R2 << 9 | 0x180 | 1 << 4 | 13), (uint16_t) (0xE000 | R2 << 9 | 0x180 | 0 << 4 | 12));
	CHECK("R1", cpu.r[R1], 0x401);
	CHECK("[0x1000]", bus.mem[0x1000], 0x2000);
	CHECK("Z (bit 12 was 0)", cpu.r[SR] & UNSP_Z, UNSP_Z);
	// A 32-bit LSR of MR by 4 from the two halves
	RUN("lsft", IM16(LOAD, R4, R4), 0x1234, IM16(LOAD, R3, R3), 0x5678, IM6(LOAD, R1, 4),
	    (uint16_t) (0xE000 | R3 << 9 | 0x100 | 4 << 4 | 8 | R1), (uint16_t) (0xE000 | R4 << 9 | 0x100 | 5 << 4 | 8 | R1));
	CHECK("MR", (unsigned) cpu.r[R4] << 16 | cpu.r[R3], 0x01234567);
	// FR round trip and SECBANK's swap of R1-R4
	RUN("fr secbank", IM6(LOAD, R1, 1), 0xF14B, IM6(LOAD, R1, 2), 0xF14A, (uint16_t) (0xF030 | R2));
	CHECK("R1", cpu.r[R1], 1);
	CHECK("bank R1", cpu.bank[0], 2);
	CHECK("FR", cpu.r[R2], 0x0008);
	// DS = IM6 and Rs = DS
	RUN("ds", (uint16_t) (0xFE00 | 0x2A), (uint16_t) (0xF020 | R1));
	CHECK("R1", cpu.r[R1], 0x2A);
}
#endif

#if UNSP_ISA >= 20
#define EXT 0xFF80
#define XREG(op, ra, rb) ((uint16_t) ((op) << 12 | ((ra) & 7) << 9 | ((ra) & 8) << 5 | (rb)))
#define XIM16(op, ra, rb) ((uint16_t) (XREG(op, ra, rb) | 1 << 6))
#define XA16(op, ra, rb, w) ((uint16_t) (XREG(op, ra, rb) | 1 << 6 | 1 << 5 | (w) << 4))
#define XSTACK(push, rx, n, rb) ((uint16_t) ((push) << 15 | ((n) & 7) << 12 | ((rx) & 7) << 9 | 0x20 | (rb)))
#define XRX(op, rx, mode, low) ((uint16_t) ((op) << 12 | ((rx) & 7) << 9 | (mode) << 6 | (low)))
#define XAT(op, rx, d, at, ry) XRX(op, rx, 2, (d) << 5 | (at) << 3 | ((ry) & 7))

static void isa20(void) {
	// The LOAD page's examples, R10 = 0x28 and R12 = 0x2400, in 2 and 3 cycles
	RUN("ext load", EXT, XRX(LOAD, 10, 6, 0x28), EXT, XIM16(LOAD, 12, 0), 0x2400);
	CHECK("R10", cpu.r[10], 0x28);
	CHECK("R12", cpu.r[12], 0x2400);
	CHECK("cycles", cycles, 5);
	// PUSH R8, R12 to [SP] then POP R12, R15 from [SP], the PUSH and POP pages' pictures
	RUN("ext push pop", IM16(LOAD, SP, SP), 0x0800, EXT, XRX(LOAD, 8, 6, 1), EXT, XRX(LOAD, 9, 6, 2), EXT,
	    XRX(LOAD, 10, 6, 3), EXT, XRX(LOAD, 11, 6, 4), EXT, XRX(LOAD, 12, 6, 5), EXT, XSTACK(1, 12, 5, SP), EXT,
	    XSTACK(0, 11, 4, SP));
	CHECK("[0x800]", bus.mem[0x800], 5);
	CHECK("[0x7FC]", bus.mem[0x7FC], 1);
	CHECK("R12..R15", cpu.r[12] << 12 | cpu.r[13] << 8 | cpu.r[14] << 4 | cpu.r[15], 0x1234);
	CHECK("SP", cpu.r[SP], 0x7FF);
	// Indirect, register, [A16], [BP+IM6] and [A6] forms
	RUN("ext forms", EXT, XIM16(LOAD, 8, 0), 0x1234, EXT, XIM16(LOAD, 9, 0), 0x1000, EXT, XAT(STORE, 8, 0, 2, 9),
	    EXT, XIM16(LOAD, 11, 0), 0x1000, EXT, XAT(LOAD, 10, 0, 2, 11), IM6(LOAD, R1, 3), EXT, XREG(ADD, R1, 13),
	    EXT, XREG(ADD, 13, R1), EXT, XA16(LOAD, 15, 0, 0), 0x1000, IM6(LOAD, BP, 0x20), EXT, XRX(STORE, 10, 3, 3),
	    EXT, XRX(LOAD, 14, 7, 0x23));
	CHECK("[0x1000]", bus.mem[0x1000], 0x1234);
	CHECK("R9", cpu.r[9], 0x1001);
	CHECK("R10", cpu.r[10], 0x1234);
	CHECK("R11", cpu.r[11], 0x1001);
	CHECK("R13", cpu.r[13], 3);
	CHECK("R15", cpu.r[15], 0x1234);
	CHECK("R14", cpu.r[14], 0x1234);
	// SETB [A16], 7
	RUN("bit a16", 0xF257, 0x1005);
	CHECK("[0x1005]", bus.mem[0x1005], 0x80);
	CHECK("Z (bit 7 was 0)", cpu.r[SR] & UNSP_Z, UNSP_Z);
}
#endif

int main(void) {
	arithmetic();
	branches();
	memory();
	shifts();
	stack();
	multiply();
	interrupts();
#if UNSP_ISA >= 12
	isa12();
#endif
#if UNSP_ISA >= 20
	isa20();
#endif
	if (failures) {
		printf("ISA %d: %d failed\n", UNSP_ISA, failures);
		return 1;
	}
	printf("ISA %d: all passed\n", UNSP_ISA);
	return 0;
}
