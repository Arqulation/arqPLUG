/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ARQPLUG_POLLUX_JIT_COMPILE_H
#define ARQPLUG_POLLUX_JIT_COMPILE_H

#include "jit-internal.h"

// The parts of compiling a block that don't depend on the host CPU: which instructions are compiled
// and which go to the interpreter, which flags are live, and the kinds of memory access. Each backend
// includes this.

// The flags, one bit each.
enum {
	F_V = 1,
	F_C = 2,
	F_Z = 4,
	F_N = 8,
	F_ALL = 15,
};

// Where a shifter's carry comes from: kept, known when compiling, or worked out when it runs.
enum {
	CARRY_SAME,
	CARRY_0,
	CARRY_1,
	CARRY_REG,
};

// The memory routines: loads return the value, stores take one.
enum MemKind {
	MEM_LOAD32,
	MEM_LOAD16,
	MEM_LOAD8,
	MEM_LOADS8,
	MEM_LOADS16,
	MEM_STORE32,
	MEM_STORE16,
	MEM_STORE8,
	MEM_KINDS,
};

static inline int accessSize(int kind) {
	switch (kind) {
	case MEM_LOAD32:
	case MEM_STORE32:
		return 4;
	case MEM_LOAD16:
	case MEM_LOADS16:
	case MEM_STORE16:
		return 2;
	default:
		return 1;
	}
}

static inline bool isStore(int kind) {
	return kind >= MEM_STORE32;
}

static inline bool isSigned(int kind) {
	return kind == MEM_LOADS8 || kind == MEM_LOADS16;
}

static inline int memKind(const struct Inst* in) {
	if (!in->load) {
		return in->size == 4 ? MEM_STORE32 : in->size == 2 ? MEM_STORE16 : MEM_STORE8;
	}
	if (in->size == 4) {
		return MEM_LOAD32;
	}
	if (in->size == 2) {
		return in->signExtend ? MEM_LOADS16 : MEM_LOAD16;
	}
	return in->signExtend ? MEM_LOADS8 : MEM_LOAD8;
}

// The value r15 reads as in an instruction.
static inline uint32_t pcRead(const struct Inst* in) {
	return in->address + (in->thumb ? 4 : 8);
}

// The four that only set flags.
static inline bool isTest(int op) {
	return op >= ALU_TST && op <= ALU_CMN;
}

// The operations whose carry comes from the shifter, not from an addition.
static inline bool isLogical(int op) {
	switch (op) {
	case ALU_AND:
	case ALU_EOR:
	case ALU_TST:
	case ALU_TEQ:
	case ALU_ORR:
	case ALU_MOV:
	case ALU_BIC:
	case ALU_MVN:
		return true;
	default:
		return false;
	}
}

// Whether the second operand is a register shifted by another register.
static inline bool shiftsByReg(const struct Inst* in) {
	return !in->op2.isImm && in->op2.byReg;
}

// Data processing, but for writes to r15 that set flags (the SPSR's restore) and r15 in a shift by
// a register, which reads it 12 ahead.
static inline bool aluCompiles(const struct Inst* in) {
	if (in->rd == 15 && (in->setFlags || isTest(in->op))) {
		return false;
	}
	return !shiftsByReg(in) || (in->rn != 15 && in->op2.rm != 15 && in->op2.rs != 15);
}

// Loads and stores, but for loads of less than a word into r15 and writeback to r15; LDRD and STRD
// but for a pair reaching r15. A word loaded into r15 jumps through the dispatcher, as LDM's.
static inline bool memCompiles(const struct Inst* in) {
	if (in->size == 8 && in->rd >= 14) {
		return false;
	}
	if (!in->op2.isImm && in->op2.rm == 15) {
		return false;
	}
	if (!in->thumb && (in->opcode & 0x0D200000) == 0x04200000) {   // LDRT and STRT, which go as a user's
		return false;
	}
	return !(in->load && in->rd == 15 && in->size != 4) && !(in->writeback && in->rn == 15);
}

// LDM and STM, but for an empty list, the user bank, r15 as the base, and writeback with the base
// in the list.
static inline bool blockCompiles(const struct Inst* in) {
	return in->list && !in->userBank && in->rn != 15 && !(in->writeback && (in->list & (1u << in->rn)));
}

// MUL and MLA.
static inline bool mulCompiles(const struct Inst* in) {
	return in->rd != 15 && !(in->accumulate && in->rn == 15);
}

// UMULL, SMULL, UMLAL and SMLAL, but for r15.
static inline bool mullCompiles(const struct Inst* in) {
	return in->rd != 15 && in->rdHi != 15;
}

// The halfword multiplies (SMULxy, SMLAxy, SMULWy, SMLAWy, SMLALxy), but for r15 in any of
// their registers. They leave NZCV alone; the accumulating ones but SMLALxy set Q on overflow.
static inline bool smulCompiles(const struct Inst* in) {
	return in->rd != 15 && in->rn != 15 && in->rm != 15 && in->rs != 15;
}

// MSR to the CPSR's flags alone.
static inline bool msrCompiles(const struct Inst* in) {
	return !in->spsr && !(in->fieldMask & 0x00FFFFFF) && (in->op2.isImm || in->op2.rm != 15);
}

