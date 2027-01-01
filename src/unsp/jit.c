/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "jit.h"

#if UNSP_JIT

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __x86_64__
#define A64X64_MAP { RDI, RSI, RDX, RAX, RCX, R8, R9, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, RBX, R12, RBP, R13, R14, R15, -1, -1, -1, -1, -1, -1 }
#include "../../arqulators/emit/x64a64.h"
#else
#include "../../arqulators/emit/a64emit.h"
#include "../../arqulators/emit/codemem.h"
#endif

// The registers. The flags are apart from SR: N is NZ's bit 31, Z its low 16 bits being 0, C is CARRY's bit 16 and S
// SIGN's bit 31. DS holds only that, and CS is known as code is compiled. SHIFT is the shift buffer of the code running
enum {
	T0 = 0, T1 = 1, T2 = 2, T3 = 16,
	DS = 8, CARRY = 9, SIGN = 10, SHIFT = 11,
	CTX = 21, RAM = 22, LEFT = 23, NZ = 24, READS = 27, WRITES = 28, FLAGS = 29,
};
// Where the CPU's registers are; SR and PC are nowhere
static const uint8_t host[16] = { 19, 3, 4, 5, 6, 20, 0xFF, 0xFF, 12, 13, 14, 15, 17, 25, 26, 7 };

// Why compiled code left: the interpreter is to run an instruction; too little time for the block; a block to find and
// link to; one to find. With LEAVE_HOLD the last instruction holds interrupts off
enum { LEAVE_STEP, LEAVE_SHORT, LEAVE_LINK, LEAVE_FIND, LEAVE_HOLD = 8 };

enum { CODE_SIZE = 8 << 20, BLOCKS = 1 << 15, JUMPS = 1 << 12, LONGEST = 32, GIVE_UP = 16 };

struct Block {
	const uint16_t* at;
	uint32_t pc;
	const a64ins* code; // NULL for one that starts with an instruction for the interpreter
};

struct Jump {
	uint64_t key; // the address and one, so 0 is none
	const void* code;
};

struct UnspJit {
	uint32_t r[16];
	uint32_t ds, nz, carry, sign, shift, aq;
	int32_t left;
	uint32_t pc, why;
	a64ins* site;
	uint16_t* ram;
	const void* reads;
	const void* writes;
	const void* flags;
	struct Jump* jumpTable;
	// Up to here for compiled code
	struct Jump jumps[JUMPS];
	struct Block blocks[BLOCKS];
	struct UnspJitMemory memory;
	uint8_t* grain;   // the flags of memory.big
	uint8_t* words;   // a bit to each word that was compiled
	uint8_t* spoiled; // how often code in each grain was overwritten
	uint32_t low, high; // the grains flagged are within these
};

#define CTX_OFFSET(field) ((uint32_t) offsetof(struct UnspJit, field))

// The code, which one UnspJit has at a time
static a64ins* codeStart;
static a64ins* codeBlocks; // past the stubs
static a64ins* codeAt;
static a64ins* codeEnd;
static struct UnspJit* codeOwner;
static a64ins* stubEnter;
static a64ins* stubLeave;    // T0 the address, T1 why
static a64ins* stubLink;     // T0 the address, T2 the site
static a64ins* stubDispatch; // T0 the address

// --- What the emitter hasn't ---

static void ldrhX2(struct A64* e, int rt, int rn, int rm) {
#ifdef __x86_64__
	x64Load(e, 2, rt, x64Index(e, rn, rm, 1));
#else
	a64(e, 0x78607800 | (uint32_t) (rm << 16 | rn << 5 | rt));
#endif
}

static void strhX2(struct A64* e, int rt, int rn, int rm) {
#ifdef __x86_64__
	struct Opnd const m = x64Index(e, rn, rm, 1);
	x64Store(e, 2, rt, m);
#else
	a64(e, 0x78207800 | (uint32_t) (rm << 16 | rn << 5 | rt));
#endif
}

// Whether rn is below the registers
static void cmpRam(struct A64* e, int rn) {
#ifdef __x86_64__
	a64_cmp_w_imm(e, rn, UNSP_JIT_RAM);
#else
	a64(e, 0x7140001F | (UNSP_JIT_RAM >> 12) << 10 | (uint32_t) rn << 5);
#endif
}

static void add10000(struct A64* e, int rd, int rn) {
#ifdef __x86_64__
	a64_add_w_imm(e, rd, rn, 0x10000);
#else
	a64(e, 0x11400000 | 0x10 << 10 | (uint32_t) (rn << 5 | rd));
#endif
}

enum { SHIFT_LEFT, SHIFT_RIGHT, SHIFT_ARITH };

// rd = rn shifted by rm, 0 to 31, all of 64 bits
static void shiftX(struct A64* e, int how, int rd, int rn, int rm) {
#ifdef __x86_64__
	static uint8_t const ops[] = { X_SHL, X_SHR, X_SAR };
	struct Emitter* const x = X(e);
	xMovRR(x, 8, X64_S0, x64In(e, rn, X64_S0));
	int const n = x64In(e, rm, X64_S1);
	xPush(X(e), RCX);
	xMovRR(X(e), 4, RCX, n);
	xShiftCl(X(e), ops[how], 8, R(X64_S0));
	xPop(X(e), RCX);
	int const d = x64Out(rd, X64_S0);
	xMovRR(X(e), 8, d, X64_S0);
	x64Put(e, rd, d);
#else
	static uint32_t const ops[] = { 0x9AC02000, 0x9AC02400, 0x9AC02800 };
	a64(e, ops[how] | (uint32_t) (rm << 16 | rn << 5 | rd));
#endif
}

static void field(struct A64* e, int rd, int rn, int from, int bits) {
	a64_ubfm_w(e, rd, rn, from, from + bits - 1);
}

static void insert(struct A64* e, int rd, int rn, int to, int bits) {
	a64_bfm_w(e, rd, rn, (32 - to) & 31, bits - 1);
}

// --- The stubs ---

static void makeStubs(struct A64* e) {
	static uint8_t const saved[][2] = { { 19, 20 }, { 21, 22 }, { 23, 24 }, { 25, 26 }, { 27, 28 } };
	stubEnter = e->p;
	a64_stp_x_pre(e, 29, 30, SP, -96);
	for (int i = 0; i < 5; i++) {
		a64_stp_x(e, saved[i][0], saved[i][1], SP, 16 + 16 * i);
	}
	a64_mov_x(e, CTX, T0);
	for (int i = 0; i < 16; i++) {
		if (host[i] != 0xFF) {
			a64_ldr_w(e, host[i], CTX, CTX_OFFSET(r) + 4 * (uint32_t) i);
		}
	}
	a64_ldr_w(e, DS, CTX, CTX_OFFSET(ds));
	a64_ldr_w(e, NZ, CTX, CTX_OFFSET(nz));
	a64_ldr_w(e, CARRY, CTX, CTX_OFFSET(carry));
	a64_ldr_w(e, SIGN, CTX, CTX_OFFSET(sign));
	a64_ldr_w(e, SHIFT, CTX, CTX_OFFSET(shift));
	a64_ldr_w(e, LEFT, CTX, CTX_OFFSET(left));
	a64_ldr_x(e, RAM, CTX, CTX_OFFSET(ram));
	a64_ldr_x(e, READS, CTX, CTX_OFFSET(reads));
	a64_ldr_x(e, WRITES, CTX, CTX_OFFSET(writes));
	a64_ldr_x(e, FLAGS, CTX, CTX_OFFSET(flags));
	a64_br(e, T1);

	stubDispatch = e->p;
	field(e, T1, T0, 0, 12);
	a64_ldr_x(e, T2, CTX, CTX_OFFSET(jumpTable));
	a64_add_x_lsl(e, T1, T2, T1, 4);
	a64_ldr_w(e, T2, T1, 0);
	a64_add_w_imm(e, T3, T0, 1);
	a64_cmp_w(e, T2, T3);
	a64ins* const miss = a64_bcond(e, A64_NE);
	a64_ldr_x(e, T1, T1, 8);
	a64_br(e, T1);
	a64_patch(miss, e->p);
	a64_mov_w_imm(e, T1, LEAVE_FIND);
	a64ins* const toLeave = a64_b(e);

	stubLink = e->p;
	a64_str_x(e, T2, CTX, CTX_OFFSET(site));
	a64_mov_w_imm(e, T1, LEAVE_LINK);

	stubLeave = e->p;
	a64_patch(toLeave, e->p);
	a64_str_w(e, T0, CTX, CTX_OFFSET(pc));
	a64_str_w(e, T1, CTX, CTX_OFFSET(why));
	for (int i = 0; i < 16; i++) {
		if (host[i] != 0xFF) {
			a64_str_w(e, host[i], CTX, CTX_OFFSET(r) + 4 * (uint32_t) i);
		}
	}
	a64_str_w(e, DS, CTX, CTX_OFFSET(ds));
	a64_str_w(e, NZ, CTX, CTX_OFFSET(nz));
	a64_str_w(e, CARRY, CTX, CTX_OFFSET(carry));
	a64_str_w(e, SIGN, CTX, CTX_OFFSET(sign));
	a64_str_w(e, SHIFT, CTX, CTX_OFFSET(shift));
	a64_str_w(e, LEFT, CTX, CTX_OFFSET(left));
	for (int i = 0; i < 5; i++) {
		a64_ldp_x(e, saved[i][0], saved[i][1], SP, 16 + 16 * i);
	}
	a64_ldp_x_post(e, 29, 30, SP, 96);
	a64_ret(e);
}

