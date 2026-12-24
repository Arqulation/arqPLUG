/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Sunplus's S+core 7 (docs/notes/score.md): 32 registers, 16- and 32-bit instructions mixed in one
// stream, flags in control register 1, a one-level exception bank in the status and flag registers,
// and 63 interrupt lines vectored one slot each

enum {
	SCORE_PSR = 0, SCORE_CR = 1, SCORE_ECR = 2, SCORE_EXCPVEC = 3, SCORE_CCR = 4, SCORE_EPC = 5, SCORE_EMA = 6, SCORE_LDMPFN = 16,
	SCORE_V = 1, SCORE_C = 2, SCORE_Z = 4, SCORE_N = 8, SCORE_T = 16,
	SCORE_STEP_CYCLES = 6   // every step, as the model this is compared with charges
};

// What a save state holds
struct Score {
	uint32_t r[32], cr[32], sr[3];
	uint32_t ceh, cel;
	uint32_t pc;
	uint64_t pending;   // a bit for each interrupt line, kept until taken
};

// The machine's bus, the address as the CPU puts it out
uint8_t scoreRead8(void* bus, uint32_t a);
uint16_t scoreRead16(void* bus, uint32_t a);
uint32_t scoreRead32(void* bus, uint32_t a);
void scoreWrite8(void* bus, uint32_t a, uint8_t v);
void scoreWrite16(void* bus, uint32_t a, uint16_t v);
void scoreWrite32(void* bus, uint32_t a, uint32_t v);

void scoreReset(struct Score* c, uint32_t pc);
// Latches line 1-63 until the CPU takes it
void scoreIrq(struct Score* c, unsigned line);
// Debugging: when set, the last 64 jumps (from, to) are kept in scoreJumps, newest at scoreJumpAt - 1
extern int scoreTrace;
// And when scoreWatched is set, it is called at each jump to one of these addresses
extern uint32_t scoreWatch[4];
extern void (*scoreWatched)(const struct Score*, uint32_t from);
extern void (*scoreSemihostOut)(const char* text, uint32_t length);
extern uint32_t scoreJumps[64][2];
extern unsigned scoreJumpAt;
// Runs steps until at least cycles have gone, and gives how many went
int scoreRun(struct Score* c, void* bus, int cycles);
