/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The µ'nSP, an instruction at a time, from Sunplus's µ'nSP Programmer's Guide (V2.6, November 2005):
// chapter 2 for ISA 1.1, 3 for 1.0, 4 for 1.2, and the instruction set summary on its pages 136-137 for
// the encodings. Included by each machine after it defines:
//   UNSP_NAME(x)         a prefix for the functions made here (e.g. spgCpu##x)
//   UNSP_BUS             the type passed through to the bus (the machine)
//   UNSP_READ(m, a)      the word at a (22 bits)
//   UNSP_WRITE(m, a, v)  a word written
//   UNSP_FIQ(m)          the FIQ line: true asks for a fast interrupt
//   UNSP_IRQ(m)          the IRQ lines, IRQ0 in bit 0 to IRQ7 in bit 7 (IRQ7 is the UART's on ISA 1.0 and 1.1)
//   UNSP_QUIET(m)        optional: true when it's known that neither line is up
//   UNSP_ISA             10, 11, 12 or 20
//   UNSP_TIMING          optional: the ISA whose cycle counts to charge (10, 11 for 1.1 and 1.2, or 20),
//                        if not UNSP_ISA's own
// and gets UNSP_NAME(Step)(m, c), which runs one instruction, or the call an interrupt makes, and gives its
// CPU cycles, UNSP_NAME(Reset)(m, c), and UNSP_NAME(Loaded)(c) to call after a save state is put back into
// c (a crafted one checked, a saved one unchanged).
//
// ISA 1.0 keeps CS and DS as they are when the code or a D: pointer crosses a 64K-word page; 1.1 carries
// into them. 1.2 adds the flag register and the instructions on pages 136-137 that 1.1 lacks. 2.0
// (chapter 6, encodings on pages 170-172) adds R8-R15 and the instructions behind the 0xFF80 prefix, and
// runs most instructions in a cycle or two. Anything an ISA doesn't define runs as a 2-cycle no-op.
// Interrupts are taken between instructions.

#include <string.h>

#define UNSP_CS(c) ((c)->r[UNSP_SR] & 0x3Fu)
#define UNSP_DS(c) ((unsigned) (c)->r[UNSP_SR] >> 10)
#define UNSP_FLAGS (UNSP_N | UNSP_Z | UNSP_S | UNSP_C)
#ifndef UNSP_QUIET
#define UNSP_QUIET(m) false
#endif

// The cycles each addressing mode takes as an ALU operation's source or a store's target, and what
// writing PC adds
#ifndef UNSP_TIMING
#define UNSP_TIMING UNSP_ISA
#endif
// (pages 70-79 for ISA 1.1 and 1.2, 98-105 for 1.0, 143-172 for 2.0). Pushing n words takes
// UNSP_T_STACK * n + UNSP_T_PUSH, popping them UNSP_T_STACK * n + UNSP_T_POP; MULS of n words
// UNSP_T_MULS_N * n + UNSP_T_MULS (2.0 adds n more with FIR_MOV on). 2.0's tables give no cost for an ALU
// result written to PC: UNSP_T_PC there is a taken branch's refill.
#if UNSP_TIMING == 10
enum {
	UNSP_T_IM6 = 3, UNSP_T_IM16 = 6, UNSP_T_BP = 8, UNSP_T_A6 = 6, UNSP_T_A16 = 9, UNSP_T_R = 3, UNSP_T_AT = 7,
	UNSP_T_PC = 2, UNSP_T_PC_R = 5, UNSP_T_SKIP = 3, UNSP_T_JUMP = 5, UNSP_T_STACK = 3, UNSP_T_BREAK = 13,
	UNSP_T_CALL = 13, UNSP_T_RET = 12, UNSP_T_GOTO = 12, UNSP_T_MODE = 3, UNSP_T_NOP = 5, UNSP_T_MULS = 8,
	UNSP_T_MULS_N = 10, UNSP_T_PUSH = 4, UNSP_T_POP = 4, UNSP_T_MUL = 12, UNSP_T_BP_W = 8, UNSP_T_AT_PRE = 7,
};
#elif UNSP_TIMING == 20
enum {
	UNSP_T_IM6 = 1, UNSP_T_IM16 = 2, UNSP_T_BP = 2, UNSP_T_A6 = 1, UNSP_T_A16 = 2, UNSP_T_R = 1, UNSP_T_AT = 2,
	UNSP_T_PC = 3, UNSP_T_PC_R = 3, UNSP_T_SKIP = 1, UNSP_T_JUMP = 4, UNSP_T_STACK = 1, UNSP_T_BREAK = 4,
	UNSP_T_CALL = 3, UNSP_T_RET = 6, UNSP_T_GOTO = 3, UNSP_T_MODE = 1, UNSP_T_NOP = 1, UNSP_T_MULS = 2,
	UNSP_T_MULS_N = 1, UNSP_T_PUSH = 1, UNSP_T_POP = 2, UNSP_T_MUL = 1, UNSP_T_BP_W = 1, UNSP_T_AT_PRE = 3,
};
#else
enum {
	UNSP_T_IM6 = 2, UNSP_T_IM16 = 4, UNSP_T_BP = 6, UNSP_T_A6 = 5, UNSP_T_A16 = 7, UNSP_T_R = 3, UNSP_T_AT = 6,
	UNSP_T_PC = 1, UNSP_T_PC_R = 2, UNSP_T_SKIP = 2, UNSP_T_JUMP = 4, UNSP_T_STACK = 2, UNSP_T_BREAK = 10,
	UNSP_T_CALL = 9, UNSP_T_RET = 8, UNSP_T_GOTO = 5, UNSP_T_MODE = 2, UNSP_T_NOP = 2, UNSP_T_MULS = 6,
	UNSP_T_MULS_N = 10, UNSP_T_PUSH = 4, UNSP_T_POP = 4, UNSP_T_MUL = 12, UNSP_T_BP_W = 6, UNSP_T_AT_PRE = 6,
};
#endif
// The 1.2 additions; 2.0 does each in a cycle but for the memory bit operations' address (page 171)
#if UNSP_TIMING == 20
enum {
	UNSP_T_X = 1, UNSP_T_BIT = 1, UNSP_T_BIT_M = 1, UNSP_T_BIT_A16 = 2, UNSP_T_LSFT = 1, UNSP_T_LSFT_OR = 2,
	UNSP_T_DIVS = 1, UNSP_T_DIVQ = 1, UNSP_T_GOTO_MR = 2, UNSP_T_CALL_MR = 4, UNSP_T_RETI_NEST = 7,
};
#else
enum {
	UNSP_T_X = 2, UNSP_T_BIT = 4, UNSP_T_BIT_M = 7, UNSP_T_BIT_A16 = 7, UNSP_T_LSFT = 8, UNSP_T_LSFT_OR = 8,
	UNSP_T_DIVS = 2, UNSP_T_DIVQ = 3, UNSP_T_GOTO_MR = 4, UNSP_T_CALL_MR = 8, UNSP_T_RETI_NEST = 10,
};
#endif