// --- Decoding ---

enum { SP_ = UNSP_SP, R2_ = UNSP_R2, R3_ = UNSP_R3, R4_ = UNSP_R4, BP_ = UNSP_BP, SR_ = UNSP_SR, PC_ = UNSP_PC };
enum { O_ADD = 0, O_ADC = 1, O_SUB = 2, O_SBC = 3, O_CMP = 4, O_NEG = 6, O_XOR = 8, O_LOAD = 9, O_OR = 10, O_AND = 11, O_TEST = 12, O_STORE = 13 };
enum { F_NZ = 1, F_S = 2, F_C = 4, F_ALL = 7 };

// What an instruction is once decoded: rd = rx top y, y being what the kind says
enum Kind {
	K_STEP,    // the interpreter's
	K_BRANCH,  // on condition top to target
	K_GOTO,    // target
	K_CALL,    // target
	K_JUMP_MR, // GOTO MR
	K_CALL_MR,
	K_RETF,
	K_NOP,
	K_IMM,     // y is value
	K_REG,     // y is ry
	K_SHIFT,   // y is ry, shifted (how) by value
	K_FIXED,   // y is [value]
	K_FRAME,   // y is [BP + value]
	K_POINTER, // y is {D:}[ry@], with how for the @
	K_TO_FIXED, // [value] = rx top ry
	K_PUSH,    // count registers from rd down, to [ry]
	K_POP,     // count from rd + 1 up
	K_MUL,     // rd * ry, with how for the signs
	K_BIT,     // bit value of rd, with how for what's done to it
	K_SHIFT_BY, // rd shifted by ry, with how
	K_DIVIDE,
	K_SET_DS,  // to value
	K_TO_DS,   // from ry
	K_FROM_DS, // into rd
};

struct Ins {
	uint8_t kind, top, rd, rx, ry, how, count, words, cycles;
	bool far, hold, leaves; // {D:}; interrupts wait for the next instruction; it may turn out to be the interpreter's
	uint8_t sets, uses, need;
	uint16_t value;
	uint32_t pc, target;
};

static bool plain(unsigned r) {
	return r != SR_ && r != PC_;
}

static bool aluTop(unsigned top) {
	return top != 5 && top != 7 && top < 14;
}

static uint8_t aluSets(unsigned top) {
	return top <= O_CMP ? F_ALL : F_NZ;
}

// The ALU kinds' last checks: a result to PC is a jump and sets no flags; one to SR is the interpreter's
static void aluFinish(struct Ins* i) {
	if (i->top == O_STORE) {
		i->sets = i->uses = 0;
		// (With ++Rs before, Rs stored is the new one)
		if (!plain(i->rd) || (i->kind == K_POINTER && i->how == 3 && i->rd == i->ry)) {
			i->kind = K_STEP;
		}
		return;
	}
	i->sets = i->rd == PC_ ? 0 : aluSets(i->top);
	i->uses = i->top == O_ADC || i->top == O_SBC ? F_C : 0;
	bool const usesX = i->top != O_LOAD && i->top != O_NEG;
	if (i->rd == SR_ || (usesX && !plain(i->rx)) || (i->rd == PC_ && (i->top == O_CMP || i->top == O_TEST))) {
		i->kind = K_STEP;
	}
}

static void decodeExt(struct Ins* i, const uint16_t* w, unsigned words) {
	if (words < 2) {
		return;
	}
	unsigned const x = w[1], top = x >> 12, ra = (x >> 9 & 7) | (x >> 5 & 8), rb = x & 15, rx = (x >> 9 & 7) + 8;
	i->top = (uint8_t) top;
	i->words = 2;
	switch (x >> 6 & 7) {
	case 0:
	case 4:
		if (!(x & 0xF0)) {
			if (aluTop(top) && top != O_STORE && plain(rb) && ra != PC_) {
				i->kind = K_REG;
				i->rd = i->rx = (uint8_t) ra;
				i->ry = (uint8_t) rb;
				i->cycles = 2;
				aluFinish(i);
			}
		} else if ((x & 0x1F0) == 0x20 && rb < 8 && plain(rb)) {
			i->kind = (x & 0x8000) ? K_PUSH : K_POP;
			i->count = (x >> 12 & 7) ? (x >> 12 & 7) : 8;
			i->rd = (uint8_t) rx;
			i->ry = (uint8_t) rb;
			i->cycles = (uint8_t) (i->count + ((x & 0x8000) ? 2 : 3));
			i->leaves = true;
		}
		return;
	case 1:
	case 5:
		if (words < 3 || !aluTop(top) || ra == PC_) {
			return;
		}
		i->words = 3;
		i->value = w[2];
		i->rd = (uint8_t) ra;
		i->rx = (uint8_t) rb;
		i->cycles = 3;
		if (!(x & 0x30)) {
			if (top != O_STORE) {
				i->kind = K_IMM;
				aluFinish(i);
			}
			return;
		}
		if (!(x & 0x20) || w[2] >= UNSP_JIT_RAM) {
			return;
		}
		i->hold = true;
		if (top == O_STORE) {
			if (plain(rb)) {
				i->kind = K_FIXED;
				i->rd = (uint8_t) rb;
			}
		} else if (!(x & 0x10)) {
			i->kind = K_FIXED;
			aluFinish(i);
		} else if (plain(ra) && plain(rb)) {
			i->kind = K_TO_FIXED;
			i->ry = (uint8_t) ra;
			aluFinish(i);
		}
		return;
	case 2:
		if (aluTop(top)) {
			i->kind = K_POINTER;
			i->rd = i->rx = (uint8_t) rx;
			i->ry = (uint8_t) ((x & 7) + 8);
			i->far = x & 0x20;
			i->how = x >> 3 & 3;
			i->cycles = i->how == 3 && top != O_STORE ? 4 : 3;
			i->leaves = true;
			aluFinish(i);
		}
		return;
	case 3:
		if (aluTop(top)) {
			i->kind = K_FRAME;
			i->rd = i->rx = (uint8_t) rx;
			i->value = x & 63;
			i->cycles = top == O_STORE ? 2 : 3;
			i->leaves = true;
			aluFinish(i);
		}
		return;
	case 6:
		if (aluTop(top) && top != O_STORE) {
			i->kind = K_IMM;
			i->rd = i->rx = (uint8_t) rx;
			i->value = x & 63;
			i->cycles = 2;
			aluFinish(i);
		}
		return;
	default:
		if (aluTop(top)) {
			i->kind = K_FIXED;
			i->rd = i->rx = (uint8_t) rx;
			i->value = x & 63;
			i->cycles = 2;
			aluFinish(i);
		}
	}
}

