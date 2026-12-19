/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_PLUG_UNSP_H
#define ARQ_PLUG_UNSP_H

#include <stdbool.h>
#include <stdint.h>

// Sunplus's µ'nSP, the 16-bit CPU in the SPG2xx and SPG110 (ISA 1.0 to 1.2) and, as ISA 2.0, in the
// GPL16250: its registers. The instructions are in unsp.inc, which each machine includes with its bus
// defined (unsp.inc lists what), so they are inlined into every instruction. Written in Arqulators' shared
// style so it can move to cpu/unsp unchanged.

// The registers by number, as instructions name them; ISA 2.0 adds R8-R15 as 8-15
enum { UNSP_SP, UNSP_R1, UNSP_R2, UNSP_R3, UNSP_R4, UNSP_BP, UNSP_SR, UNSP_PC };

// The status register: the data segment (bits 15-10), the flags, the code segment (bits 5-0)
enum { UNSP_N = 1 << 9, UNSP_Z = 1 << 8, UNSP_S = 1 << 7, UNSP_C = 1 << 6 };

// Whose shift buffer a shift uses: the program's, an IRQ handler's or the FIQ handler's
enum { UNSP_SB_USER, UNSP_SB_IRQ, UNSP_SB_FIQ };

struct Unsp {
	uint16_t r[16];
	// ISA 1.2's second bank of R1-R4, which SECBANK ON swaps in
	uint16_t bank[4];
	// The 4-bit shift buffers a shift's bits pass through, one for each context
	uint8_t sb[3];
	bool fiqEnabled, irqEnabled;
	// FIR_MOV: MULS moves its first array along a word as it goes (on after reset)
	bool firMove;
	// Inside the FIQ handler (until RETI), and how many IRQ handlers are entered and not yet left (more
	// than one only with IRQNEST)
	bool inFiq;
	uint8_t inIrq;
	// ISA 1.2's flag register: SECBANK, FRACTION, IRQNEST, the IRQ priority (0-8) and DIVS/DIVQ's AQ
	bool secondBank, fraction, irqNest, aq;
	uint8_t priority;
	// ISA 2.0 takes no interrupt straight after RETI or an [A16] access: the next instruction runs first
	bool hold;
};

#endif
