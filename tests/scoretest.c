/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Runs short S+core programs from a flat 64 KB memory and checks registers, flags and memory: the
// 32-bit encoding, a 32-bit constant, add with carry and overflow, the counted branch, push and pop,
// a 16-bit pair, multiply and divide, a parallel pair picked by T, and an interrupt's entry and
// return. Prints each failure and exits 1 if there was one.

#include "spg29x/score.h"

#include <stdio.h>
#include <string.h>

static uint8_t mem[0x10000];
static int failures;

uint32_t scoreRead32(void* bus, uint32_t a) {
	(void) bus;
	a &= 0xFFFC;
	return (uint32_t) mem[a] | (uint32_t) mem[a + 1] << 8 | (uint32_t) mem[a + 2] << 16 | (uint32_t) mem[a + 3] << 24;
}
uint16_t scoreRead16(void* bus, uint32_t a) {
	(void) bus;
	a &= 0xFFFE;
	return (uint16_t) (mem[a] | mem[a + 1] << 8);
}
uint8_t scoreRead8(void* bus, uint32_t a) {
	(void) bus;
	return mem[a & 0xFFFF];
}
void scoreWrite32(void* bus, uint32_t a, uint32_t v) {
	(void) bus;
	a &= 0xFFFC;
	for (int i = 0; i < 4; i++) mem[a + i] = (uint8_t) (v >> (i * 8));
}
void scoreWrite16(void* bus, uint32_t a, uint16_t v) {
	(void) bus;
	a &= 0xFFFE;
	mem[a] = (uint8_t) v;
	mem[a + 1] = (uint8_t) (v >> 8);
}
void scoreWrite8(void* bus, uint32_t a, uint8_t v) {
	(void) bus;
	mem[a & 0xFFFF] = v;
}

static void check(const char* what, uint32_t got, uint32_t want) {
	if (got != want) {
		printf("%s: got %08x, want %08x\n", what, got, want);
		failures++;
	}
}

// A 32-bit instruction from its 30-bit form
static uint32_t w32(uint32_t c) {
	return 0x80008000u | (c & 0x7FFF) | ((c & 0x3FFF8000u) << 1);
}
static uint32_t iform(unsigned group, unsigned rd, unsigned f3, uint32_t imm, unsigned cu) {
	return w32(group << 25 | rd << 20 | f3 << 17 | (imm & 0xFFFF) << 1 | cu);
}
static uint32_t special(unsigned rd, unsigned ra, unsigned rb, unsigned f6, unsigned cu) {
	return w32(rd << 20 | ra << 15 | rb << 10 | f6 << 1 | cu);
}
static uint32_t branch(unsigned cond, int32_t halfwords) {
	uint32_t const d = (uint32_t) halfwords & 0x7FFFF;
	return w32(4u << 25 | ((d >> 9) & 0x3FF) << 15 | cond << 10 | (d & 0x1FF) << 1);
}
static uint32_t cr(unsigned rd, unsigned crn, unsigned op) {
	return w32(6u << 25 | rd << 20 | crn << 15 | op);
}

static struct Score c;
static uint32_t at;

static void put(uint32_t w) {
	scoreWrite32(NULL, at, w);
	at += 4;
}
// Runs from pc until it reaches the end of what was put
static void run(uint32_t pc) {
	c.pc = pc;
	for (int i = 0; i < 1000 && c.pc != at; i++) {
		scoreRun(&c, NULL, SCORE_STEP_CYCLES);
	}
	check("program ends", c.pc, at);
}