// The instruction at pc, the first of words in memory at w. One left as K_STEP is the interpreter's. The cycles are
// unsp.inc's for ISA 2.0
static struct Ins decode(uint32_t pc, const uint16_t* w, unsigned words) {
	struct Ins i = { .kind = K_STEP, .words = 1, .pc = pc };
	unsigned const op = w[0], top = op >> 12, rd = op >> 9 & 7, mode = op >> 6 & 7, rs = op & 7;
	uint16_t const next = words > 1 ? w[1] : 0;
	i.top = (uint8_t) top;
	i.rd = i.rx = (uint8_t) rd;
	i.ry = (uint8_t) rs;
	if (rd == PC_ && mode < 2 && top < 15) {
		i.kind = K_BRANCH;
		i.target = ((op & 0x40) ? pc + 1 - (op & 63) : pc + 1 + (op & 63)) & 0x3FFFFF;
		i.uses = F_ALL;
		return i;
	}
	if (top == 14) {
		if (!(op & 0x100)) {
			if (!(op & 0x80) && (op & 0x40) && plain(rd)) {
				i.kind = K_BIT;
				i.how = op >> 4 & 3;
				i.value = op & 15;
				i.cycles = 1;
				i.sets = i.uses = F_NZ;
			} else if (!(op & 0xC0) && (op & 8) && plain(rd) && plain(rs)) {
				i.kind = K_MUL;
				i.how = (op >> 8 & 1) | (op >> 11 & 2);
				i.cycles = 1;
			}
		} else if (!(op & 0x80) && (op & 8) && (op >> 4 & 7) < 6 && plain(rd) && plain(rs)) {
			i.kind = K_SHIFT_BY;
			i.how = op >> 4 & 7;
			i.cycles = (i.how & 1) ? 2 : 1;
			if (!(i.how & 1)) {
				i.sets = i.uses = F_C;
			}
		}
		return i;
	}
	if (top == 15) {
		if (op == 0xFF80) {
			decodeExt(&i, w, words);
			return i;
		}
		unsigned const sub = op >> 6 & 3;
		if (sub == 0 && !(op & 0x100) && rd == PC_) {
			i.kind = K_SET_DS;
			i.value = op & 63;
			i.cycles = 1;
		} else if (sub == 0 && !(op & 0x100) && (op >> 4 & 3) == 2) {
			if (plain(rs)) {
				i.kind = (op & 8) ? K_TO_DS : K_FROM_DS;
				i.rd = (uint8_t) rs;
				i.cycles = 1;
			}
		} else if (sub == 0 && (op >> 3 & 7) == 1) {
			if (plain(rd) && plain(rs)) {
				i.kind = K_MUL;
				i.how = (op >> 8 & 1) | (op >> 11 & 2);
				i.cycles = 1;
			}
		} else if (sub == 1 && !(op & 0x100)) {
			if (!(op & 0x200) && words > 1) {
				i.kind = K_CALL;
				i.words = 2;
				i.target = (op & 63u) << 16 | next;
				i.cycles = 3;
				i.uses = F_ALL;
				i.leaves = true;
			}
		} else if (sub >= 2 && !(op & 0x100) && rd == PC_) {
			if (op & 0x40) {
				i.kind = K_JUMP_MR;
				i.cycles = 2;
			} else if (words > 1) {
				i.kind = K_GOTO;
				i.words = 2;
				i.target = (op & 63u) << 16 | next;
				i.cycles = 3;
			}
			i.uses = F_ALL;
		} else if (sub == 1 && (op & 0x20)) {
			switch (rs) {
			case 5:
				i.kind = K_NOP;
				i.cycles = 1;
				break;
			case 1:
				i.kind = K_CALL_MR;
				i.cycles = 4;
				i.uses = F_ALL;
				i.leaves = true;
				break;
			case 2:
			case 3:
				i.kind = K_DIVIDE;
				i.how = rs & 1;
				i.cycles = 1;
				break;
			}
		}
		return i;
	}
	if (!aluTop(top)) {
		return i;
	}
	int const pcExtra = rd == PC_ ? 3 : 0;
	switch (mode) {
	case 0:
		i.kind = K_FRAME;
		i.value = op & 63;
		i.cycles = top == O_STORE ? 1 : 2;
		i.leaves = true;
		aluFinish(&i);
		return i;
	case 1:
		if (top != O_STORE) {
			i.kind = K_IMM;
			i.value = op & 63;
			i.cycles = 1;
			aluFinish(&i);
		}
		return i;
	case 2:
		if (op == 0x9A90) {
			i.kind = K_RETF;
			i.count = 2;
			i.ry = SP_;
			i.cycles = 6;
			i.uses = F_ALL;
			i.leaves = true;
			return i;
		}
		if ((top != O_LOAD && top != O_STORE) || op == 0x9A98 || !plain(rs)) {
			return i;
		}
		i.count = op >> 3 & 7;
		if (!i.count) {
			return i;
		}
		for (unsigned n = 0; n < i.count; n++) {
			unsigned const r = (top == O_STORE ? rd - n : rd + 1 + n) & 7;
			if (r == rs || (top == O_LOAD && r == SR_)) {
				return i;
			}
		}
		i.kind = top == O_STORE ? K_PUSH : K_POP;
		i.leaves = true;
		i.uses = top == O_STORE ? F_ALL : 0;
		i.cycles = (uint8_t) (i.count + (top == O_STORE ? 1 : 2));
		if (top == O_LOAD) {
			if (((rd + i.count) & 7) == PC_) {
				i.cycles += 2;
				i.sets = i.count > 1 ? F_NZ : 0;
			} else {
				i.sets = F_NZ;
				if (i.count > ((PC_ - rd - 1) & 7u)) {
					i.kind = K_STEP; // through PC and on
				}
			}
		}
		return i;
	case 3:
		if (plain(rs)) {
			i.kind = K_POINTER;
			i.far = op & 0x20;
			i.how = op >> 3 & 3;
			i.cycles = (uint8_t) (top == O_STORE ? 2 : (i.how == 3 ? 3 : 2) + pcExtra);
			i.leaves = true;
			aluFinish(&i);
		}
		return i;
	case 7:
		i.kind = K_FIXED;
		i.value = op & 63;
		i.cycles = (uint8_t) (1 + pcExtra);
		aluFinish(&i);
		return i;
	}
	unsigned const sft = op >> 5 & 7;
	if (sft) {
		if (top != O_STORE && plain(rs) && sft < 6) {
			i.kind = K_SHIFT;
			i.how = (uint8_t) sft;
			i.value = (op >> 3 & 3) + 1;
			i.cycles = (uint8_t) (1 + pcExtra);
			aluFinish(&i);
		}
		return i;
	}
	unsigned const form = op >> 3 & 3;
	if (form == 0) {
		if (top != O_STORE && plain(rs)) {
			i.kind = K_REG;
			i.cycles = (uint8_t) (1 + pcExtra);
			aluFinish(&i);
		}
		return i;
	}
	if (words < 2) {
		return i;
	}
	i.words = 2;
	i.value = next;
	i.rx = (uint8_t) rs;
	i.cycles = (uint8_t) (2 + (form < 3 ? pcExtra : 0));
	if (form == 1) {
		if (top != O_STORE) {
			i.kind = K_IMM;
			aluFinish(&i);
		}
		return i;
	}
	if (next >= UNSP_JIT_RAM) {
		return i;
	}
	i.hold = true;
	if (top == O_STORE) { // both forms store Rs
		if (plain(rs)) {
			i.kind = K_FIXED;
			i.rd = (uint8_t) rs;
			i.cycles = 2;
		}
	} else if (form == 2) {
		i.kind = K_FIXED;
		aluFinish(&i);
	} else if (plain(rd) && plain(rs)) {
		i.kind = K_TO_FIXED;
		i.ry = (uint8_t) rd;
		aluFinish(&i);
	}
	return i;
}

// --- Compiling ---

// What's put after the block, out of the way
struct Later {
	enum { L_STEP, L_SHORT, L_TAKEN, L_NEAR_LOAD, L_FAR_LOAD, L_FAR_STORE } what;
	a64ins* from[4];
	unsigned froms;
	a64ins* back;
	int reg;       // the value loaded or stored
	int nzIn;
	uint32_t pc;
	uint32_t used; // the cycles to charge
	bool hold;
	unsigned leave; // the L_STEP a load or store goes on to
};