// The ALU operations by their opcode (the top four bits), from Table 1.9's order and Sunplus's own startup
// code assembled
enum {
	UNSP_ADD = 0, UNSP_ADC = 1, UNSP_SUB = 2, UNSP_SBC = 3, UNSP_CMP = 4, UNSP_NEG = 6, UNSP_XOR = 8,
	UNSP_LOAD = 9, UNSP_OR = 10, UNSP_AND = 11, UNSP_TEST = 12, UNSP_STORE = 13,
};

// The shift buffer of the code running now: the FIQ handler's, an IRQ handler's or the program's
static inline uint8_t* UNSP_NAME(Sb)(struct Unsp* c) {
	return &c->sb[c->inFiq ? UNSP_SB_FIQ : c->inIrq ? UNSP_SB_IRQ : UNSP_SB_USER];
}

// PC on by a word, into CS on ISA 1.1 and later
static inline void UNSP_NAME(Advance)(struct Unsp* c) {
	c->r[UNSP_PC]++;
#if UNSP_ISA >= 11
	if (!c->r[UNSP_PC]) {
		c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & ~0x3Fu) | ((c->r[UNSP_SR] + 1u) & 0x3Fu));
	}
#endif
}

static inline uint16_t UNSP_NAME(Fetch)(UNSP_BUS* m, struct Unsp* c) {
	uint16_t const v = UNSP_READ(m, (UNSP_CS(c) << 16) | c->r[UNSP_PC]);
	UNSP_NAME(Advance)(c);
	return v;
}

static inline void UNSP_NAME(Jump)(struct Unsp* c, uint32_t a) {
	c->r[UNSP_PC] = (uint16_t) a;
	c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & ~0x3Fu) | ((a >> 16) & 0x3Fu));
}

// The stack grows down from SP in page 0, SP pointing at the next free word
static inline void UNSP_NAME(Push)(UNSP_BUS* m, struct Unsp* c, unsigned rs, uint16_t v) {
	UNSP_WRITE(m, c->r[rs], v);
	c->r[rs]--;
}

static inline uint16_t UNSP_NAME(Pop)(UNSP_BUS* m, struct Unsp* c, unsigned rs) {
	c->r[rs]++;
	return UNSP_READ(m, c->r[rs]);
}

// The call an interrupt or BREAK makes: PC then SR pushed, PC from the vector in page 0, CS 0
static inline void UNSP_NAME(Call)(UNSP_BUS* m, struct Unsp* c, unsigned vector) {
	UNSP_NAME(Push)(m, c, UNSP_SP, c->r[UNSP_PC]);
	UNSP_NAME(Push)(m, c, UNSP_SP, c->r[UNSP_SR]);
	UNSP_NAME(Jump)(c, UNSP_READ(m, vector));
}

#if UNSP_ISA >= 12
// The flag register as FR reads: AQ, BNK, FRA, FIR (0 for FIR_MOV on), the shift buffer, FIQ and IRQ
// enables, IRQNEST and the priority
static inline uint16_t UNSP_NAME(Fr)(struct Unsp* c) {
	return (uint16_t) (c->aq << 14 | c->secondBank << 13 | c->fraction << 12 | !c->firMove << 11 |
	                   *UNSP_NAME(Sb)(c) << 7 | c->fiqEnabled << 6 | c->irqEnabled << 5 | c->irqNest << 4 |
	                   c->priority);
}

static inline void UNSP_NAME(Bank)(struct Unsp* c, bool second) {
	if (c->secondBank != second) {
		for (unsigned n = 0; n < 4; n++) {
			uint16_t const v = c->r[UNSP_R1 + n];
			c->r[UNSP_R1 + n] = c->bank[n];
			c->bank[n] = v;
		}
		c->secondBank = second;
	}
}

static inline void UNSP_NAME(SetFr)(struct Unsp* c, uint16_t v) {
	c->aq = v >> 14 & 1;
	UNSP_NAME(Bank)(c, v >> 13 & 1);
	c->fraction = v >> 12 & 1;
	c->firMove = !(v >> 11 & 1);
	*UNSP_NAME(Sb)(c) = v >> 7 & 15;
	c->fiqEnabled = v >> 6 & 1;
	c->irqEnabled = v >> 5 & 1;
	c->irqNest = v >> 4 & 1;
	c->priority = v & 15;
	if (c->priority > 8) {
		c->priority = 8;
	}
}
#endif

// A D: pointer's address: DS above Rs, or page 0 without D:
static inline uint32_t UNSP_NAME(At)(struct Unsp* c, unsigned rs, bool d) {
	return d ? (UNSP_DS(c) << 16) | c->r[rs] : c->r[rs];
}

// Rs on or back a word; with D: on ISA 1.1 and later the carry goes into DS
static inline void UNSP_NAME(Move)(struct Unsp* c, unsigned rs, bool d, int by) {
#if UNSP_ISA >= 11
	if (d) {
		uint32_t const a = ((UNSP_DS(c) << 16) | c->r[rs]) + (uint32_t) by;
		c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & 0x3FFu) | ((a >> 16) & 0x3Fu) << 10);
		c->r[rs] = (uint16_t) a;
		return;
	}
#endif
	(void) d;
	c->r[rs] = (uint16_t) (c->r[rs] + by);
}

// Rs shifted 1-4 places through the shift buffer, for ALU operations with a shifted register (page 112):
// right shifts move Rs:SB as 20 bits, left shifts and ROL move SB:Rs
static inline uint16_t UNSP_NAME(Shift)(struct Unsp* c, unsigned sft, unsigned n, uint16_t rs) {
	uint8_t* const sb = UNSP_NAME(Sb)(c);
	uint32_t const low = (uint32_t) rs << 4 | *sb, high = (uint32_t) *sb << 16 | rs;
	uint32_t t;
	switch (sft) {
	case 1: // ASR
		t = (uint32_t) ((int32_t) (low << 12) >> (12 + n)) & 0xFFFFF;
		*sb = t & 15;
		return (uint16_t) (t >> 4);
	case 2: // LSL
		t = (high << n) & 0xFFFFF;
		*sb = (uint8_t) (t >> 16);
		return (uint16_t) t;
	case 3: // LSR
		t = low >> n;
		*sb = t & 15;
		return (uint16_t) (t >> 4);
	case 4: // ROL
		t = ((high << n) | (high >> (20 - n))) & 0xFFFFF;
		*sb = (uint8_t) (t >> 16);
		return (uint16_t) t;
	case 5: // ROR
		t = ((low >> n) | (low << (20 - n))) & 0xFFFFF;
		*sb = t & 15;
		return (uint16_t) (t >> 4);
	}
	return rs;
}