// The carry a shifter leaves, where an instruction's flags take it from the shifter.
static inline int shifterCarry(const struct Inst* in) {
	const struct Operand* op = &in->op2;
	if (op->isImm) {
		return op->immRotated ? ((op->imm >> 31) ? CARRY_1 : CARRY_0) : CARRY_SAME;
	}
	return op->type == SHIFT_LSL && !op->amount && !op->byReg ? CARRY_SAME : CARRY_REG;
}

// The flags an instruction compiled here writes (0 for the ones handed to the interpreter).
static inline int flagsWritten(const struct Inst* in) {
	switch (in->kind) {
	case I_ALU:
		if (!in->setFlags || !aluCompiles(in) || in->rd == 15) {
			return 0;
		}
		if (!isLogical(in->op)) {
			return F_ALL;
		}
		return F_N | F_Z | (shifterCarry(in) != CARRY_SAME ? F_C : 0);
	case I_MUL:
		return in->setFlags && mulCompiles(in) ? F_N | F_Z : 0;
	case I_MULL:
		return in->setFlags && mullCompiles(in) ? F_N | F_Z : 0;
	case I_MSR:
		return msrCompiles(in) && (in->fieldMask & 0xF0000000u) ? F_ALL : 0;
	default:
		return 0;
	}
}

// Whether a shifter or address offset reads the carry: RRX, and a shift by a register of 0.
static inline bool readsCarry(const struct Operand* op) {
	return !op->isImm && (op->byReg || (op->type == SHIFT_ROR && op->amount == 0));
}

// The flags a condition looks at.
static inline int condReads(int cond) {
	static const uint8_t reads[8] = { F_Z, F_C, F_N, F_V, F_C | F_Z, F_N | F_V, F_ALL & ~F_C, 0 };
	return reads[cond >> 1];
}

// An MCR to the cache operations: the caches hold nothing that memory doesn't. (One of them waits for an interrupt.)
static inline bool cacheOp(int core, const struct Inst* in) {
	return jitPrivileged(core) && in->kind == I_COPROC && !in->load && (in->opcode >> 8 & 15) == 15 && (in->opcode >> 16 & 15) == 7 && (in->opcode & 0xef) != 0x80;
}

// The system's own instructions that compiled code has done without leaving: SWI, MSR, a return that restores the CPSR, and the
// domain register's reads and writes
static inline bool systemCall(int core, const struct Inst* in) {
	if (!jitPrivileged(core) || in->cond != COND_AL) {
		return false;
	}
	switch (in->kind) {
	case I_SWI:
		return true;
	case I_MSR:
		return in->op2.isImm || in->op2.rm != 15;
	case I_ALU:
		return in->rd == 15 && in->setFlags && !isTest(in->op) && !shiftsByReg(in);
	case I_COPROC:
		return (in->opcode >> 8 & 15) == 15 && (in->opcode >> 16 & 15) == 3 && (in->opcode >> 12 & 15) != 15;
	default:
		return false;
	}
}

// The flags an instruction reads, counting as reads anything that may leave the block or hand the CPU to the interpreter (the
// CPSR must then be whole): every access to memory may.
static inline int flagsRead(int core, const struct Inst* in) {
	int const cond = in->cond == COND_AL ? 0 : condReads(in->cond);
	switch (in->kind) {
	case I_ALU:
		if (!aluCompiles(in) || in->rd == 15) {
			return F_ALL;
		}
		if (in->op == ALU_ADC || in->op == ALU_SBC || in->op == ALU_RSC) {
			return F_C | cond;
		}
		return (readsCarry(&in->op2) ? F_C : 0) | cond;
	case I_MUL:
		return mulCompiles(in) ? cond : F_ALL;
	case I_MULL:
		return mullCompiles(in) ? cond : F_ALL;
	case I_SMUL:
		return smulCompiles(in) ? cond : F_ALL;
	case I_CLZ:
		return in->rd != 15 && in->rm != 15 ? cond : F_ALL;
	case I_BL1:
	case I_NOP:
		return cond;
	case I_MSR:
		return msrCompiles(in) ? cond : F_ALL;
	case I_COPROC:
		return cacheOp(core, in) ? cond : F_ALL;
	default:
		return F_ALL;
	}
}

// For each instruction, whether a flag it writes is read before being written again, from the end
// back: the ones that aren't needn't work their flags out.
static inline void liveFlags(int core, const struct Inst* insts, int count, bool* live) {
	int flags = F_ALL;
	for (int i = count - 1; i >= 0; --i) {
		const struct Inst* in = &insts[i];
		int const written = flagsWritten(in);
		live[i] = (written & flags) != 0;
		if (in->cond == COND_AL) {
			flags &= ~written;
		}
		flags |= flagsRead(core, in);
	}
}

// A block transfer's first address, counted from its base register, and where writeback leaves the
// base.
static inline int32_t transferStart(const struct Inst* in) {
	int const count = __builtin_popcount(in->list);
	return in->up ? (in->pre ? 4 : 0) : (in->pre ? -4 * count : -4 * count + 4);
}

static inline int32_t transferEnd(const struct Inst* in) {
	int const count = __builtin_popcount(in->list);
	return in->up ? 4 * count : -4 * count;
}

#endif