int main(void) {
	scoreReset(&c, 0);
	check("ldi encoding", iform(1, 4, 6, 0x1234, 0), 0x8498A468);

	at = 0;
	put(iform(1, 4, 6, 0x1234, 0));            // ldi r4, 0x1234
	put(iform(5, 5, 6, 0x8000, 0));            // ldis r5, 0x8000
	put(iform(1, 5, 5, 0x0001, 0));            // ori r5, 1
	put(special(6, 5, 5, 0x08, 1));            // add.c r6, r5, r5
	run(0);
	check("ldi", c.r[4], 0x1234);
	check("ldis + ori", c.r[5], 0x80000001);
	check("add.c", c.r[6], 2);
	check("add.c flags", c.cr[SCORE_CR] & 15, SCORE_C | SCORE_V);

	// Counted loop: the loop register at 3 runs the body four times
	scoreReset(&c, 0);
	at = 0;
	put(iform(1, 1, 6, 3, 0));                 // ldi r1, 3
	put(special(0, 1, 0, 0x29, 0));            // mtsr r1, sr0
	put(iform(1, 7, 0, 1, 0));                 // addi r7, 1
	put(branch(14, -2));                       // bcnz back to the addi
	run(0);
	check("counted loop", c.r[7], 4);
	check("loop register", c.sr[0], 0);

	// 16-bit pair: ldiu! r3, 0x5A then push! r3, [r0]; pop! r8, [r0]
	scoreReset(&c, 0);
	at = 0;
	c.r[0] = 0x1000;
	put(0x5000u | 3 << 8 | 0x5A | (uint32_t) (0x2000u | 3 << 8 | 0 << 4 | 0xE) << 16);
	put(0x2000u | 8 << 8 | 0 << 4 | 0xA);      // pop! r8, [r0]; nop!
	run(0);
	check("ldiu!", c.r[3], 0x5A);
	check("push! stored", scoreRead32(NULL, 0xFFC), 0x5A);
	check("pop!", c.r[8], 0x5A);
	check("stack back", c.r[0], 0x1000);

	// Multiply and divide
	scoreReset(&c, 0);
	at = 0;
	c.r[1] = 0xFFFFFFFE;   // -2
	c.r[2] = 7;
	put(special(0, 1, 2, 0x20, 0));            // mul r1, r2
	put(special(9, 0, 1, 0x24, 0));            // mfcel r9
	put(special(10, 0, 2, 0x24, 0));           // mfceh r10
	put(special(0, 2, 1, 0x22, 0));            // div r2, r1: 7 / -2
	put(special(11, 0, 1, 0x24, 0));           // mfcel r11
	put(special(12, 0, 2, 0x24, 0));           // mfceh r12
	run(0);
	check("mul low", c.r[9], 0xFFFFFFF2);
	check("mul high", c.r[10], 0xFFFFFFFF);
	check("div quotient", c.r[11], 0xFFFFFFFD);
	check("div remainder", c.r[12], 1);

	// A parallel pair runs its low half when T is set, its high half when not
	scoreReset(&c, 0);
	at = 0;
	c.cr[SCORE_CR] = SCORE_T;
	put(0x80000000u | (0x5000u | 1 << 8 | 0x11) | (uint32_t) (0x5000u | 1 << 8 | 0x22) << 16);
	run(0);
	check("parallel pair, T set", c.r[1], 0x11);
	at = 0;
	c.cr[SCORE_CR] = 0;
	put(0x80000000u | (0x5000u | 1 << 8 | 0x11) | (uint32_t) (0x5000u | 1 << 8 | 0x22) << 16);
	run(0);
	check("parallel pair, T clear", c.r[1], 0x22);

	// An interrupt: line 5 with vectors at 0x200, four bytes a slot, then rte
	scoreReset(&c, 0);
	c.cr[SCORE_EXCPVEC] = 0;
	c.cr[SCORE_PSR] = 1;
	c.cr[SCORE_CR] = SCORE_Z | SCORE_C;
	at = 0x214;
	put(cr(0, 0, 0x84));                       // rte at line 5's slot
	scoreIrq(&c, 5);
	c.pc = 0x100;
	scoreRun(&c, NULL, SCORE_STEP_CYCLES);
	check("vector", c.pc, 0x214);
	check("cause and line", c.cr[SCORE_ECR], 20 | 5u << 18);
	check("return address", c.cr[SCORE_EPC], 0x100);
	check("interrupts off", c.cr[SCORE_PSR] & 15, 1u << 2);
	check("flags banked", c.cr[SCORE_CR] & 0x3FF, (SCORE_Z | SCORE_C) << 5);
	scoreRun(&c, NULL, SCORE_STEP_CYCLES);
	check("rte returns", c.pc, 0x100);
	check("rte status", c.cr[SCORE_PSR] & 3, 1);
	check("rte flags", c.cr[SCORE_CR] & 31, SCORE_Z | SCORE_C);

	if (failures == 0) {
		printf("scoretest: OK\n");
	}
	return failures ? 1 : 0;
}