// An ALU operation on x and y. The flags change unless the result goes to PC: N and Z for all of them,
// S and C as well for the add, subtract and compare operations, where S is the sign of the true result
// and C the carry out (1 when a subtraction doesn't borrow). Gives the result.
static inline __attribute__((always_inline)) uint16_t UNSP_NAME(Alu)(struct Unsp* c, unsigned op, uint16_t x, uint16_t y, bool flags) {
	unsigned const carry = (c->r[UNSP_SR] & UNSP_C) ? 1 : 0;
	uint16_t b = y;
	unsigned in = 0;
	uint16_t r;
	bool arith = true;
	switch (op) {
	case UNSP_ADC:
		in = carry;
		break;
	case UNSP_SUB:
	case UNSP_CMP:
		b = (uint16_t) ~y;
		in = 1;
		break;
	case UNSP_SBC:
		b = (uint16_t) ~y;
		in = carry;
		break;
	case UNSP_ADD:
		break;
	default:
		arith = false;
	}
	unsigned f = c->r[UNSP_SR] & UNSP_FLAGS;
	if (arith) {
		uint32_t const sum = (uint32_t) x + b + in;
		r = (uint16_t) sum;
		f &= ~(unsigned) (UNSP_S | UNSP_C);
		f |= (sum & 0x10000) ? UNSP_C : 0;
		f |= ((int32_t) (int16_t) x + (int16_t) b + (int32_t) in < 0) ? UNSP_S : 0;
	} else {
		switch (op) {
		case UNSP_NEG: r = (uint16_t) -y; break;
		case UNSP_XOR: r = x ^ y; break;
		case UNSP_OR: r = x | y; break;
		case UNSP_AND:
		case UNSP_TEST: r = x & y; break;
		default: r = y; // LOAD
		}
	}
	if (flags) {
		f &= ~(unsigned) (UNSP_N | UNSP_Z);
		f |= (r & 0x8000) ? UNSP_N : 0;
		f |= r ? 0 : UNSP_Z;
		c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & ~(unsigned) UNSP_FLAGS) | f);
	}
	return r;
}

// An ALU operation's result into a register: none for CMP and TEST, and writing PC leaves CS as it is
static inline __attribute__((always_inline)) void UNSP_NAME(Result)(struct Unsp* c, unsigned op, unsigned rd, uint16_t x, uint16_t y) {
	uint16_t const r = UNSP_NAME(Alu)(c, op, x, y, rd != UNSP_PC);
	if (op != UNSP_CMP && op != UNSP_TEST) {
		c->r[rd] = r;
	}
}

// The branch conditions, by the top four bits (Table 2.5); 14 always
static inline __attribute__((always_inline)) bool UNSP_NAME(Condition)(struct Unsp* c, unsigned cond) {
	unsigned const sr = c->r[UNSP_SR];
	bool const n = sr & UNSP_N, z = sr & UNSP_Z, s = sr & UNSP_S, cy = sr & UNSP_C;
	switch (cond) {
	case 0: return !cy;          // JCC, JB, JNAE
	case 1: return cy;           // JCS, JNB, JAE
	case 2: return !s;           // JSC, JGE, JNL
	case 3: return s;            // JSS, JNGE, JL
	case 4: return !z;           // JNE, JNZ
	case 5: return z;            // JZ, JE
	case 6: return !n;           // JPL
	case 7: return n;            // JMI
	case 8: return !(!z && cy);  // JBE, JNA
	case 9: return !z && cy;     // JNBE, JA
	case 10: return !(!z && !s); // JLE, JNG
	case 11: return !z && !s;    // JNLE, JG
	case 12: return n == s;      // JVC
	case 13: return n != s;      // JVS
	}
	return true;
}

static __attribute__((cold, unused)) void UNSP_NAME(Reset)(UNSP_BUS* m, struct Unsp* c) {
	memset(c, 0, sizeof(*c));
	c->firMove = true;
	c->priority = 8;
	c->r[UNSP_PC] = UNSP_READ(m, 0xFFF7);
}

// After a save state is put back into c: what a crafted state could leave wrong is put right, and a state
// the chip saved stays as it was. The bools are read as bytes and made 0 or 1, since a crafted state's 2
// to 255 isn't a bool.
static __attribute__((cold, unused)) void UNSP_NAME(Loaded)(struct Unsp* c) {
	bool* const flags[] = {
		&c->fiqEnabled, &c->irqEnabled, &c->firMove, &c->inFiq, &c->secondBank, &c->fraction, &c->irqNest, &c->aq,
		&c->hold,
	};
	_Static_assert(sizeof(bool) == 1, "a bool is a byte");
	for (unsigned n = 0; n < sizeof(flags) / sizeof(flags[0]); n++) {
		unsigned char b;
		memcpy(&b, flags[n], 1);
		*flags[n] = b != 0;
	}
	for (unsigned n = 0; n < 3; n++) {
		c->sb[n] &= 15;
	}
	if (c->priority > 8) {
		c->priority = 8;
	}
	if (c->inIrq > 8) {
		c->inIrq = 8;
	}
}

// The 1111 group with bit 8 set and bits 7-4 0100: the interrupt enables and the modes
static inline int UNSP_NAME(Mode)(struct Unsp* c, unsigned op) {
	switch (op & 15) {
	case 0: case 1: case 2: case 3: // INT FIQ/IRQ/OFF
		c->fiqEnabled = op & 2;
		c->irqEnabled = op & 1;
		return UNSP_T_MODE;
	case 4: case 5: // FIR_MOV ON/OFF
		c->firMove = !(op & 1);
		return UNSP_T_MODE;
	case 8: case 9: // IRQ ON/OFF
		c->irqEnabled = op & 1;
		return UNSP_T_MODE;
	case 12: case 14: // FIQ ON/OFF
		c->fiqEnabled = op & 2;
		return UNSP_T_MODE;
#if UNSP_ISA >= 12
	case 6: case 7: // FRACTION ON/OFF
		c->fraction = op & 1;
		return UNSP_T_X;
	case 10: case 11: // SECBANK ON/OFF
		UNSP_NAME(Bank)(c, op & 1);
		return UNSP_T_X;
	case 13: case 15: // IRQNEST ON/OFF
		c->irqNest = op & 2;
		return UNSP_T_X;
#endif
	}
	return 2;
}