struct Maker {
	struct A64 e;
	struct Later later[4 * LONGEST + 4];
	unsigned laters;
	uint32_t page; // the block's page, with its CS
	unsigned cs;
	int nzIn;       // N and Z are this register's value, or -1 for NZ
	uint32_t used;  // the cycles of the instructions before this one
	int step;       // this instruction's L_STEP, or -1
	bool hold;      // the instruction before holds interrupts off
	uint32_t pc;    // this instruction's address
};

static void laterFrom(struct Maker* m, unsigned l, a64ins* site) {
	m->later[l].from[m->later[l].froms++] = site;
}

static unsigned laterNew(struct Maker* m, int what) {
	struct Later* const l = &m->later[m->laters];
	memset(l, 0, sizeof *l);
	l->what = what;
	l->nzIn = m->nzIn;
	l->pc = m->pc;
	l->used = m->used;
	l->hold = m->hold;
	return m->laters++;
}

// Where this instruction goes to be run by the interpreter instead, from before it has changed anything
static unsigned laterStep(struct Maker* m) {
	if (m->step < 0) {
		m->step = (int) laterNew(m, L_STEP);
	}
	return (unsigned) m->step;
}

static void nzSettle(struct Maker* m) {
	if (m->nzIn >= 0) {
		a64_sxth_w(&m->e, NZ, host[m->nzIn]);
		m->nzIn = -1;
	}
}

// Before register r changes without N and Z following it
static void nzKeep(struct Maker* m, unsigned r) {
	if (m->nzIn == (int) r) {
		nzSettle(m);
	}
}

static void charge(struct Maker* m, uint32_t cycles) {
	if (cycles) {
		a64_sub_w_imm(&m->e, LEFT, LEFT, cycles);
	}
}

static void leave(struct Maker* m, uint32_t pc, unsigned why) {
	a64_mov_w_imm(&m->e, T0, pc);
	a64_mov_w_imm(&m->e, T1, why);
	a64_patch(a64_b(&m->e), stubLeave);
}

// On to a block at pc: linked to it within the page, whose code then always is where it is now
static void goTo(struct Maker* m, uint32_t pc) {
	struct A64* const e = &m->e;
	if ((pc & ~(UNSP_JIT_PAGE - 1u)) != m->page) {
		a64_mov_w_imm(e, T0, pc);
		a64_patch(a64_b(e), stubDispatch);
		return;
	}
	a64ins* const site = a64_link_site(e);
	a64_mov_w_imm(e, T0, pc);
	a64_patch(a64_adr(e, T2), site);
	a64_patch(a64_b(e), stubLink);
}

// The word at T0 into reg (T1), by way of T2 and T3
static void load(struct Maker* m, int reg, bool far) {
	struct A64* const e = &m->e;
	unsigned const step = laterStep(m);
	unsigned const l = laterNew(m, far ? L_FAR_LOAD : L_NEAR_LOAD);
	m->later[l].leave = step;
	m->later[l].reg = reg;
	if (far) {
		a64_lsr_w_imm(e, T2, T0, 15);
		a64_ldr_x_reg_lsl3(e, T2, READS, T2);
		laterFrom(m, l, a64_cbz_x(e, T2));
		field(e, T3, T0, 0, 15);
		ldrhX2(e, reg, T2, T3);
	} else {
		cmpRam(e, T0);
		laterFrom(m, l, a64_bcond(e, A64_HS));
		ldrhX2(e, reg, RAM, T0);
	}
	m->later[l].back = e->p;
}

// reg to T0, by way of T1, T2 and T3
static void store(struct Maker* m, int reg, bool far) {
	struct A64* const e = &m->e;
	unsigned const step = laterStep(m);
	if (!far) {
		cmpRam(e, T0);
		laterFrom(m, step, a64_bcond(e, A64_HS));
		strhX2(e, reg, RAM, T0);
		return;
	}
	unsigned const l = laterNew(m, L_FAR_STORE);
	m->later[l].leave = step;
	m->later[l].reg = reg;
	a64_lsr_w_imm(e, T2, T0, 15);
	a64_ldr_x_reg_lsl3(e, T3, WRITES, T2);
	laterFrom(m, l, a64_cbz_x(e, T3));
	a64_ldr_x_reg_lsl3(e, T2, FLAGS, T2);
	field(e, T1, T0, 6, 9);
	a64_ldrb_w_reg(e, T1, T2, T1);
	laterFrom(m, step, a64_cbnz_w(e, T1));
	field(e, T1, T0, 0, 15);
	strhX2(e, reg, T3, T1);
	m->later[l].back = e->p;
}

// A word of RAM at a known address
static void loadFixed(struct Maker* m, int reg, uint32_t a) {
	if (a < 0x1000) {
		a64_ldrh_w(&m->e, reg, RAM, a * 2);
	} else {
		a64_mov_w_imm(&m->e, T2, a);
		ldrhX2(&m->e, reg, RAM, T2);
	}
}

static void storeFixed(struct Maker* m, int reg, uint32_t a) {
	if (a < 0x1000) {
		a64_strh_w(&m->e, reg, RAM, a * 2);
	} else {
		a64_mov_w_imm(&m->e, T2, a);
		strhX2(&m->e, reg, RAM, T2);
	}
}

// rd = rn + v, v from -0xFFFF to 0xFFFF, by way of T3
static void addValue(struct A64* e, int rd, int rn, int v) {
	if (v >= 0 && v < 4096) {
		a64_add_w_imm(e, rd, rn, (uint32_t) v);
	} else if (v < 0 && v > -4096) {
		a64_sub_w_imm(e, rd, rn, (uint32_t) -v);
	} else {
		a64_mov_w_imm(e, T3, (uint32_t) v);
		a64_add_w(e, rd, rn, T3);
	}
}

// i's operation on x and y (a register, or -1 for i's value) into rd, or with keep into T0 alone; CMP and TEST go
// nowhere. x may be T0 and y T1; T2 and T3 are used
static void alu(struct Maker* m, const struct Ins* i, int x, int y, bool keep) {
	struct A64* const e = &m->e;
	unsigned const top = i->top;
	bool const none = top == O_CMP || top == O_TEST;
	int const to = none || keep ? T0 : host[i->rd];
	if (top <= O_CMP) {
		bool const minus = top >= O_SUB, carry = top == O_ADC || top == O_SBC;
		if (i->need & F_S) {
			a64_sxth_w(e, T2, x);
			if (y < 0) {
				int const v = (int16_t) i->value;
				addValue(e, SIGN, T2, minus ? -v : v);
			} else {
				a64_sxth_w(e, T3, y);
				(minus ? a64_sub_w : a64_add_w)(e, SIGN, T2, T3);
			}
			if (carry) {
				field(e, T3, CARRY, 16, 1);
				a64_add_w(e, SIGN, SIGN, T3);
				if (minus) {
					a64_sub_w_imm(e, SIGN, SIGN, 1);
				}
			}
		}
		if (carry) {
			field(e, T2, CARRY, 16, 1);
		}
		if (y < 0) {
			addValue(e, T0, x, minus ? -(int) i->value : (int) i->value);
		} else {
			(minus ? a64_sub_w : a64_add_w)(e, T0, x, y);
		}
		if (carry) {
			a64_add_w(e, T0, T0, T2);
			if (minus) {
				a64_sub_w_imm(e, T0, T0, 1);
			}
		}
		if (i->need & F_C) {
			if (minus) {
				add10000(e, CARRY, T0);
			} else {
				a64_mov_w(e, CARRY, T0);
			}
		}
		if (!none) {
			a64_uxth_w(e, to, T0);
		}
	} else {
		if (y < 0 && top != O_LOAD) {
			a64_mov_w_imm(e, T1, i->value);
			y = T1;
		}
		switch (top) {
		case O_NEG:
			a64_neg_w(e, T0, y);
			a64_uxth_w(e, to, T0);
			break;
		case O_XOR: a64_eor_w(e, to, x, y); break;
		case O_OR: a64_orr_w(e, to, x, y); break;
		case O_AND:
		case O_TEST: a64_and_w(e, to, x, y); break;
		default:
			if (y < 0) {
				a64_mov_w_imm(e, to, i->value);
			} else if (y != to) {
				a64_mov_w(e, to, y);
			}
		}
	}
	if (i->sets & F_NZ) {
		m->nzIn = -1;
		if (i->need & F_NZ) {
			if (none || keep) {
				a64_sxth_w(e, NZ, T0);
			} else {
				m->nzIn = i->rd;
			}
		}
	}
}