// MR = Rd * Rs: Rd signed with bit 8 set, Rs with bit 12 (Sunplus's assembler swaps the two for signed
// times unsigned, so that pair is never encoded); doubled in FRACTION mode
static inline int UNSP_NAME(Mul)(struct Unsp* c, unsigned op) {
	uint16_t const d = c->r[op >> 9 & 7], s = c->r[op & 7];
	int64_t const x = (op & 0x100) ? (int16_t) d : d, y = (op & 0x1000) ? (int16_t) s : s;
	uint32_t r = (uint32_t) (x * y);
#if UNSP_ISA >= 12
	if (c->fraction) {
		r <<= 1;
	}
#endif
	c->r[UNSP_R3] = (uint16_t) r;
	c->r[UNSP_R4] = (uint16_t) (r >> 16);
	return UNSP_T_MUL;
}

// MR = [Rd] * [Rs], N: the sum of N products of words in page 0, in a 36-bit accumulator whose top four
// bits go to the shift buffer. Both pointers move on N words. With FIR_MOV on and N above 1 the words at
// Rd move up one place, the last dropped, as a filter's delay line does (page 76 and Figure 1.29).
static inline int UNSP_NAME(Muls)(UNSP_BUS* m, struct Unsp* c, unsigned op) {
	unsigned const rd = op >> 9 & 7, rs = op & 7, n = (op >> 3 & 15) ? (op >> 3 & 15) : 16;
	uint16_t const d = c->r[rd], s = c->r[rs];
	int64_t sum = 0;
	uint16_t x[16];
	for (unsigned i = 0; i < n; i++) {
		x[i] = UNSP_READ(m, (uint16_t) (d + i));
		uint16_t const y = UNSP_READ(m, (uint16_t) (s + i));
		int64_t p = ((op & 0x100) ? (int16_t) x[i] : x[i]) * (int64_t) ((op & 0x1000) ? (int16_t) y : y);
#if UNSP_ISA >= 12
		if (c->fraction) {
			p *= 2;
		}
#endif
		sum += p;
	}
	if (c->firMove && n > 1) {
		for (unsigned i = n - 1; i > 0; i--) {
			UNSP_WRITE(m, (uint16_t) (d + i), x[i - 1]);
		}
	}
	c->r[rd] = (uint16_t) (d + n);
	c->r[rs] = (uint16_t) (s + n);
	c->r[UNSP_R3] = (uint16_t) sum;
	c->r[UNSP_R4] = (uint16_t) (sum >> 16);
	*UNSP_NAME(Sb)(c) = (uint8_t) ((uint64_t) sum >> 32 & 15);
#if UNSP_ISA >= 12
	// 1.2 sets S when the sum doesn't fit MR's 32 bits
	if (sum != (int32_t) sum) {
		c->r[UNSP_SR] |= UNSP_S;
	} else {
		c->r[UNSP_SR] &= (uint16_t) ~UNSP_S;
	}
#endif
#if UNSP_TIMING == 20
	if (c->firMove) {
		return (int) (2 * n) + 1;
	}
#endif
	return (int) (UNSP_T_MULS_N * n) + UNSP_T_MULS;
}

#if UNSP_ISA >= 12
// The 1110 group's single bit operations: Z is set when the bit was 0 (page 117)
static inline uint16_t UNSP_NAME(Bit)(struct Unsp* c, unsigned how, unsigned bit, uint16_t v) {
	uint16_t const mask = (uint16_t) (1u << (bit & 15));
	c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & ~(unsigned) UNSP_Z) | ((v & mask) ? 0 : UNSP_Z));
	switch (how) {
	case 1: return v | mask;
	case 2: return v & (uint16_t) ~mask;
	case 3: return v ^ mask;
	}
	return v;
}

// Rd = Rd SFT Rs, the multi-cycle shifts by Rs's low five bits (four for ROL and ROR, which rotate
// through C). The OR forms make a 32-bit shift of MR from two: the LSL one puts Rd's shifted low word in
// R3 and ORs what leaves its top into R4, the right ones put Rd's high word in R4 and OR what leaves its
// bottom into R3 (page 116).
static inline void UNSP_NAME(Lsft)(struct Unsp* c, unsigned op) {
	unsigned const rd = op >> 9 & 7, how = op >> 4 & 7;
	unsigned const n = c->r[op & 7] & ((how >= 6) ? 15 : 31);
	uint16_t const v = c->r[rd];
	unsigned cy = (c->r[UNSP_SR] & UNSP_C) ? 1 : 0;
	uint32_t t;
	switch (how) {
	case 0: // ASR
		if (n) {
			cy = (unsigned) ((int32_t) (int16_t) v >> (n - 1 > 15 ? 15 : n - 1)) & 1;
			c->r[rd] = (uint16_t) ((int32_t) (int16_t) v >> (n > 15 ? 15 : n));
		}
		break;
	case 2: // LSL
		if (n) {
			cy = n <= 16 ? (v >> (16 - n)) & 1 : 0;
			c->r[rd] = (uint16_t) ((uint32_t) v << n);
		}
		break;
	case 4: // LSR
		if (n) {
			cy = n <= 16 ? (v >> (n - 1)) & 1 : 0;
			c->r[rd] = (uint16_t) ((uint32_t) v >> n);
		}
		break;
	case 1: // ASROR
		t = (uint32_t) ((int64_t) (int32_t) ((uint32_t) v << 16) >> n);
		c->r[UNSP_R4] = (uint16_t) (t >> 16);
		c->r[UNSP_R3] |= (uint16_t) t;
		break;
	case 5: // LSROR
		t = (uint32_t) ((uint64_t) ((uint32_t) v << 16) >> n);
		c->r[UNSP_R4] = (uint16_t) (t >> 16);
		c->r[UNSP_R3] |= (uint16_t) t;
		break;
	case 3: // LSLOR
		t = (uint32_t) ((uint64_t) v << n);
		c->r[UNSP_R3] = (uint16_t) t;
		c->r[UNSP_R4] |= (uint16_t) (t >> 16);
		break;
	case 6: // ROL
	case 7: { // ROR
		uint32_t w = (uint32_t) cy << 16 | v;
		for (unsigned i = 0; i < n; i++) {
			w = how == 6 ? ((w << 1) | (w >> 16)) & 0x1FFFF : ((w >> 1) | (w & 1) << 16);
		}
		c->r[rd] = (uint16_t) w;
		cy = w >> 16 & 1;
		break;
	}
	}
	c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & ~(unsigned) UNSP_C) | (cy ? UNSP_C : 0));
}

// DIVS and DIVQ, a step of non-restoring division of MR by R2 with AQ choosing add or subtract; the
// quotient's bits come in at R3's bottom (page 118)
static inline void UNSP_NAME(Div)(struct Unsp* c, bool first) {
	uint16_t const d = c->r[UNSP_R2];
	uint16_t r = c->r[UNSP_R4];
	unsigned in;
	if (first) {
		c->aq = ((r ^ d) >> 15) & 1;
		in = c->aq;
	} else {
		r = (uint16_t) (c->aq ? r + d : r - d);
		c->aq = ((r ^ d) >> 15) & 1;
		in = !c->aq;
	}
	c->r[UNSP_R4] = (uint16_t) (r << 1 | c->r[UNSP_R3] >> 15);
	c->r[UNSP_R3] = (uint16_t) (c->r[UNSP_R3] << 1 | in);
}
#endif

// Rd # {D:}[Rs@], or a store there, with bit 5 of op for D: and bits 4-3 for @: none, Rs-- after, Rs++
// after, ++Rs before
static inline __attribute__((always_inline)) void UNSP_NAME(Indirect)(UNSP_BUS* m, struct Unsp* c, unsigned top, unsigned rd, unsigned rs,
                                       unsigned op) {
	bool const d = op & 0x20;
	unsigned const at = op >> 3 & 3;
	if (at == 3) {
		UNSP_NAME(Move)(c, rs, d, 1);
	}
	uint32_t const a = UNSP_NAME(At)(c, rs, d);
	if (top == UNSP_STORE) {
		UNSP_WRITE(m, a, c->r[rd]);
		if (at == 1 || at == 2) {
			UNSP_NAME(Move)(c, rs, d, at == 1 ? -1 : 1);
		}
		return;
	}
	uint16_t const y = UNSP_READ(m, a);
	if (at == 1 || at == 2) {
		UNSP_NAME(Move)(c, rs, d, at == 1 ? -1 : 1);
	}
	// The pointer moves first, so Rd = [Rd++] keeps the word
	UNSP_NAME(Result)(c, top, rd, c->r[rd], y);
}

#if UNSP_ISA >= 20
// The instruction after the 0xFF80 prefix (page 172), each a cycle longer than its short form. Ra and Rb
// are any of R0-R15 (Ra's top bit in bit 8), Rx and Ry R8-R15. In [A16] = Ra # Rb, Rb is taken as the first
// operand and what a store writes, as the short form's Rs is.
static inline int UNSP_NAME(Ext)(UNSP_BUS* m, struct Unsp* c) {
	unsigned const x = UNSP_NAME(Fetch)(m, c);
	unsigned const top = x >> 12, ra = (x >> 9 & 7) | (x >> 5 & 8), rb = x & 15, rx = (x >> 9 & 7) + 8;
	int const pcExtra = ra == UNSP_PC ? UNSP_T_PC : 0;
	switch (x >> 6 & 7) {
	case 0:
	case 4:
		if (!(x & 0xF0)) { // Ra # Rb
			if (top == UNSP_STORE) {
				return 2;
			}
			UNSP_NAME(Result)(c, top, ra, c->r[ra], c->r[rb]);
			return UNSP_T_R + 1 + pcExtra;
		}
		if ((x & 0x1F0) == 0x20) {
			// PUSH Rx down through n registers to [Rb], or POP n registers from [Rb] into Rx+1 up, within
			// R8-R15; no flags change
			unsigned const n = (x >> 12 & 7) ? (x >> 12 & 7) : 8;
			for (unsigned i = 0; i < n; i++) {
				if (x & 0x8000) {
					UNSP_NAME(Push)(m, c, rb, c->r[8 + ((rx - i) & 7)]);
				} else {
					c->r[8 + ((rx + i + 1) & 7)] = UNSP_NAME(Pop)(m, c, rb);
				}
			}
			return (int) (UNSP_T_STACK * n) + ((x & 0x8000) ? UNSP_T_PUSH : UNSP_T_POP) + 1;
		}
		return 2;
	case 1:
	case 5: {
		if (!(x & 0x30)) { // Ra = Rb # IM16
			uint16_t const y = UNSP_NAME(Fetch)(m, c);
			if (top == UNSP_STORE) {
				return 2;
			}
			UNSP_NAME(Result)(c, top, ra, c->r[rb], y);
			return UNSP_T_IM16 + 1 + pcExtra;
		}
		if (!(x & 0x20)) {
			return 2;
		}
		uint16_t const a = UNSP_NAME(Fetch)(m, c);
		c->hold = true;
		if (!(x & 0x10)) { // Ra = Rb # [A16]
			if (top == UNSP_STORE) {
				UNSP_WRITE(m, a, c->r[rb]);
				return UNSP_T_A16 + 1;
			}
			UNSP_NAME(Result)(c, top, ra, c->r[rb], UNSP_READ(m, a));
			return UNSP_T_A16 + 1 + pcExtra;
		}
		if (top == UNSP_STORE) { // [A16] = Ra # Rb
			UNSP_WRITE(m, a, c->r[rb]);
		} else {
			uint16_t const r = UNSP_NAME(Alu)(c, top, c->r[rb], c->r[ra], true);
			if (top != UNSP_CMP && top != UNSP_TEST) {
				UNSP_WRITE(m, a, r);
			}
		}
		return UNSP_T_A16 + 1;
	}
	case 2: // Rx # {D:}[Ry@]
		UNSP_NAME(Indirect)(m, c, top, rx, (x & 7) + 8, x);
		return ((x >> 3 & 3) == 3 && top != UNSP_STORE ? UNSP_T_AT_PRE : UNSP_T_AT) + 1;
	case 3: { // Rx # [BP+IM6]
		uint16_t const a = (uint16_t) (c->r[UNSP_BP] + (x & 63));
		if (top == UNSP_STORE) {
			UNSP_WRITE(m, a, c->r[rx]);
			return UNSP_T_BP_W + 1;
		}
		UNSP_NAME(Result)(c, top, rx, c->r[rx], UNSP_READ(m, a));
		return UNSP_T_BP + 1;
	}
	case 6: // Rx # IM6
		if (top == UNSP_STORE) {
			return 2;
		}
		UNSP_NAME(Result)(c, top, rx, c->r[rx], x & 63);
		return UNSP_T_IM6 + 1;
	default: // Rx # [A6]
		if (top == UNSP_STORE) {
			UNSP_WRITE(m, x & 63, c->r[rx]);
		} else {
			UNSP_NAME(Result)(c, top, rx, c->r[rx], UNSP_READ(m, x & 63));
		}
		return UNSP_T_A6 + 1;
	}
}
#endif