// The end of an instruction that has made T0 the next address
static void endAt(struct Maker* m, const struct Ins* i) {
	nzSettle(m);
	charge(m, m->used + i->cycles);
	if (i->hold) {
		a64_mov_w_imm(&m->e, T1, LEAVE_FIND | LEAVE_HOLD);
	}
	a64_patch(a64_b(&m->e), i->hold ? stubLeave : stubDispatch);
}

// An ALU instruction's result, to a register or to PC in this CS; true if that ends the block
static bool result(struct Maker* m, const struct Ins* i, int x, int y) {
	alu(m, i, x, y, i->rd == PC_);
	if (i->rd != PC_) {
		return false;
	}
	a64_mov_w_imm(&m->e, T1, m->cs << 16);
	a64_orr_w(&m->e, T0, T0, T1);
	endAt(m, i);
	return true;
}

// SR into rd, by way of t
static void makeSr(struct Maker* m, int rd, int t) {
	struct A64* const e = &m->e;
	nzSettle(m);
	a64_lsl_w_imm(e, rd, DS, 10);
	if (m->cs) {
		a64_add_w_imm(e, rd, rd, m->cs);
	}
	a64_lsr_w_imm(e, t, NZ, 31);
	insert(e, rd, t, 9, 1);
	a64_uxth_w(e, t, NZ);
	a64_cmp_w_imm(e, t, 0);
	a64_cset_w(e, t, A64_EQ);
	insert(e, rd, t, 8, 1);
	a64_lsr_w_imm(e, t, SIGN, 31);
	insert(e, rd, t, 7, 1);
	field(e, t, CARRY, 16, 1);
	insert(e, rd, t, 6, 1);
}

// T2 to n words of RAM starting off from the pointer in r, if they're all there
static void stackAt(struct Maker* m, unsigned r, int off, unsigned n) {
	struct A64* const e = &m->e;
	addValue(e, T0, host[r], off);
	a64_mov_w_imm(e, T2, UNSP_JIT_RAM + 1 - n);
	a64_cmp_w(e, T0, T2);
	laterFrom(m, laterStep(m), a64_bcond(e, A64_HS));
	a64_add_x_lsl(e, T2, RAM, T0, 1);
}

static void bump(struct Maker* m, unsigned r, int by) {
	nzKeep(m, r);
	addValue(&m->e, host[r], host[r], by);
	a64_uxth_w(&m->e, host[r], host[r]);
}

static void shifted(struct Maker* m, const struct Ins* i) {
	struct A64* const e = &m->e;
	int const s = host[i->ry], n = i->value;
	if (i->how == 2 || i->how == 4) { // LSL, ROL
		a64_lsl_w_imm(e, T0, SHIFT, 16);
		a64_orr_w(e, T0, T0, s);
		if (i->how == 4) {
			a64_lsr_w_imm(e, T2, T0, 20 - n);
		}
		a64_lsl_w_imm(e, T0, T0, n);
		if (i->how == 4) {
			a64_orr_w(e, T0, T0, T2);
		}
		field(e, SHIFT, T0, 16, 4);
		a64_uxth_w(e, T1, T0);
		return;
	}
	a64_lsl_w_imm(e, T0, s, 4);
	a64_orr_w(e, T0, T0, SHIFT);
	if (i->how == 1) {
		a64_sbfm_w(e, T0, T0, n, 19);
	} else {
		if (i->how == 5) {
			a64_lsl_w_imm(e, T2, T0, 20 - n);
		}
		a64_lsr_w_imm(e, T0, T0, n);
		if (i->how == 5) {
			a64_orr_w(e, T0, T0, T2);
		}
	}
	field(e, SHIFT, T0, 0, 4);
	field(e, T1, T0, 4, 16);
}

static void shiftBy(struct Maker* m, const struct Ins* i) {
	struct A64* const e = &m->e;
	int const d = host[i->rd];
	field(e, T1, host[i->ry], 0, 5);
	if (i->how & 1) {
		// The two halves of a 32-bit shift, from the register at the top or the bottom of 32 bits
		if (i->how == 3) {
			shiftX(e, SHIFT_LEFT, T0, d, T1);
		} else {
			a64_lsl_w_imm(e, T0, d, 16);
			if (i->how == 1) {
				a64_sxtw(e, T0, T0);
			}
			shiftX(e, i->how == 1 ? SHIFT_ARITH : SHIFT_RIGHT, T0, T0, T1);
		}
		nzKeep(m, UNSP_R3);
		nzKeep(m, UNSP_R4);
		a64_uxth_w(e, T1, T0);
		field(e, T2, T0, 16, 16);
		if (i->how == 3) {
			a64_mov_w(e, host[R3_], T1);
			a64_orr_w(e, host[R4_], host[R4_], T2);
		} else {
			a64_mov_w(e, host[R4_], T2);
			a64_orr_w(e, host[R3_], host[R3_], T1);
		}
		return;
	}
	nzKeep(m, i->rd);
	if (i->how == 2) {
		shiftX(e, SHIFT_LEFT, T0, d, T1);
	} else {
		// The last bit out ends up in bit 16, below the result
		if (i->how == 0) {
			a64_sxth_w(e, T0, d);
			a64_sxtw(e, T0, T0);
		} else {
			a64_mov_w(e, T0, d);
		}
		a64_lsl_x_imm(e, T0, T0, 17);
		shiftX(e, i->how == 0 ? SHIFT_ARITH : SHIFT_RIGHT, T0, T0, T1);
	}
	if (i->need & F_C) {
		// (No places leaves C as it was)
		a64_mov_w(e, T2, CARRY);
		a64_cmp_w_imm(e, T1, 0);
		a64_csel_w(e, CARRY, T2, T0, A64_EQ);
	}
	if (i->how == 2) {
		a64_uxth_w(e, d, T0);
	} else {
		a64_lsr_x_imm(e, T0, T0, 17);
		a64_uxth_w(e, d, T0);
	}
}

static void divide(struct Maker* m, const struct Ins* i) {
	struct A64* const e = &m->e;
	int const d = host[R2_], hi = host[R4_], lo = host[R3_];
	nzKeep(m, R3_);
	nzKeep(m, R4_);
	if (i->how == 0) { // DIVS
		a64_mov_w(e, T0, hi);
	} else {
		a64_add_w(e, T0, hi, d);
		a64_sub_w(e, T1, hi, d);
		a64_ldr_w(e, T2, CTX, CTX_OFFSET(aq));
		a64_cmp_w_imm(e, T2, 0);
		a64_csel_w(e, T0, T0, T1, A64_NE);
	}
	a64_eor_w(e, T1, T0, d);
	field(e, T1, T1, 15, 1);
	a64_str_w(e, T1, CTX, CTX_OFFSET(aq));
	if (i->how) {
		a64_eor_w_imm(e, T1, T1, 1);
	}
	a64_lsl_w_imm(e, T0, T0, 1);
	a64_lsr_w_imm(e, T2, lo, 15);
	a64_orr_w(e, T0, T0, T2);
	a64_uxth_w(e, hi, T0);
	a64_lsl_w_imm(e, T0, lo, 1);
	a64_orr_w(e, T0, T0, T1);
	a64_uxth_w(e, lo, T0);
}

// Goes to l if the condition holds
static void branchIf(struct Maker* m, unsigned cond, unsigned l) {
	struct A64* const e = &m->e;
	bool const zero = cond == 4 || cond == 5 || (cond >= 8 && cond <= 11);
	int z = T0;
	if (zero) {
		if (m->nzIn >= 0) {
			z = host[m->nzIn];
		} else {
			a64_uxth_w(e, T0, NZ);
		}
	}
	a64ins* skip;
	switch (cond) {
	case 0: laterFrom(m, l, a64_tbz(e, CARRY, 16)); break;
	case 1: laterFrom(m, l, a64_tbnz(e, CARRY, 16)); break;
	case 2: laterFrom(m, l, a64_tbz(e, SIGN, 31)); break;
	case 3: laterFrom(m, l, a64_tbnz(e, SIGN, 31)); break;
	case 4: laterFrom(m, l, a64_cbnz_w(e, z)); break;
	case 5: laterFrom(m, l, a64_cbz_w(e, z)); break;
	case 6: laterFrom(m, l, m->nzIn >= 0 ? a64_tbz(e, host[m->nzIn], 15) : a64_tbz(e, NZ, 31)); break;
	case 7: laterFrom(m, l, m->nzIn >= 0 ? a64_tbnz(e, host[m->nzIn], 15) : a64_tbnz(e, NZ, 31)); break;
	case 8:
		laterFrom(m, l, a64_cbz_w(e, z));
		laterFrom(m, l, a64_tbz(e, CARRY, 16));
		break;
	case 9:
		skip = a64_cbz_w(e, z);
		laterFrom(m, l, a64_tbnz(e, CARRY, 16));
		a64_patch(skip, e->p);
		break;
	case 10:
		laterFrom(m, l, a64_cbz_w(e, z));
		laterFrom(m, l, a64_tbnz(e, SIGN, 31));
		break;
	case 11:
		skip = a64_cbz_w(e, z);
		laterFrom(m, l, a64_tbz(e, SIGN, 31));
		a64_patch(skip, e->p);
		break;
	default:
		if (m->nzIn >= 0) {
			a64_sxth_w(e, T0, host[m->nzIn]);
			a64_eor_w(e, T0, T0, SIGN);
		} else {
			a64_eor_w(e, T0, NZ, SIGN);
		}
		laterFrom(m, l, cond == 12 ? a64_tbz(e, T0, 31) : a64_tbnz(e, T0, 31));
	}
}

// One instruction; true if it ends the block
static bool make(struct Maker* m, const struct Ins* i) {
	struct A64* const e = &m->e;
	switch ((enum Kind) i->kind) {
	case K_STEP:
		nzSettle(m);
		charge(m, m->used);
		leave(m, i->pc, LEAVE_STEP | (m->hold ? LEAVE_HOLD : 0));
		return true;
	case K_NOP:
		return false;
	case K_BRANCH: {
		if (i->top == 14) {
			nzSettle(m);
			charge(m, m->used + 4);
			goTo(m, i->target);
			return true;
		}
		unsigned const l = laterNew(m, L_TAKEN);
		m->later[l].pc = i->target;
		m->later[l].used = m->used + 4;
		branchIf(m, i->top, l);
		return false;
	}
	case K_GOTO:
		nzSettle(m);
		charge(m, m->used + i->cycles);
		goTo(m, i->target);
		return true;
	case K_JUMP_MR:
		a64_lsl_w_imm(e, T0, host[R4_], 26);
		a64_lsr_w_imm(e, T0, T0, 10);
		a64_orr_w(e, T0, T0, host[R3_]);
		endAt(m, i);
		return true;
	case K_CALL:
	case K_CALL_MR: {
		uint32_t const back = i->pc + i->words;
		stackAt(m, SP_, -1, 2);
		a64_mov_w_imm(e, T1, back & 0xFFFF);
		a64_strh_w(e, T1, T2, 2);
		makeSr(m, T1, T0);
		a64_strh_w(e, T1, T2, 0);
		bump(m, SP_, -2);
		if (i->kind == K_CALL) {
			charge(m, m->used + i->cycles);
			goTo(m, i->target);
		} else {
			a64_lsl_w_imm(e, T0, host[R4_], 26);
			a64_lsr_w_imm(e, T0, T0, 10);
			a64_orr_w(e, T0, T0, host[R3_]);
			endAt(m, i);
		}
		return true;
	}
	case K_RETF:
		stackAt(m, SP_, 1, 2);
		a64_ldrh_w(e, T1, T2, 0);
		a64_ldrh_w(e, T0, T2, 2);
		m->nzIn = -1;
		bump(m, SP_, 2);
		field(e, DS, T1, 10, 6);
		a64_lsl_w_imm(e, SIGN, T1, 24);
		a64_lsl_w_imm(e, CARRY, T1, 10);
		field(e, T2, T1, 8, 1);
		a64_eor_w_imm(e, T2, T2, 1);
		field(e, NZ, T1, 9, 1);
		a64_lsl_w_imm(e, NZ, NZ, 31);
		a64_orr_w(e, NZ, NZ, T2);
		field(e, T1, T1, 0, 6);
		a64_lsl_w_imm(e, T1, T1, 16);
		a64_orr_w(e, T0, T0, T1);
		endAt(m, i);
		return true;
	case K_IMM:
		return result(m, i, plain(i->rx) ? host[i->rx] : T0, -1);
	case K_REG:
		return result(m, i, plain(i->rx) ? host[i->rx] : T0, host[i->ry]);
	case K_SHIFT:
		shifted(m, i);
		return result(m, i, plain(i->rx) ? host[i->rx] : T0, T1);
	case K_FIXED:
		if (i->top == O_STORE) {
			storeFixed(m, host[i->rd], i->value);
			return false;
		}
		loadFixed(m, T1, i->value);
		return result(m, i, plain(i->rx) ? host[i->rx] : T0, T1);
	case K_TO_FIXED:
		if (i->top != O_LOAD && i->top != O_NEG) {
			alu(m, i, host[i->rx], host[i->ry], true);
		} else {
			alu(m, i, T0, host[i->ry], true);
		}
		if (i->top != O_CMP && i->top != O_TEST) {
			storeFixed(m, T0, i->value);
		}
		return false;
	case K_FRAME:
		a64_add_w_imm(e, T0, host[BP_], i->value);
		a64_uxth_w(e, T0, T0);
		if (i->top == O_STORE) {
			store(m, host[i->rd], false);
			return false;
		}
		load(m, T1, false);
		return result(m, i, plain(i->rx) ? host[i->rx] : T0, T1);
	case K_POINTER: {
		int const s = host[i->ry], by = i->how == 0 ? 0 : i->how == 1 ? -1 : 1;
		if (i->far) {
			a64_orr_x_lsl(e, T0, s, DS, 16);
		} else {
			a64_mov_w(e, T0, s);
		}
		if (i->how == 3) {
			a64_add_w_imm(e, T0, T0, 1);
			field(e, T0, T0, 0, i->far ? 22 : 16);
		}
		if (i->top == O_STORE) {
			store(m, host[i->rd], i->far);
		} else {
			load(m, T1, i->far);
		}
		if (by) {
			if (!(i->sets & F_NZ)) {
				nzKeep(m, i->ry);
			}
			if (i->how != 3) {
				if (by > 0) {
					a64_add_w_imm(e, T0, T0, 1);
				} else {
					a64_sub_w_imm(e, T0, T0, 1);
				}
			}
			if (i->far) {
				field(e, DS, T0, 16, 6);
			}
			a64_uxth_w(e, s, T0);
		}
		if (i->top == O_STORE) {
			return false;
		}
		return result(m, i, plain(i->rx) ? host[i->rx] : T0, T1);
	}
	case K_PUSH: {
		stackAt(m, i->ry, 1 - i->count, i->count);
		for (unsigned n = 0; n < i->count; n++) {
			unsigned const r = i->rd >= 8 ? 8 + ((i->rd - n) & 7u) : (i->rd - n) & 7u;
			int from = r < 16 && host[r] != 0xFF ? host[r] : T1;
			if (r == SR_) {
				makeSr(m, T1, T0);
			} else if (r == PC_) {
				a64_mov_w_imm(e, T1, (i->pc + i->words) & 0xFFFF);
			}
			a64_strh_w(e, from, T2, 2 * (i->count - 1 - n));
		}
		bump(m, i->ry, -(int) i->count);
		return false;
	}
	case K_POP: {
		stackAt(m, i->ry, 1, i->count);
		unsigned last = 0;
		bool jump = false;
		for (unsigned n = 0; n < i->count; n++) {
			unsigned const r = i->rd >= 8 ? 8 + ((i->rd + 1 + n) & 7u) : (i->rd + 1 + n) & 7u;
			if (r == PC_) {
				a64_ldrh_w(e, T0, T2, 2 * n);
				jump = true;
				continue;
			}
			if (!i->sets) {
				nzKeep(m, r);
			}
			a64_ldrh_w(e, host[r], T2, 2 * n);
			last = r;
		}
		if (i->sets) {
			m->nzIn = (int) last;
		}
		bump(m, i->ry, i->count);
		if (jump) {
			a64_mov_w_imm(e, T1, m->cs << 16);
			a64_orr_w(e, T0, T0, T1);
			endAt(m, i);
		}
		return jump;
	}
	case K_MUL:
		((i->how & 1) ? a64_sxth_w : a64_mov_w)(e, T0, host[i->rd]);
		((i->how & 2) ? a64_sxth_w : a64_mov_w)(e, T1, host[i->ry]);
		a64_mul_w(e, T0, T0, T1);
		nzKeep(m, R3_);
		nzKeep(m, R4_);
		a64_uxth_w(e, host[R3_], T0);
		a64_lsr_w_imm(e, host[R4_], T0, 16);
		return false;
	case K_BIT:
		if (i->need & F_NZ) {
			nzSettle(m);
			field(e, T0, host[i->rd], i->value, 1);
			a64_lsr_w_imm(e, NZ, NZ, 31);
			a64_lsl_w_imm(e, NZ, NZ, 31);
			a64_orr_w(e, NZ, NZ, T0);
		}
		m->nzIn = -1;
		if (i->how) {
			a64_mov_w_imm(e, T1, i->how == 2 ? 0xFFFFu & ~(1u << i->value) : 1u << i->value);
			(i->how == 1 ? a64_orr_w : i->how == 2 ? a64_and_w : a64_eor_w)(e, host[i->rd], host[i->rd], T1);
		}
		return false;
	case K_SHIFT_BY:
		shiftBy(m, i);
		return false;
	case K_DIVIDE:
		divide(m, i);
		return false;
	case K_SET_DS:
		a64_mov_w_imm(e, DS, i->value);
		return false;
	case K_TO_DS:
		field(e, DS, host[i->rd], 0, 6);
		return false;
	case K_FROM_DS:
		nzKeep(m, i->rd);
		a64_mov_w(e, host[i->rd], DS);
		return false;
	}
	return false;
}