// Jcond, JMP: PC on or back by IM6, carrying into CS on ISA 1.1 and later
static inline __attribute__((always_inline)) int UNSP_NAME(Branch)(struct Unsp* c, unsigned op, unsigned cond) {
	if (!UNSP_NAME(Condition)(c, cond)) {
		return UNSP_T_SKIP;
	}
	uint32_t const pc = (UNSP_CS(c) << 16) | c->r[UNSP_PC];
	uint32_t const to = ((op & 0x40) ? pc - (op & 63) : pc + (op & 63)) & 0x3FFFFF;
#if UNSP_ISA >= 11
	UNSP_NAME(Jump)(c, to);
#else
	c->r[UNSP_PC] = (uint16_t) to;
#endif
	return UNSP_T_JUMP;
}

// The ALU operations and stores in their addressing modes. Step gives the operation and mode as constants, so each
// pair compiles to its own code
static inline __attribute__((always_inline)) int UNSP_NAME(Operate)(UNSP_BUS* m, struct Unsp* c, unsigned op, unsigned top,
                                                                    unsigned mode) {
	unsigned const rd = op >> 9 & 7, rs = op & 7;
	int const pcExtra = rd == UNSP_PC ? UNSP_T_PC : 0;
	switch (mode) {
	case 0: { // [BP+IM6]
		uint16_t const a = (uint16_t) (c->r[UNSP_BP] + (op & 63));
		if (top == UNSP_STORE) {
			UNSP_WRITE(m, a, c->r[rd]);
			return UNSP_T_BP_W;
		}
		UNSP_NAME(Result)(c, top, rd, c->r[rd], UNSP_READ(m, a));
		return UNSP_T_BP;
	}
	case 1: // IM6
		if (top == UNSP_STORE) {
			return 2;
		}
		UNSP_NAME(Result)(c, top, rd, c->r[rd], op & 63);
		return UNSP_T_IM6;
	case 3: // {D:}[Rs@]
		if (top != UNSP_STORE) {
			UNSP_NAME(Indirect)(m, c, top, rd, rs, op);
			return ((op >> 3 & 3) == 3 ? UNSP_T_AT_PRE : UNSP_T_AT) + pcExtra;
		}
		UNSP_NAME(Indirect)(m, c, top, rd, rs, op);
		return UNSP_T_AT;
	case 7: { // [A6]
		if (top == UNSP_STORE) {
			UNSP_WRITE(m, op & 63, c->r[rd]);
		} else {
			UNSP_NAME(Result)(c, top, rd, c->r[rd], UNSP_READ(m, op & 63));
		}
		return UNSP_T_A6 + pcExtra;
	}
	}

	// Bits 8-6 are 4 to 6: 1, a shift (bits 7-5) and its places less one (bits 4-3); with no shift, bits
	// 4-3 pick Rs (0), Rs # IM16 (1), Rs # [A16] (2) or [A16] = Rs # Rd (3). In the two [A16] forms Rs is
	// the first operand, and a store writes Rs
	unsigned const sft = op >> 5 & 7;
	if (sft) {
		if (top == UNSP_STORE) {
			return 2;
		}
		uint16_t const y = UNSP_NAME(Shift)(c, sft, (op >> 3 & 3) + 1, c->r[rs]);
		UNSP_NAME(Result)(c, top, rd, c->r[rd], y);
		return UNSP_T_R + (rd == UNSP_PC ? UNSP_T_PC_R : 0);
	}
	switch (op >> 3 & 3) {
	case 0: // Rd # Rs
		if (top == UNSP_STORE) {
			return 2;
		}
		UNSP_NAME(Result)(c, top, rd, c->r[rd], c->r[rs]);
		return UNSP_T_R + (rd == UNSP_PC ? UNSP_T_PC_R : 0);
	case 1: { // Rd = Rs # IM16
		uint16_t const y = UNSP_NAME(Fetch)(m, c);
		if (top == UNSP_STORE) {
			return 2;
		}
		UNSP_NAME(Result)(c, top, rd, c->r[rs], y);
		return UNSP_T_IM16 + pcExtra;
	}
	case 2: { // Rd = Rs # [A16]
		uint16_t const a = UNSP_NAME(Fetch)(m, c);
#if UNSP_ISA >= 20
		c->hold = true;
#endif
		if (top == UNSP_STORE) {
			UNSP_WRITE(m, a, c->r[rs]);
			return UNSP_T_A16;
		}
		UNSP_NAME(Result)(c, top, rd, c->r[rs], UNSP_READ(m, a));
		return UNSP_T_A16 + pcExtra;
	}
	default: { // [A16] = Rs # Rd
		uint16_t const a = UNSP_NAME(Fetch)(m, c);
#if UNSP_ISA >= 20
		c->hold = true;
#endif
		if (top == UNSP_STORE) {
			UNSP_WRITE(m, a, c->r[rs]);
		} else {
			uint16_t const r = UNSP_NAME(Alu)(c, top, c->r[rs], c->r[rd], true);
			if (top != UNSP_CMP && top != UNSP_TEST) {
				UNSP_WRITE(m, a, r);
			}
		}
		return UNSP_T_A16;
	}
	}
}

// The instructions that aren't a branch or a plain ALU operation
static __attribute__((noinline)) int UNSP_NAME(Other)(UNSP_BUS* m, struct Unsp* c, unsigned op) {
	unsigned const top = op >> 12, rd = op >> 9 & 7, mode = op >> 6 & 7, rs = op & 7;

	if (top == 14) {
#if UNSP_ISA >= 12
		if (!(op & 0x100)) {
			if (op & 0x80) {
				return UNSP_NAME(Muls)(m, c, op);
			}
			if (op & 0x40) {
				c->r[rd] = UNSP_NAME(Bit)(c, op >> 4 & 3, op, c->r[rd]);
				return UNSP_T_BIT;
			}
			if (op & 8) {
				return UNSP_NAME(Mul)(c, op);
			}
			c->r[rd] = UNSP_NAME(Bit)(c, op >> 4 & 3, c->r[rs], c->r[rd]);
			return UNSP_T_BIT;
		}
		if (!(op & 0x80) && (op & 8)) {
			UNSP_NAME(Lsft)(c, op);
			unsigned const how = op >> 4 & 7;
			return (how & 1) && how != 7 ? UNSP_T_LSFT_OR : UNSP_T_LSFT;
		}
		uint32_t const a = UNSP_NAME(At)(c, rd, op & 0x40);
		unsigned const how = op >> 4 & 3;
		uint16_t const v = UNSP_NAME(Bit)(c, how, (op & 0x80) ? op : c->r[rs], UNSP_READ(m, a));
		if (how) {
			UNSP_WRITE(m, a, v);
		}
		return UNSP_T_BIT_M;
#else
		return 2;
#endif
	}

	if (top == 15) {
#if UNSP_ISA >= 20
		if (op == 0xFF80) {
			return UNSP_NAME(Ext)(m, c);
		}
#endif
		if (!(op & 0x100)) {
			switch (op >> 6 & 3) {
			case 0:
#if UNSP_ISA >= 12
				if (rd == 7) { // DS = IM6
					c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & 0x3FFu) | (op & 63) << 10);
					return UNSP_T_X;
				}
				if ((op >> 4 & 3) == 2) { // DS = Rs, Rs = DS
					if (op & 8) {
						c->r[UNSP_SR] = (uint16_t) ((c->r[UNSP_SR] & 0x3FFu) | (c->r[rs] & 63) << 10);
					} else {
						c->r[rs] = (uint16_t) UNSP_DS(c);
					}
					return UNSP_T_X;
				}
				if ((op >> 4 & 3) == 3) { // FR = Rs, Rs = FR
					if (op & 8) {
						UNSP_NAME(SetFr)(c, c->r[rs]);
					} else {
						c->r[rs] = UNSP_NAME(Fr)(c);
					}
					return UNSP_T_X;
				}
#endif
				if ((op >> 3 & 7) == 1) {
					return UNSP_NAME(Mul)(c, op);
				}
				return 2;
			case 1: { // CALL A22
#if UNSP_ISA >= 20
				if (op & 0x200) { // TSTB/SETB/CLRB/INVB {D:}[A16], offset
					uint16_t const low = UNSP_NAME(Fetch)(m, c);
					uint32_t const a = (op & 0x400) ? (UNSP_DS(c) << 16) | low : low;
					unsigned const how = op >> 4 & 3;
					uint16_t const v = UNSP_NAME(Bit)(c, how, op, UNSP_READ(m, a));
					if (how) {
						UNSP_WRITE(m, a, v);
					}
					c->hold = true;
					return UNSP_T_BIT_A16;
				}
#endif
				uint16_t const low = UNSP_NAME(Fetch)(m, c);
				UNSP_NAME(Push)(m, c, UNSP_SP, c->r[UNSP_PC]);
				UNSP_NAME(Push)(m, c, UNSP_SP, c->r[UNSP_SR]);
				UNSP_NAME(Jump)(c, (op & 63u) << 16 | low);
				return UNSP_T_CALL;
			}
			default:
				if (rd != 7) {
					return UNSP_NAME(Muls)(m, c, op);
				}
				if (!(op & 0x40)) { // GOTO A22; ISA 1.0's GOTO stays in its page
					uint16_t const low = UNSP_NAME(Fetch)(m, c);
#if UNSP_ISA >= 11
					UNSP_NAME(Jump)(c, (op & 63u) << 16 | low);
#else
					c->r[UNSP_PC] = low;
#endif
					return UNSP_T_GOTO;
				}
#if UNSP_ISA >= 12
				UNSP_NAME(Jump)(c, (c->r[UNSP_R4] & 63u) << 16 | c->r[UNSP_R3]); // GOTO MR
				return UNSP_T_GOTO_MR;
#else
				return 2;
#endif
			}
		}
		switch (op >> 6 & 3) {
		case 0:
			if ((op >> 3 & 7) == 1) {
				return UNSP_NAME(Mul)(c, op);
			}
			return 2;
		case 1:
			if (!(op & 0x20)) {
				return (op & 0x10) ? 2 : UNSP_NAME(Mode)(c, op);
			}
			switch (op & 7) {
			case 0: // BREAK
				UNSP_NAME(Call)(m, c, 0xFFF5);
				return UNSP_T_BREAK;
			case 5: // NOP
				return UNSP_T_NOP;
#if UNSP_ISA >= 12
			case 1: // CALL MR
				UNSP_NAME(Push)(m, c, UNSP_SP, c->r[UNSP_PC]);
				UNSP_NAME(Push)(m, c, UNSP_SP, c->r[UNSP_SR]);
				UNSP_NAME(Jump)(c, (c->r[UNSP_R4] & 63u) << 16 | c->r[UNSP_R3]);
				return UNSP_T_CALL_MR;
			case 2: // DIVS
				UNSP_NAME(Div)(c, true);
				return UNSP_T_DIVS;
			case 3: // DIVQ
				UNSP_NAME(Div)(c, false);
				return UNSP_T_DIVQ;
			case 4: { // R2 = EXP R4: R4's redundant sign bits
				uint16_t const v = c->r[UNSP_R4];
				uint16_t const x = (v & 0x8000) ? (uint16_t) ~v : v;
				c->r[UNSP_R2] = (uint16_t) (x ? __builtin_clz(x) - 17 : 15);
				return UNSP_T_X;
			}
#endif
			}
			return 2;
		default:
			return UNSP_NAME(Muls)(m, c, op);
		}
	}

	if (mode == 2 && (top == UNSP_LOAD || top == UNSP_STORE)) {
		unsigned const n = op >> 3 & 7;
		if (top == UNSP_STORE) {
			// PUSH: Rd down through n registers, Rd at the highest address
			for (unsigned i = 0; i < n; i++) {
				UNSP_NAME(Push)(m, c, rs, c->r[(rd - i) & 7]);
			}
			return (int) (UNSP_T_STACK * n) + UNSP_T_PUSH;
		}
		if (op == 0x9A98) {
			// RETI: FR first if IRQNEST is on and this is an IRQ handler, then SR and PC
#if UNSP_ISA >= 12
			bool const nest = c->irqNest && !c->inFiq && c->inIrq;
			if (nest) {
				UNSP_NAME(SetFr)(c, UNSP_NAME(Pop)(m, c, UNSP_SP));
			}
#endif
			c->r[UNSP_SR] = UNSP_NAME(Pop)(m, c, UNSP_SP);
			c->r[UNSP_PC] = UNSP_NAME(Pop)(m, c, UNSP_SP);
			if (c->inFiq) {
				c->inFiq = false;
			} else if (c->inIrq) {
				c->inIrq--;
			}
#if UNSP_ISA >= 20
			c->hold = true;
#endif
#if UNSP_ISA >= 12
			return nest ? UNSP_T_RETI_NEST : UNSP_T_RET;
#else
			return UNSP_T_RET;
#endif
		}
		// POP, RETF (POP SR, PC from [SP]): Rd+1 up through n registers, each a LOAD, so N and Z follow
		// the last one that isn't PC (page 69's note), and SR loaded takes its own flags
		bool pc = false;
		for (unsigned i = 1; i <= n; i++) {
			unsigned const r = (rd + i) & 7;
			uint16_t const v = UNSP_NAME(Pop)(m, c, rs);
			if (r != UNSP_PC) {
				UNSP_NAME(Alu)(c, UNSP_LOAD, 0, v, true);
			}
			pc |= r == UNSP_PC;
			c->r[r] = v;
		}
		if (op == 0x9A90) {
			return UNSP_T_RET;
		}
#if UNSP_ISA == 10
		return (int) (UNSP_T_STACK * n) + UNSP_T_POP + (pc ? 2 : 0);
#elif UNSP_TIMING == 20
		return (int) (UNSP_T_STACK * n) + UNSP_T_POP + (pc ? 2 : 0);
#else
		(void) pc;
		return (int) (UNSP_T_STACK * n) + UNSP_T_POP;
#endif
	}

	if (top == 5 || top == 7 || mode == 2) {
		return 2;
	}
	return UNSP_NAME(Operate)(m, c, op, top, mode);
}