static void makeLater(struct Maker* m) {
	struct A64* const e = &m->e;
	// The loads and stores first, since they go on to the steps
	for (unsigned n = 0; n < m->laters; n++) {
		struct Later* const l = &m->later[n];
		if (l->what < L_NEAR_LOAD) {
			continue;
		}
		for (unsigned f = 0; f < l->froms; f++) {
			a64_patch(l->from[f], e->p);
		}
		if (l->what == L_NEAR_LOAD) {
			a64_lsr_w_imm(e, T2, T0, 15);
			a64_ldr_x_reg_lsl3(e, T2, READS, T2);
			laterFrom(m, l->leave, a64_cbz_x(e, T2));
			field(e, T3, T0, 0, 15);
			ldrhX2(e, l->reg, T2, T3);
		} else {
			cmpRam(e, T0);
			laterFrom(m, l->leave, a64_bcond(e, A64_HS));
			(l->what == L_FAR_LOAD ? ldrhX2 : strhX2)(e, l->reg, RAM, T0);
		}
		a64_patch(a64_b(e), l->back);
	}
	for (unsigned n = 0; n < m->laters; n++) {
		struct Later* const l = &m->later[n];
		if (l->what >= L_NEAR_LOAD || !l->froms) {
			continue;
		}
		for (unsigned f = 0; f < l->froms; f++) {
			a64_patch(l->from[f], e->p);
		}
		m->nzIn = l->nzIn;
		nzSettle(m);
		charge(m, l->used);
		if (l->what == L_TAKEN) {
			goTo(m, l->pc);
		} else {
			leave(m, l->pc, l->what == L_SHORT ? LEAVE_SHORT : LEAVE_STEP | (l->hold ? LEAVE_HOLD : 0));
		}
	}
}

static bool ends(const struct Ins* i) {
	switch ((enum Kind) i->kind) {
	case K_STEP: case K_GOTO: case K_CALL: case K_JUMP_MR: case K_CALL_MR: case K_RETF:
		return true;
	case K_BRANCH:
		return i->top == 14;
	case K_POP:
		return i->rd < 8 && ((i->rd + i->count) & 7) == PC_;
	case K_IMM: case K_REG: case K_SHIFT: case K_FIXED: case K_FRAME: case K_POINTER:
		return i->rd == PC_ && i->top != O_STORE;
	default:
		return false;
	}
}

// Whether at, a word of code, is in the memory that's watched, and which it is
static bool watched(const struct UnspJit* j, const uint16_t* at, uint32_t* word) {
	uintptr_t const off = (uintptr_t) at - (uintptr_t) j->memory.big;
	*word = (uint32_t) (off / 2);
	return j->memory.big && (uintptr_t) at >= (uintptr_t) j->memory.big && off / 2 < j->memory.bigWords;
}

// The code for pc, in memory at at; NULL if its first instruction is the interpreter's
static const a64ins* compile(struct UnspJit* j, uint32_t pc, const uint16_t* at, bool* full) {
	static struct Ins ins[LONGEST];
	static struct Maker maker;
	unsigned count = 0;
	uint32_t const page = pc & ~(UNSP_JIT_PAGE - 1u);
	uint32_t a = pc;
	bool ended = false;
	while (count < LONGEST && !ended && a < page + UNSP_JIT_PAGE) {
		uint32_t word;
		if (watched(j, at + (a - pc), &word) && j->spoiled[word / UNSP_JIT_GRAIN] >= GIVE_UP) {
			break;
		}
		ins[count] = decode(a, at + (a - pc), page + UNSP_JIT_PAGE - a);
		a += ins[count].words;
		if (a == page + UNSP_JIT_PAGE) {
			ins[count].kind = K_STEP; // PC goes on into the next page, and perhaps CS
			ins[count].sets = 0;
			ins[count].uses = F_ALL;
		}
		ended = ends(&ins[count]);
		count++;
	}
	*full = false;
	if (!count || ins[0].kind == K_STEP) {
		return NULL;
	}
	uint32_t before = 0;
	for (unsigned n = 0; n + 1 < count; n++) {
		before += ins[n].kind == K_BRANCH ? 1 : ins[n].cycles;
	}
	uint8_t live = F_ALL;
	for (unsigned n = count; n-- > 0;) {
		if (ins[n].kind == K_STEP) {
			live = F_ALL;
			continue;
		}
		ins[n].need = live & ins[n].sets;
		live = (uint8_t) ((live & ~ins[n].sets) | ins[n].uses | (ins[n].leaves ? F_ALL : 0));
	}
	struct Maker* const m = &maker;
	memset(&m->e, 0, sizeof m->e);
#ifdef __x86_64__
	m->e.start = codeStart;
#endif
	m->e.p = codeAt;
	m->e.end = codeEnd;
	m->laters = 0;
	m->page = page;
	m->cs = pc >> 16;
	m->nzIn = -1;
	m->used = 0;
	m->hold = false;
	m->pc = pc;
	m->step = -1;
	unsigned const tooShort = laterNew(m, L_SHORT);
	a64_cmp_w_imm(&m->e, LEFT, before);
	laterFrom(m, tooShort, a64_bcond(&m->e, A64_LE));
	bool done = false;
	for (unsigned n = 0; n < count && !done; n++) {
		m->pc = ins[n].pc;
		m->step = -1;
		done = make(m, &ins[n]);
		m->used += ins[n].kind == K_BRANCH ? 1 : ins[n].cycles;
		m->hold = ins[n].hold;
	}
	if (!done) {
		nzSettle(m);
		charge(m, m->used);
		if (m->hold) {
			leave(m, a, LEAVE_FIND | LEAVE_HOLD);
		} else {
			goTo(m, a);
		}
	}
	makeLater(m);
	if (m->e.full) {
		*full = true;
		return NULL;
	}
	const a64ins* const code = codeAt;
	codeAt = m->e.p;
#ifndef __x86_64__
	codeMemFlush((char*) (uintptr_t) code, (char*) codeAt);
#endif
	for (uint32_t w = 0; w < a - pc; w++) {
		uint32_t word;
		if (watched(j, at + w, &word)) {
			uint32_t const g = word / UNSP_JIT_GRAIN;
			j->grain[g] = 1;
			j->words[word >> 3] |= (uint8_t) (1u << (word & 7));
			j->low = g < j->low ? g : j->low;
			j->high = g > j->high ? g : j->high;
		}
	}
	return code;
}