// What an instruction is, from its top ten bits: a branch by its condition, else the operation and mode
enum { UNSP_NAME(KindBranch) = 128 };
#define UNSP_KIND(top, rd, mode) ((rd) == UNSP_PC && (mode) < 2 && (top) < 15 ? UNSP_NAME(KindBranch) + (top) : (top) << 3 | (mode))
#define UNSP_KIND_MODES(top, rd) \
	UNSP_KIND(top, rd, 0), UNSP_KIND(top, rd, 1), UNSP_KIND(top, rd, 2), UNSP_KIND(top, rd, 3), \
	UNSP_KIND(top, rd, 4), UNSP_KIND(top, rd, 5), UNSP_KIND(top, rd, 6), UNSP_KIND(top, rd, 7)
#define UNSP_KIND_TOP(top) \
	UNSP_KIND_MODES(top, 0), UNSP_KIND_MODES(top, 1), UNSP_KIND_MODES(top, 2), UNSP_KIND_MODES(top, 3), \
	UNSP_KIND_MODES(top, 4), UNSP_KIND_MODES(top, 5), UNSP_KIND_MODES(top, 6), UNSP_KIND_MODES(top, 7)
static const uint8_t UNSP_NAME(Kinds)[1024] = {
	UNSP_KIND_TOP(0), UNSP_KIND_TOP(1), UNSP_KIND_TOP(2), UNSP_KIND_TOP(3), UNSP_KIND_TOP(4), UNSP_KIND_TOP(5),
	UNSP_KIND_TOP(6), UNSP_KIND_TOP(7), UNSP_KIND_TOP(8), UNSP_KIND_TOP(9), UNSP_KIND_TOP(10), UNSP_KIND_TOP(11),
	UNSP_KIND_TOP(12), UNSP_KIND_TOP(13), UNSP_KIND_TOP(14), UNSP_KIND_TOP(15),
};

// Whether Step would take an interrupt now, but for a hold
static inline __attribute__((unused)) bool UNSP_NAME(Due)(UNSP_BUS* m, struct Unsp* c) {
	if (UNSP_QUIET(m) || c->inFiq) {
		return false;
	}
	if (c->fiqEnabled && UNSP_FIQ(m)) {
		return true;
	}
	unsigned const irq = c->irqEnabled ? UNSP_IRQ(m) & 0xFF : 0;
#if UNSP_ISA >= 12
	if (irq && c->irqNest) {
		return (unsigned) __builtin_ctz(irq) < c->priority;
	}
#endif
	return irq && !c->inIrq;
}

static inline int UNSP_NAME(Step)(UNSP_BUS* m, struct Unsp* c) {
#if UNSP_ISA >= 20
	bool const hold = c->hold;
	c->hold = false;
#else
	bool const hold = false;
#endif
	if (!UNSP_QUIET(m) && !hold && c->fiqEnabled && !c->inFiq && UNSP_FIQ(m)) {
		UNSP_NAME(Call)(m, c, 0xFFF6);
		c->inFiq = true;
		return 8;
	}
	unsigned const irq = !UNSP_QUIET(m) && !hold && c->irqEnabled && !c->inFiq ? UNSP_IRQ(m) & 0xFF : 0;
	if (irq) {
		unsigned const line = (unsigned) __builtin_ctz(irq);
#if UNSP_ISA >= 12
		bool const take = c->irqNest ? line < c->priority : !c->inIrq;
#else
		bool const take = !c->inIrq;
#endif
		if (take) {
#if UNSP_ISA >= 12
			uint16_t const fr = UNSP_NAME(Fr)(c);
#endif
			UNSP_NAME(Call)(m, c, 0xFFF8 + line);
#if UNSP_ISA >= 12
			if (c->irqNest) {
				UNSP_NAME(Push)(m, c, UNSP_SP, fr);
				c->priority = (uint8_t) line;
			}
#endif
			c->inIrq++;
			return 8;
		}
	}

	unsigned const op = UNSP_NAME(Fetch)(m, c);
	switch (UNSP_NAME(Kinds)[op >> 6]) {
#define UNSP_CASE_BRANCH(cond) case UNSP_NAME(KindBranch) + (cond): return UNSP_NAME(Branch)(c, op, cond);
	UNSP_CASE_BRANCH(0) UNSP_CASE_BRANCH(1) UNSP_CASE_BRANCH(2) UNSP_CASE_BRANCH(3) UNSP_CASE_BRANCH(4)
	UNSP_CASE_BRANCH(5) UNSP_CASE_BRANCH(6) UNSP_CASE_BRANCH(7) UNSP_CASE_BRANCH(8) UNSP_CASE_BRANCH(9)
	UNSP_CASE_BRANCH(10) UNSP_CASE_BRANCH(11) UNSP_CASE_BRANCH(12) UNSP_CASE_BRANCH(13) UNSP_CASE_BRANCH(14)
#define UNSP_CASE(top, mode) case (top) << 3 | (mode): return UNSP_NAME(Operate)(m, c, op, top, mode);
#define UNSP_CASES(top) \
	UNSP_CASE(top, 0) UNSP_CASE(top, 1) UNSP_CASE(top, 3) UNSP_CASE(top, 4) UNSP_CASE(top, 5) UNSP_CASE(top, 6) UNSP_CASE(top, 7)
	UNSP_CASES(UNSP_ADD) UNSP_CASES(UNSP_ADC) UNSP_CASES(UNSP_SUB) UNSP_CASES(UNSP_SBC) UNSP_CASES(UNSP_CMP)
	UNSP_CASES(UNSP_NEG) UNSP_CASES(UNSP_XOR) UNSP_CASES(UNSP_LOAD) UNSP_CASES(UNSP_OR) UNSP_CASES(UNSP_AND)
	UNSP_CASES(UNSP_TEST) UNSP_CASES(UNSP_STORE)
	}
	return UNSP_NAME(Other)(m, c, op);
}
#undef UNSP_CASES
#undef UNSP_CASE
#undef UNSP_CASE_BRANCH
#undef UNSP_KIND_TOP
#undef UNSP_KIND_MODES
#undef UNSP_KIND

#undef UNSP_CS
#undef UNSP_DS
#undef UNSP_FLAGS