static unsigned blockSlot(uint32_t pc, const uint16_t* at) {
	return (pc ^ (uint32_t) ((uintptr_t) at >> 16) * 0x9E5) & (BLOCKS - 1);
}

// The block at pc; its code is NULL if the interpreter is to run what's there
static const a64ins* find(struct UnspJit* j, uint32_t pc) {
	const uint16_t* const page = j->memory.readPage[pc >> 15];
	if (!page || pc < UNSP_JIT_PAGE) {
		return NULL;
	}
	const uint16_t* const at = page + (pc & (UNSP_JIT_PAGE - 1));
	struct Block* const b = &j->blocks[blockSlot(pc, at)];
	if (b->at != at || b->pc != pc) {
		bool full;
		codeMemWrite();
		const a64ins* code = compile(j, pc, at, &full);
		if (full) {
			unspJitFlush(j);
			code = compile(j, pc, at, &full);
		}
		codeMemRun();
		b->at = at;
		b->pc = pc;
		b->code = code;
	}
	if (b->code) {
		struct Jump* const jump = &j->jumps[pc & (JUMPS - 1)];
		jump->key = pc + 1;
		jump->code = b->code;
	}
	return b->code;
}

void unspJitFlush(struct UnspJit* j) {
	codeAt = codeBlocks;
	j->site = NULL;
	memset(j->blocks, 0, sizeof j->blocks);
	unspJitMoved(j);
	if (j->low <= j->high) {
		memset(&j->grain[j->low], 0, j->high - j->low + 1);
		memset(&j->words[j->low * (UNSP_JIT_GRAIN / 8)], 0, (j->high - j->low + 1) * (UNSP_JIT_GRAIN / 8));
	}
	j->low = UINT32_MAX;
	j->high = 0;
}

void unspJitMoved(struct UnspJit* j) {
	memset(j->jumps, 0, sizeof j->jumps);
}

const uint8_t* unspJitFlags(const struct UnspJit* j) {
	return j->grain;
}

void unspJitWritten(struct UnspJit* j, const uint16_t* at, uint16_t v) {
	uint32_t word;
	if (watched(j, at, &word) && *at != v && (j->words[word >> 3] >> (word & 7) & 1)) {
		uint8_t* const spoiled = &j->spoiled[word / UNSP_JIT_GRAIN];
		if (*spoiled < GIVE_UP) {
			++*spoiled;
		}
		unspJitFlush(j);
	}
}

struct UnspJit* unspJitNew(const struct UnspJitMemory* memory) {
	if (!codeStart) {
		a64ins* const code = a64_code_alloc(CODE_SIZE);
		if (!code) {
			return NULL;
		}
		struct A64 e;
		memset(&e, 0, sizeof e);
#ifdef __x86_64__
		e.start = code;
#endif
		e.p = code;
		e.end = code + CODE_SIZE / sizeof *code;
		codeMemWrite();
		makeStubs(&e);
		codeMemRun();
		codeMemFlush((char*) code, (char*) e.p);
		codeStart = code;
		codeBlocks = codeAt = e.p;
		codeEnd = code + CODE_SIZE / sizeof *code;
	}
	struct UnspJit* const j = calloc(1, sizeof *j);
	if (!j) {
		return NULL;
	}
	size_t const grains = memory->bigWords / UNSP_JIT_GRAIN + 1;
	j->memory = *memory;
	j->grain = calloc(grains, 1);
	j->words = calloc(grains, UNSP_JIT_GRAIN / 8);
	j->spoiled = calloc(grains, 1);
	if (!j->grain || !j->words || !j->spoiled) {
		unspJitFree(j);
		return NULL;
	}
	j->ram = memory->ram;
	j->reads = memory->readPage;
	j->writes = memory->writePage;
	j->flags = memory->flagPage;
	j->jumpTable = j->jumps;
	j->low = UINT32_MAX;
	return j;
}

void unspJitFree(struct UnspJit* j) {
	if (!j) {
		return;
	}
	if (codeOwner == j) {
		codeOwner = NULL;
	}
	free(j->grain);
	free(j->words);
	free(j->spoiled);
	free(j);
}

uint32_t unspJitRun(struct UnspJit* j, struct Unsp* c, uint32_t left, bool* tail) {
	*tail = false;
	if (c->fraction) {
		return 0;
	}
	if (codeOwner != j) {
		codeOwner = j;
		unspJitFlush(j);
	}
	uint32_t pc = (uint32_t) (c->r[UNSP_SR] & 0x3F) << 16 | c->r[UNSP_PC];
	const a64ins* code = find(j, pc);
	if (!code) {
		return 0;
	}
	uint8_t* const sb = &c->sb[c->inFiq ? UNSP_SB_FIQ : c->inIrq ? UNSP_SB_IRQ : UNSP_SB_USER];
	for (unsigned i = 0; i < 16; i++) {
		j->r[i] = c->r[i];
	}
	unsigned const sr = c->r[UNSP_SR];
	j->ds = sr >> 10;
	j->nz = (sr & UNSP_N ? 0x80000000u : 0) | (sr & UNSP_Z ? 0 : 1);
	j->sign = sr & UNSP_S ? 0x80000000u : 0;
	j->carry = sr & UNSP_C ? 0x10000 : 0;
	j->shift = *sb;
	j->aq = c->aq;
	j->left = (int32_t) left;
	union {
		const void* p;
		void (*f)(struct UnspJit*, const void*);
	} const enter = { stubEnter };
	do {
		enter.f(j, code);
		pc = j->pc;
		unsigned const why = j->why & 7;
		if (why == LEAVE_STEP || j->left <= 0) {
			break;
		}
		if (why == LEAVE_SHORT) {
			*tail = true;
			break;
		}
		a64ins* const site = why == LEAVE_LINK ? j->site : NULL;
		j->site = site;
		code = find(j, pc);
		// (A flush to make room clears it)
		if (code && j->site) {
			a64_link(j->site, code);
		}
	} while (code);
	c->hold = j->why & LEAVE_HOLD;
	for (unsigned i = 0; i < 16; i++) {
		c->r[i] = (uint16_t) j->r[i];
	}
	c->r[UNSP_PC] = (uint16_t) pc;
	c->r[UNSP_SR] = (uint16_t) (j->ds << 10 | (j->nz >> 31 ? UNSP_N : 0) | (j->nz & 0xFFFF ? 0 : UNSP_Z) | (j->sign >> 31 ? UNSP_S : 0) |
	                            (j->carry >> 16 & 1 ? UNSP_C : 0) | (pc >> 16));
	*sb = (uint8_t) j->shift;
	c->aq = j->aq;
	return left - (uint32_t) j->left;
}

#else

#include <stddef.h>

struct UnspJit* unspJitNew(const struct UnspJitMemory* memory) {
	(void) memory;
	return NULL;
}

void unspJitFree(struct UnspJit* j) {
	(void) j;
}

void unspJitFlush(struct UnspJit* j) {
	(void) j;
}

void unspJitMoved(struct UnspJit* j) {
	(void) j;
}

const uint8_t* unspJitFlags(const struct UnspJit* j) {
	(void) j;
	return NULL;
}

void unspJitWritten(struct UnspJit* j, const uint16_t* at, uint16_t v) {
	(void) j;
	(void) at;
	(void) v;
}

uint32_t unspJitRun(struct UnspJit* j, struct Unsp* c, uint32_t left, bool* tail) {
	(void) j;
	(void) c;
	(void) left;
	*tail = false;
	return 0;
}

#endif
