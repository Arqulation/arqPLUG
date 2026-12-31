/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../jit-compile.h"
#include "a32/emit.h"

#include <stddef.h>

// The 32-bit ARM backend, laid out as arqGBA's. Register use in generated code:
//   r11  the machine (struct Plx)        r10  instructions left in the slice (m->left)
//   r9   guest NZCV in bits 31-28 (its other bits may be anything)
//   r4-r8  guest r0-r4; the others stay in the CPU's struct
//   r0-r3, r12, lr  scratch; memory routines take the address in r0 and a store's value in r1, return a load in r0, and change
//   r0-r3, r12, lr and the host's flags
//   [sp] and the two words after it: kept across memory routines
// The host's shifter and flags work as the guest's do, so data processing compiles to the same instruction, between an MSR that
// gives the host the guest's flags and an MRS that takes them back. A routine that can't do an access goes to bail, which leaves
// with its return address: jit.c finds the instruction by that, and the interpreter runs it, so nothing may have changed yet by
// then that the instruction changes

enum {
	R_FLAGS = R9,
	LEFT = R10,
	PLX_AT = R11,
	PSR_NZCV = 0xF0000000u,
	BIT_N = 31,
	BIT_Z = 30,
	BIT_C = 29,
	BIT_V = 28,
	// enter's scratch slots
	FRAME = 16,
	SLOT_ADDRESS = 0,
	SLOT_MOVED = 4,
	SLOT_VALUE = 8,
};

static const int8_t hostReg[16] = { R4, R5, R6, R7, R8, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };

_Static_assert(sizeof(struct JitEntry) == 12 && offsetof(struct JitEntry, entry) == 8, "dispatch's table layout");
_Static_assert(sizeof(struct PlxPage) == 16 && offsetof(struct PlxPage, host) == 8, "the last used pages' layout");
_Static_assert(offsetof(struct Plx, pages) < 4096, "near fields");

static uint32_t regOffset(int r) { return (uint32_t) (offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, r) + 4 * (size_t) r); }
enum { CPSR = offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, cpsr), SPSR = offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, spsr) };

// Tells the host about code that was written or changed.
static void flushCode(void* start, void* end) {
	__builtin___clear_cache((char*) start, (char*) end);
}

void backendPatchJump(uint8_t* site, const void* target) {
	uint32_t const branch = 0xea000000;
	memcpy(site, &branch, 4);
	patchBranch(site, target);
	flushCode(site, site + 4);
}

// Calls a C function anywhere in the address space.
static void callAbs(struct Emitter* e, const void* fn) {
	aMovI(e, R12, (uint32_t) (uintptr_t) fn);
	aBlx(e, R12);
}

static void ldrF(struct Emitter* e, int rt, uint32_t offset) { aLdr(e, rt, PLX_AT, (int32_t) offset); }
static void strF(struct Emitter* e, int rt, uint32_t offset) { aStr(e, rt, PLX_AT, (int32_t) offset); }

// rd = rn & value, through tmp when the constant has no encoding.
static void andImm(struct Emitter* e, int rd, int rn, uint32_t value, int tmp) {
	if (immEncode(value) >= 0) {
		aDpI(e, C_AL, D_AND, false, rd, rn, value);
	} else if (immEncode(~value) >= 0) {
		aDpI(e, C_AL, D_BIC, false, rd, rn, ~value);
	} else {
		aMovI(e, tmp, value);
		aDpR(e, C_AL, D_AND, false, rd, rn, tmp, S_LSL, 0);
	}
}

// CMP rn, #0
static void cmpZero(struct Emitter* e, int rn) {
	aDpI(e, C_AL, D_CMP, true, 0, rn, 0);
}

// Shared routines.

// The CPU's NZCV from r9; changes r0 and r12.
static void emitFlagsOut(struct Emitter* e) {
	ldrF(e, R0, CPSR);
	aDpI(e, C_AL, D_BIC, false, R0, R0, PSR_NZCV);
	aDpI(e, C_AL, D_AND, false, R12, R_FLAGS, PSR_NZCV);
	aDpR(e, C_AL, D_ORR, false, R0, R0, R12, S_LSL, 0);
	strF(e, R0, CPSR);
}

// Stores the guest registers, the instructions left and the flags; changes r0 and r12
static void emitSpill(struct Emitter* e) {
	for (int r = 0; r < 5; ++r) {
		strF(e, hostReg[r], regOffset(r));
	}
	strF(e, LEFT, offsetof(struct Plx, left));
	emitFlagsOut(e);
	aBx(e, LR);
}

// The other way; keeps r0-r3
static void emitReload(struct Emitter* e) {
	for (int r = 0; r < 5; ++r) {
		ldrF(e, hostReg[r], regOffset(r));
	}
	ldrF(e, LEFT, offsetof(struct Plx, left));
	ldrF(e, R_FLAGS, CPSR);
	aBx(e, LR);
}

// The way in from C (enter(m, entry)): saves the host's registers (ten, and the slots, keep the stack 8-byte aligned), loads
// the guest's, and jumps to the block
static void emitEnter(struct Emitter* e, const struct PlxJit* jit) {
	aPush(e, 0x5FF0);
	aDpI(e, C_AL, D_SUB, false, SP, SP, FRAME);
	aMov(e, PLX_AT, R0);
	aBl(e, jit->core[0].reload);
	aBx(e, R1);
}

// The ways back out: stores the guest registers and restores the host's. For look and rest r15 is set; bail is called
static void emitExits(struct Emitter* e, struct JitCore* jc) {
	jc->look = e->p;
	aMovI(e, R1, EXIT_LOOK);
	uint8_t* const look = aB(e, C_AL, NULL);
	jc->rest = e->p;
	aMovI(e, R1, EXIT_REST);
	uint8_t* const rest = aB(e, C_AL, NULL);
	jc->bail = e->p;
	strF(e, LR, offsetof(struct Plx, jitSite));
	aMovI(e, R1, EXIT_SITE);
	patchHere(e, look);
	patchHere(e, rest);
	aBl(e, jc->spill);
	aMov(e, R0, R1);
	aDpI(e, C_AL, D_ADD, false, SP, SP, FRAME);
	aPop(e, 0x9FF0);
}

// Goes to the block of the key in r0, or leaves with r15 at it
static void emitDispatch(struct Emitter* e, const struct JitCore* jc) {
	aUbfx(e, R2, R0, 1, JIT_TABLE_BITS);
	aMovI(e, R3, (uint32_t) (uintptr_t) jc->entries);
	aDpR(e, C_AL, D_ADD, false, R2, R2, R2, S_LSL, 1);
	aDpR(e, C_AL, D_ADD, false, R3, R3, R2, S_LSL, 2);
	aLdr(e, R12, R3, offsetof(struct JitEntry, key));
	aDpR(e, C_AL, D_CMP, true, 0, R12, R0, S_LSL, 0);
	uint8_t* const miss = aB(e, C_NE, NULL);
	aLdr(e, R12, R3, offsetof(struct JitEntry, entry));
	aBx(e, R12);
	patchHere(e, miss);
	aDpI(e, C_AL, D_AND, false, R1, R0, 1);
	aDpI(e, C_AL, D_BIC, false, R0, R0, 1);
	aDpI(e, C_AL, D_ADD, false, R0, R0, 4);
	aDpR(e, C_AL, D_SUB, false, R0, R0, R1, S_LSL, 1);
	strF(e, R0, regOffset(15));
	aB(e, C_AL, jc->look);
}

// r2 = the host's page for the address in r0, less its own, when it is one last used; returns the branch taken when not (also
// for an address that isn't a multiple of size). Changes r3 and r12
static uint8_t* findPage(struct Emitter* e, int core, int size, bool write) {
	uint32_t const table = (uint32_t) ((size_t) (jitPrivileged(core) * 2 + write) * PLX_JIT_PAGES * sizeof(struct PlxPage));
	_Static_assert(PLX_JIT_PAGES == 1 << 9, "the bits of the address that pick an entry");
	ldrF(e, R2, offsetof(struct Plx, pages));
	aUbfx(e, R12, R0, 12, 9);
	aDpR(e, C_AL, D_ADD, false, R2, R2, R12, S_LSL, 4);
	if (table) {
		aDpI(e, C_AL, D_ADD, false, R2, R2, table);
	}
	aLdr(e, R12, R2, offsetof(struct PlxPage, tag));
	aDpR(e, C_AL, D_MOV, false, R3, 0, R0, S_LSR, 12);
	aLdr(e, R2, R2, offsetof(struct PlxPage, host));
	if (size > 1) {
		aDpI(e, C_AL, D_TST, true, 0, R0, (uint32_t) size - 1);
	}
	aDpR(e, size > 1 ? C_EQ : C_AL, D_CMP, true, 0, R12, R3, S_LSL, 12);
	return aB(e, C_NE, NULL);
}

// A load or store: in a page last used, else as C does it, else by the interpreter. C keeps r4-r11
static void emitMemRoutine(struct Emitter* e, const struct JitCore* jc, int core, int kind) {
	int const size = accessSize(kind);
	bool const store = isStore(kind);
	uint8_t* const other = findPage(e, core, size, store);
	switch (kind) {
	case MEM_LOAD32:
		aMemR(e, true, false, R0, R2, R0, 0);
		break;
	case MEM_LOAD16:
		aMemHR(e, true, H_HALF, R0, R2, R0);
		break;
	case MEM_LOAD8:
		aMemR(e, true, true, R0, R2, R0, 0);
		break;
	case MEM_LOADS8:
		aMemHR(e, true, H_SBYTE, R0, R2, R0);
		break;
	case MEM_LOADS16:
		aMemHR(e, true, H_SHALF, R0, R2, R0);
		break;
	case MEM_STORE32:
		aMemR(e, false, false, R1, R2, R0, 0);
		break;
	case MEM_STORE16:
		aMemHR(e, false, H_HALF, R1, R2, R0);
		break;
	default:
		aMemR(e, false, true, R1, R2, R0, 0);
		break;
	}
	aBx(e, LR);
	patchHere(e, other);
	// (for what depends on when this is: plxJitWhen)
	strF(e, LR, offsetof(struct Plx, jitSite));
	strF(e, LEFT, offsetof(struct Plx, left));
	aPush(e, (1u << R3) | (1u << LR));
	if (store) {
		aMovI(e, R3, (uint32_t) size);
		aMov(e, R2, R1);
	} else {
		aMovI(e, R2, (uint32_t) size);
		aMovI(e, R3, isSigned(kind));
	}
	aMov(e, R1, R0);
	aMov(e, R0, PLX_AT);
	callAbs(e, (const void*) (store ? (uintptr_t) plxJitStore : (uintptr_t) plxJitLoad));
	aPop(e, (1u << R3) | (1u << LR));
	// (a load's second word says that it was done)
	cmpZero(e, store ? R0 : R1);
	aB(e, C_EQ, jc->bail);
	aBx(e, LR);
}

// r12 = the host's page for the address in r0, less its own; keeps r0
static void emitProbe(struct Emitter* e, const struct JitCore* jc, int core, bool write) {
	uint8_t* const other = findPage(e, core, 1, write);
	aMov(e, R12, R2);
	aBx(e, LR);
	patchHere(e, other);
	aPush(e, (1u << R0) | (1u << LR));
	aMov(e, R1, R0);
	aMov(e, R0, PLX_AT);
	aMovI(e, R2, write);
	callAbs(e, (const void*) (uintptr_t) plxJitProbe);
	aMov(e, R12, R0);
	aPop(e, (1u << R0) | (1u << LR));
	cmpZero(e, R12);
	aB(e, C_EQ, jc->bail);
	aBx(e, LR);
}

// An instruction of the system's: its address in r1, the block's instructions up to it in r2
static void emitSystem(struct Emitter* e, const struct JitCore* jc) {
	aPush(e, (1u << R3) | (1u << LR));
	aBl(e, jc->spill);
	aMov(e, R0, PLX_AT);
	callAbs(e, (const void*) (uintptr_t) plxJitSystem);
	aBl(e, jc->reload);
	aPop(e, (1u << R3) | (1u << LR));
	cmpZero(e, R0);
	aB(e, C_EQ, jc->bail);
	aBx(e, R0);
}

static void align16(struct Emitter* e) {
	while ((uintptr_t) e->p & 15) {
		emit32(e, 0xE320F000);
	}
}

// Starts a shared routine, named for perf after the previous one ends
static uint8_t* routine(struct Emitter* e, const char* name) {
	static uint8_t* start;
	static const char* last;
	if (last) {
		jitNameCode(start, e->p, last);
	}
	align16(e);
	last = name;
	return start = e->p;
}

bool backendInit(struct PlxJit* jit) {
	struct Emitter emitter = { .start = jit->code, .p = jit->code, .end = jit->codeEnd };
	struct Emitter* const e = &emitter;
	static const char* const memNames[MEM_KINDS] = { "load32", "load16", "load8", "loads8", "loads16", "store32", "store16", "store8" };
	for (int core = 0; core < JIT_CORES; ++core) {
		struct JitCore* const jc = &jit->core[core];
		jc->spill = routine(e, "spill");
		emitSpill(e);
		jc->reload = routine(e, "reload");
		emitReload(e);
		jc->flagsOut = routine(e, "flagsOut");
		emitFlagsOut(e);
		aBx(e, LR);
		routine(e, "exits");
		emitExits(e, jc);
		jc->dispatch = routine(e, "dispatch");
		emitDispatch(e, jc);
		for (int kind = 0; kind < MEM_KINDS; ++kind) {
			jc->mem[kind] = routine(e, memNames[kind]);
			emitMemRoutine(e, jc, core, kind);
		}
		for (int write = 0; write < 2; ++write) {
			jc->probe[write] = routine(e, "probe");
			emitProbe(e, jc, core, write);
		}
		jc->system = routine(e, "system");
		emitSystem(e, jc);
	}
	uint8_t* const enter = routine(e, "enter");
	emitEnter(e, jit);
	routine(e, NULL);
	if (e->p > e->end) {
		return false;
	}
	flushCode(jit->code, e->p);
	jit->enter = (uint32_t (*)(struct Plx*, const uint8_t*)) (void*) enter;
	jit->codeStart = e->p;
	return true;
}

// Compiling a block.

enum { MAX_STUBS = 4 * MAX_INSTS + 8 };

struct Compiler {
	struct Emitter e;
	struct PlxJit* jit;
	struct JitCore* jc;
	int core;
	struct Block* block;
	// Instructions not yet taken off those left, the one being compiled with them
	int pending;
	// Whether each instruction's flags are read before being written again
	bool live[MAX_INSTS];
	bool flagsLive;
	// Whether the host's NZCV are the guest's (as r9's always are) here, so conditions and the operations that read C or keep V
	// use them without an MSR
	bool hostOk;
	bool thumb;
	// Where a reading loop goes round again
	uint8_t* loop;
	// Branches to cold code: to set r15 and go on to a shared routine, or, without one, to bail for the instruction at r15
	struct Stub {
		uint8_t* site;
		uint32_t r15;
		uint8_t* to;
		int before;
	} stubs[MAX_STUBS];
	int stubCount;
	struct JitLink* links;
	int* linkCount;
};

static void addStub(struct Compiler* c, uint8_t* site, uint32_t r15, uint8_t* to, int before) {
	if (c->stubCount < MAX_STUBS) {
		c->stubs[c->stubCount++] = (struct Stub) { site, r15, to, before };
	} else {
		// Can't happen at MAX_INSTS instructions; the block is thrown away if it does
		c->e.p = c->e.end + 4;
	}
}

static void flush(struct Compiler* c) {
	if (c->pending) {
		aAddI(&c->e, LEFT, LEFT, -c->pending, R12);
		c->pending = 0;
	}
}

// Calls a routine that may bail
static void callMem(struct Compiler* c, const struct Inst* in, const uint8_t* to) {
	aBl(&c->e, to);
	jitAddSite(c->jit, c->e.p, in->address, (unsigned) c->pending - 1);
}

// The host register holding a guest register: its own, or scratch with it loaded; r15 is put in
// scratch, as it reads in the instruction.
static int guest(struct Compiler* c, int r, int scratch, const struct Inst* in) {
	if (r == 15) {
		aMovI(&c->e, scratch, pcRead(in));
		return scratch;
	}
	if (hostReg[r] >= 0) {
		return hostReg[r];
	}
	ldrF(&c->e, scratch, regOffset(r));
	return scratch;
}

static void storeGuest(struct Compiler* c, int r, int src) {
	if (r != 15 && hostReg[r] >= 0) {
		aMov(&c->e, hostReg[r], src);
	} else {
		strF(&c->e, src, regOffset(r));
	}
}

// Changes r12 for a guest register kept in the CPU.
static void storeGuestImm(struct Compiler* c, int r, uint32_t value) {
	if (hostReg[r] >= 0) {
		aMovI(&c->e, hostReg[r], value);
	} else {
		aMovI(&c->e, R12, value);
		strF(&c->e, R12, regOffset(r));
	}
}

// The host's flags from r9.
static void hostFlags(struct Compiler* c) {
	if (!c->hostOk) {
		aMsr(&c->e, R_FLAGS);
		c->hostOk = true;
	}
}

// Ends a conditional instruction: where it was skipped, the host's flags are as they were at the
// skip (skipOk).
static void skipHere(struct Compiler* c, uint8_t* skip, bool skipOk) {
	if (skip) {
		patchHere(&c->e, skip);
		c->hostOk = c->hostOk && skipOk;
	}
}

// Skips the instruction when its condition fails: returns the branch to patch, or NULL.
static uint8_t* condSkip(struct Compiler* c, int cond) {
	struct Emitter* e = &c->e;
	if (cond == COND_AL) {
		return NULL;
	}
	if (cond == 0xF) {
		return aB(e, C_AL, NULL);
	}
	if (c->hostOk) {
		return aB(e, cond ^ 1, NULL);
	}
	if (cond < 8) {
		static const int bit[4] = { BIT_Z, BIT_C, BIT_N, BIT_V };
		aDpI(e, C_AL, D_TST, true, 0, R_FLAGS, 1u << bit[cond >> 1]);
		return aB(e, (cond & 1) ? C_NE : C_EQ, NULL);
	}
	hostFlags(c);
	return aB(e, cond ^ 1, NULL);
}

// The second operand of a data-processing instruction, in host form: a constant (with the rotation
// the guest's carry needs, where it has one), or a register shifted by a constant or by a register.
enum { OP_IMM, OP_SHIFT_IMM, OP_SHIFT_REG };

struct Operand2 {
	int kind;
	int32_t enc;
	uint32_t imm;
	int rm;
	int type;
	int amount;
	int rs;
};

// A register not held in a host register is loaded into r1, and a shift register into r2.
static struct Operand2 shifter(struct Compiler* c, const struct Inst* in) {
	const struct Operand* op = &in->op2;
	struct Operand2 out = { .kind = OP_SHIFT_IMM, .enc = -1, .type = S_LSL };
	if (op->isImm) {
		out.kind = OP_IMM;
		out.imm = op->imm;
		if (op->immRotated && !in->thumb && in->kind == I_ALU) {
			out.enc = (int32_t) (in->opcode & 0xFFF);
		}
		return out;
	}
	out.rm = guest(c, op->rm, R1, in);
	out.type = op->type;
	if (op->byReg) {
		out.kind = OP_SHIFT_REG;
		out.rs = guest(c, op->rs, R2, in);
		return out;
	}
	// The amount is as encoded: LSR and ASR by 0 are by 32, and ROR by 0 is RRX.
	out.amount = (int) op->amount;
	return out;
}

// rd = rn op operand, as a host instruction, setting the flags if s. A constant that doesn't
// encode, or whose encoding would set C where the guest's doesn't, goes through r3.
static void emitDp(struct Compiler* c, int op, bool s, int rd, int rn, const struct Operand2* o) {
	struct Emitter* e = &c->e;
	switch (o->kind) {
	case OP_IMM: {
		int32_t enc = o->enc;
		if (enc < 0 && (!s || !isLogical(op) || o->imm < 256)) {
			enc = immEncode(o->imm);
		}
		if (enc >= 0) {
			aDpEnc(e, C_AL, op, s, rd, rn, (uint32_t) enc);
		} else if (!s && (op == D_ADD || op == D_SUB) && immEncode(-o->imm) >= 0) {
			aDpI(e, C_AL, op == D_ADD ? D_SUB : D_ADD, false, rd, rn, -o->imm);
		} else {
			aMovI(e, R3, o->imm);
			aDpR(e, C_AL, op, s, rd, rn, R3, S_LSL, 0);
		}
		break;
	}
	case OP_SHIFT_IMM:
		aDpR(e, C_AL, op, s, rd, rn, o->rm, o->type, o->amount);
		break;
	default:
		aDpRR(e, C_AL, op, s, rd, rn, o->rm, o->type, o->rs);
		break;
	}
}

// A jump to the address in r0, in the instruction set the code is in
static void jumpR0(struct Compiler* c) {
	struct Emitter* const e = &c->e;
	aDpI(e, C_AL, c->thumb ? D_ORR : D_BIC, false, R0, R0, 1);
	flush(c);
	aB(e, C_AL, c->jc->dispatch);
}

// A jump to the address in r0, in the instruction set its bit 0 says
static void interworkR0(struct Compiler* c) {
	struct Emitter* const e = &c->e;
	ldrF(e, R12, CPSR);
	aBfi(e, R12, R0, 5, 1);
	strF(e, R12, CPSR);
	flush(c);
	aB(e, C_AL, c->jc->dispatch);
}

static void emitAlu(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	int const op = in->op;
	bool const logical = isLogical(op);
	bool const pack = in->setFlags && c->flagsLive;
	if (in->rd == 15) {
		flush(c);
	}
	uint8_t* skip = condSkip(c, in->cond);
	bool const skipOk = c->hostOk;
	if (isTest(op) && !pack) {
		// Nothing it writes is read.
		skipHere(c, skip, skipOk);
		return;
	}
	bool const withCarry = op == ALU_ADC || op == ALU_SBC || op == ALU_RSC;
	const struct Operand* o2 = &in->op2;
	bool const rrx = !o2->isImm && !o2->byReg && o2->type == SHIFT_ROR && !o2->amount;
	// The host's C (and V, which a logical operation keeps) where the operation reads or keeps them.
	if (withCarry || rrx || (pack && logical)) {
		hostFlags(c);
	}
	struct Operand2 m = shifter(c, in);
	int const n = op == ALU_MOV || op == ALU_MVN ? 0 : guest(c, in->rn, R0, in);
	int d = in->rd == 15 || hostReg[in->rd] < 0 ? R0 : hostReg[in->rd];
	if (isTest(op)) {
		d = 0;
	}
	emitDp(c, op, pack || isTest(op), d, n, &m);
	if (pack) {
		aMrs(e, R_FLAGS);
		c->hostOk = true;
	}
	if (!isTest(op)) {
		if (in->rd == 15) {
			jumpR0(c);
			// Only the skip comes past it.
			c->hostOk = true;
		} else if (hostReg[in->rd] < 0) {
			storeGuest(c, in->rd, R0);
		}
	}
	skipHere(c, skip, skipOk);
}

// Leaves an instruction to the interpreter; true when what follows in the block is never come to
static bool emitInterpret(struct Compiler* c, const struct Inst* in) {
	if (systemCall(c->core, in)) {
		aMovI(&c->e, R1, in->address);
		aMovI(&c->e, R2, (uint32_t) c->pending);
		callMem(c, in, c->jc->system);
		return true;
	}
	uint8_t* const skip = condSkip(c, in->cond);
	callMem(c, in, c->jc->bail);
	if (skip) {
		patchHere(&c->e, skip);
	}
	return !skip;
}

// r0 = a load or store's address, r2 = its base moved by the offset.
static void memAddress(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	int n;
	if (in->rn == 15) {
		aMovI(e, R2, in->thumb ? pcRead(in) & ~3u : pcRead(in));
		n = R2;
	} else {
		n = guest(c, in->rn, R2, in);
	}
	if (!in->pre) {
		aMov(e, R0, n);
	}
	const struct Operand* op = &in->op2;
	if (op->isImm) {
		aAddI(e, R2, n, in->up ? (int32_t) op->imm : -(int32_t) op->imm, R12);
	} else {
		if (op->type == SHIFT_ROR && !op->amount) {
			hostFlags(c);
		}
		// As encoded: LSR and ASR by 0 are by 32, and ROR by 0 is RRX, on the host as on the guest.
		int const m = guest(c, op->rm, R1, in);
		aDpR(e, C_AL, in->up ? D_ADD : D_SUB, false, R2, n, m, op->type, (int) op->amount);
	}
	if (in->pre) {
		aMov(e, R0, R2);
	}
}

// LDRD and STRD: two words from the address with its low bits clear, registers changed after both
static void emitMemDouble(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	memAddress(c, in);
	aDpI(e, C_AL, D_BIC, false, R0, R0, 3);
	aStr(e, R0, SP, SLOT_ADDRESS);
	aStr(e, R2, SP, SLOT_MOVED);
	int const kind = in->load ? MEM_LOAD32 : MEM_STORE32;
	if (!in->load) {
		aMov(e, R1, guest(c, in->rd, R1, in));
	}
	callMem(c, in, c->jc->mem[kind]);
	aStr(e, R0, SP, SLOT_VALUE);
	aLdr(e, R0, SP, SLOT_ADDRESS);
	aDpI(e, C_AL, D_ADD, false, R0, R0, 4);
	if (!in->load) {
		aMov(e, R1, guest(c, in->rd + 1, R1, in));
	}
	callMem(c, in, c->jc->mem[kind]);
	if (in->writeback) {
		aLdr(e, R2, SP, SLOT_MOVED);
		storeGuest(c, in->rn, R2);
	}
	if (in->load) {
		aLdr(e, R2, SP, SLOT_VALUE);
		storeGuest(c, in->rd, R2);
		storeGuest(c, in->rd + 1, R0);
	}
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMem(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	if (in->size == 8) {
		emitMemDouble(c, in);
		return;
	}
	uint32_t const literal = (in->thumb ? pcRead(in) & ~3u : pcRead(in)) + (in->up ? in->op2.imm : -in->op2.imm);
	if (in->load && in->rn == 15 && in->rd != 15 && in->op2.isImm && in->pre && !in->writeback && in->size == 4 && !(literal & 3) && c->block->page == PAGE_FIXED && !((literal ^ in->address) >> 12)) {
		// A constant beside the code, in the ROM
		uint32_t value;
		memcpy(&value, c->block->host + (literal & 0xfff), 4);
		uint8_t* const skip = condSkip(c, in->cond);
		storeGuestImm(c, in->rd, value);
		if (skip) {
			patchHere(e, skip);
		}
		return;
	}
	bool const jumps = in->load && in->rd == 15;
	uint8_t* const skip = condSkip(c, in->cond);
	memAddress(c, in);
	if (!in->load) {
		if (in->rd == 15) {
			aMovI(e, R1, pcRead(in) + 4);
		} else {
			aMov(e, R1, guest(c, in->rd, R1, in));
		}
	}
	if (in->writeback) {
		aStr(e, R2, SP, SLOT_MOVED);
	}
	callMem(c, in, c->jc->mem[memKind(in)]);
	if (in->writeback) {
		aLdr(e, R2, SP, SLOT_MOVED);
		storeGuest(c, in->rn, R2);
	}
	if (jumps) {
		int const pending = c->pending;
		interworkR0(c);
		c->pending = pending;
	} else if (in->load) {
		storeGuest(c, in->rd, R0);
	}
	if (skip) {
		patchHere(e, skip);
	}
}

// LDM and STM, in the host's memory; one that isn't all in a page last used is the interpreter's
static void emitMultiple(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	int const count = __builtin_popcount(in->list);
	aAddI(e, R3, guest(c, in->rn, R3, in), transferStart(in), R12);
	if (in->writeback) {
		aStr(e, R3, SP, SLOT_MOVED);
	}
	aDpI(e, C_AL, D_BIC, false, R0, R3, 3);
	if (count > 1) {
		aAddI(e, R1, R0, 4 * (count - 1), R12);
		aDpR(e, C_AL, D_EOR, false, R1, R1, R0, S_LSL, 0);
		aDpR(e, C_AL, D_MOV, true, R1, 0, R1, S_LSR, 12);
		addStub(c, aB(e, C_NE, NULL), in->address, NULL, c->pending - 1);
	}
	callMem(c, in, c->jc->probe[!in->load]);
	aDpR(e, C_AL, D_ADD, false, R12, R12, R0, S_LSL, 0);
	int words = 0;
	for (int i = 0; i < 16; ++i) {
		if (!(in->list & (1u << i))) {
			continue;
		}
		int32_t const at = 4 * words++;
		int const held = i == 15 || hostReg[i] < 0 ? R0 : hostReg[i];
		if (in->load) {
			aLdr(e, held, R12, at);
			if (held == R0) {
				strF(e, R0, regOffset(i));
			}
		} else {
			if (i == 15) {
				aMovI(e, R0, pcRead(in) + (in->thumb ? 2 : 4));
			} else if (held == R0) {
				ldrF(e, R0, regOffset(i));
			}
			aStr(e, held, R12, at);
		}
	}
	if (in->writeback) {
		aLdr(e, R3, SP, SLOT_MOVED);
		aAddI(e, R3, R3, transferEnd(in) - transferStart(in), R12);
		storeGuest(c, in->rn, R3);
	}
	if (in->load && (in->list & 0x8000)) {
		int const pending = c->pending;
		ldrF(e, R0, regOffset(15));
		interworkR0(c);
		c->pending = pending;
	}
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMul(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	bool const pack = in->setFlags && c->flagsLive;
	uint8_t* skip = condSkip(c, in->cond);
	bool const skipOk = c->hostOk;
	// Thumb's MUL multiplies by the destination's old value; ARM's by Rs.
	int const a = guest(c, in->thumb ? in->rs : in->rm, R1, in);
	int const b = guest(c, in->thumb ? in->rd : in->rs, R2, in);
	int const d = hostReg[in->rd] >= 0 ? hostReg[in->rd] : R0;
	if (pack) {
		// MULS sets N and Z, and keeps C and V, as the ARM9's does.
		hostFlags(c);
	}
	if (in->accumulate) {
		aMla(e, pack, d, a, b, guest(c, in->rn, R3, in));
	} else {
		aMul(e, pack, d, a, b);
	}
	if (pack) {
		aMrs(e, R_FLAGS);
		c->hostOk = true;
	}
	if (hostReg[in->rd] < 0) {
		storeGuest(c, in->rd, R0);
	}
	skipHere(c, skip, skipOk);
}

static void emitMull(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	bool const pack = in->setFlags && c->flagsLive;
	uint8_t* skip = condSkip(c, in->cond);
	bool const skipOk = c->hostOk;
	int const m = guest(c, in->rm, R1, in);
	int const s = guest(c, in->rs, R2, in);
	if (in->accumulate) {
		aMov(e, R0, guest(c, in->rd, R0, in));
		aMov(e, R3, guest(c, in->rdHi, R3, in));
	}
	if (pack) {
		hostFlags(c);
	}
	uint32_t const op = in->accumulate ? (in->signedMul ? M_SMLAL : M_UMLAL) : (in->signedMul ? M_SMULL : M_UMULL);
	aMull(e, op, pack, R0, R3, m, s);
	if (pack) {
		aMrs(e, R_FLAGS);
		c->hostOk = true;
	}
	storeGuest(c, in->rd, R0);
	storeGuest(c, in->rdHi, R3);
	skipHere(c, skip, skipOk);
}

static void emitClz(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	bool const skipOk = c->hostOk;
	int const d = hostReg[in->rd] >= 0 ? hostReg[in->rd] : R0;
	aClz(e, d, guest(c, in->rm, R1, in));
	if (hostReg[in->rd] < 0) {
		storeGuest(c, in->rd, R0);
	}
	skipHere(c, skip, skipOk);
}

static void emitMrs(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	emitFlagsOut(e);
	ldrF(e, R0, in->spsr ? SPSR : CPSR);
	storeGuest(c, in->rd, R0);
	if (skip) {
		patchHere(e, skip);
	}
}

// The ARM9's halfword multiplies, as the host's own (ARMv5TE's encodings are ARMv7's); the
// accumulating SMLAxy and SMLAWy as the plain multiply and an ADDS, whose overflow sets Q.
static void emitSmul(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	int const m = guest(c, in->rm, R1, in);
	int const s = guest(c, in->rs, R2, in);
	if (in->op == 0xA) {
		// SMLALxy: RdHi is in the Rd field, RdLo in the accumulator's.
		aMov(e, R0, guest(c, in->rn, R0, in));
		aMov(e, R3, guest(c, in->rd, R3, in));
		emit32(e, cond(C_AL) | 0x01400080 | (in->opcode & 0x60) | (uint32_t) R3 << 16 | (uint32_t) R0 << 12 | (uint32_t) s << 8 | (uint32_t) m);
		storeGuest(c, in->rn, R0);
		storeGuest(c, in->rd, R3);
	} else {
		bool const accumulate = in->op == 0x8 || (in->op == 0x9 && !(in->opcode & 0x20));
		int const d = hostReg[in->rd] >= 0 ? hostReg[in->rd] : R0;
		// SMULWy (bit 6 the half of Rs) or SMULxy.
		uint32_t const op = in->op == 0x9 ? 0x012000A0 | (in->opcode & 0x40) : 0x01600080 | (in->opcode & 0x60);
		emit32(e, cond(C_AL) | op | (uint32_t) (accumulate ? R0 : d) << 16 | (uint32_t) s << 8 | (uint32_t) m);
		if (accumulate) {
			aDpR(e, C_AL, D_ADD, true, d, R0, guest(c, in->rn, R3, in), S_LSL, 0);
			aMem(e, C_VS, true, false, R12, PLX_AT, (int32_t) CPSR);
			aDpI(e, C_VS, D_ORR, false, R12, R12, 1u << 27);
			aMem(e, C_VS, false, false, R12, PLX_AT, (int32_t) CPSR);
		}
		if (hostReg[in->rd] < 0) {
			storeGuest(c, in->rd, R0);
		}
	}
	if (skip) {
		patchHere(e, skip);
	}
}

// MSR to the CPSR's flags alone.
static void emitMsrFlags(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	uint32_t const mask = in->fieldMask & 0xF8000000;
	aBl(e, c->jc->flagsOut);
	if (in->op2.isImm) {
		aMovI(e, R1, in->op2.imm & mask);
	} else {
		andImm(e, R1, guest(c, in->op2.rm, R1, in), mask, R12);
	}
	ldrF(e, R0, CPSR);
	andImm(e, R0, R0, ~mask, R12);
	aDpR(e, C_AL, D_ORR, false, R0, R0, R1, S_LSL, 0);
	strF(e, R0, CPSR);
	aMov(e, R_FLAGS, R0);
	if (skip) {
		patchHere(e, skip);
	}
}

// SWP
static void emitSwap(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	aMov(e, R0, guest(c, in->rn, R0, in));
	callMem(c, in, c->jc->mem[in->size == 4 ? MEM_LOAD32 : MEM_LOAD8]);
	aStr(e, R0, SP, SLOT_VALUE);
	aMov(e, R0, guest(c, in->rn, R0, in));
	aMov(e, R1, guest(c, in->rm, R1, in));
	callMem(c, in, c->jc->mem[in->size == 4 ? MEM_STORE32 : MEM_STORE8]);
	aLdr(e, R0, SP, SLOT_VALUE);
	storeGuest(c, in->rd, R0);
	if (skip) {
		patchHere(e, skip);
	}
}

// BX and BLX to a register.
static void emitBx(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	struct Inst from = *in;
	from.address &= in->thumb ? ~3u : ~0u;   // (as decodedAt has it: BX PC goes to a whole word)
	flush(c);
	uint8_t* skip = condSkip(c, in->cond);
	aMov(e, R0, guest(c, in->rm, R0, &from));
	if (in->link) {
		storeGuestImm(c, 14, in->thumb ? (in->address + 2) | 1 : in->address + 4);
	}
	interworkR0(c);
	if (skip) {
		patchHere(e, skip);
	}
}

// Goes on to the block at target
static void goOn(struct Compiler* c, uint32_t target, bool thumb) {
	struct Emitter* const e = &c->e;
	flush(c);
	uint8_t* const site = aB(e, C_AL, NULL);
	addStub(c, site, (target & ~1u) + (thumb ? 2 : 4), c->jc->look, 0);
	if (*c->linkCount < MAX_LINKS) {
		c->links[(*c->linkCount)++] = (struct JitLink) { .key = (target & ~1u) | thumb, .site = site };
	}
}

// A reading loop's branch back: when the registers it writes and the flags are as the last pass left them, all the passes
// that fit are taken as run; otherwise they are kept for the next pass
static void emitIdleLoop(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	struct JitIdle* idle = &c->block->idle;
	int32_t const regs = (int32_t) offsetof(struct JitIdle, regs);
	aMovI(e, R3, (uint32_t) (uintptr_t) idle);
	aLdrb(e, R12, R3, (int32_t) offsetof(struct JitIdle, valid));
	uint8_t* keeps[18];
	int keepCount = 0;
	cmpZero(e, R12);
	keeps[keepCount++] = aB(e, C_EQ, NULL);
	for (int r = 0; r < 15; ++r) {
		if (idle->written >> r & 1) {
			aLdr(e, R12, R3, regs + 4 * r);
			aDpR(e, C_AL, D_CMP, true, 0, guest(c, r, R1, in), R12, S_LSL, 0);
			keeps[keepCount++] = aB(e, C_NE, NULL);
		}
	}
	if (idle->written >> 16 & 1) {
		aLdr(e, R12, R3, regs + 64);
		aDpI(e, C_AL, D_AND, false, R1, R_FLAGS, PSR_NZCV);
		aDpR(e, C_AL, D_CMP, true, 0, R1, R12, S_LSL, 0);
		keeps[keepCount++] = aB(e, C_NE, NULL);
	}
	// All the passes that fit are taken as run: what is left of them after division, which not every host has
	int shift = 0;
	while (c->block->count << (shift + 1) < 4096) {
		++shift;
	}
	for (; shift >= 0; --shift) {
		aDpI(e, C_AL, D_CMP, true, 0, LEFT, (uint32_t) c->block->count << shift);
		aDpI(e, C_GE, D_SUB, false, LEFT, LEFT, (uint32_t) c->block->count << shift);
	}
	aB(e, C_AL, c->loop);
	for (int i = 0; i < keepCount; ++i) {
		patchHere(e, keeps[i]);
	}
	for (int r = 0; r < 15; ++r) {
		if (idle->written >> r & 1) {
			aStr(e, guest(c, r, R1, in), R3, regs + 4 * r);
		}
	}
	aDpI(e, C_AL, D_AND, false, R1, R_FLAGS, PSR_NZCV);
	aStr(e, R1, R3, regs + 64);
	aMovI(e, R12, 1);
	aStrb(e, R12, R3, (int32_t) offsetof(struct JitIdle, valid));
	aB(e, C_AL, c->loop);
}

static void emitBranch(struct Compiler* c, const struct Inst* in, const struct Inst* bl1) {
	struct Emitter* e = &c->e;
	flush(c);
	uint8_t* skip = condSkip(c, in->cond);
	if (in->kind == I_B) {
		if (in->link) {
			storeGuestImm(c, 14, in->address + 4);
		}
		if (c->block->isIdle && !in->link && (in->target & ~1u) == (c->block->key & ~1u)) {
			emitIdleLoop(c, in);
		} else {
			goOn(c, in->target, in->thumb);
		}
	} else if (in->kind == I_BLX) {
		storeGuestImm(c, 14, in->address + 4);
		ldrF(e, R12, CPSR);
		aDpI(e, C_AL, D_ORR, false, R12, R12, PSR_T);
		strF(e, R12, CPSR);
		goOn(c, in->target, true);
	} else if (in->kind == I_BLX2) {
		// Thumb's BLX, second half, to ARM.
		if (!bl1) {
			aAddI(e, R0, guest(c, 14, R0, in), (int32_t) in->target, R12);
			aDpI(e, C_AL, D_BIC, false, R0, R0, 3);
		}
		storeGuestImm(c, 14, (in->address + 2) | 1);
		ldrF(e, R12, CPSR);
		aDpI(e, C_AL, D_BIC, false, R12, R12, PSR_T);
		strF(e, R12, CPSR);
		if (bl1) {
			goOn(c, (bl1->target + in->target) & ~3u, false);
		} else {
			aB(e, C_AL, c->jc->dispatch);
		}
	} else if (bl1) {
		// Thumb's BL, second half: the target is known when the first half came just before.
		storeGuestImm(c, 14, (in->address + 2) | 1);
		goOn(c, bl1->target + in->target, true);
	} else {
		aAddI(e, R0, guest(c, 14, R0, in), (int32_t) in->target, R12);
		storeGuestImm(c, 14, (in->address + 2) | 1);
		jumpR0(c);
	}
	if (skip) {
		patchHere(e, skip);
		goOn(c, in->address + (in->thumb ? 2 : 4), in->thumb);
	}
}

bool backendCompile(struct PlxJit* jit, int core, struct Block* block, const struct Inst* insts, struct JitLink* links, int* linkCount) {
	struct Compiler compiler = { .jit = jit, .jc = &jit->core[core], .core = core, .block = block, .links = links, .linkCount = linkCount, .thumb = block->key & 1 };
	struct Compiler* const c = &compiler;
	struct Emitter* const e = &c->e;
	int const count = block->count;
	uint32_t const siteCount = jit->siteCount;
	uint32_t const r15 = (block->key & ~1u) + (c->thumb ? 2 : 4);
	e->start = jit->codeNext;
	e->p = jit->codeNext;
	e->end = jit->codeNext + BLOCK_ROOM;
	*linkCount = 0;
	block->entry = e->p;
	if (block->isIdle) {
		aMovI(e, R12, (uint32_t) (uintptr_t) &block->idle.valid);
		aMovI(e, R0, 0);
		aStrb(e, R0, R12, 0);
	}
	// All of it runs, or, with fewer instructions left, none. (This first instruction is what a branch to leave replaces)
	c->loop = block->guard = e->p;
	aDpI(e, C_AL, D_CMP, true, 0, LEFT, (uint32_t) count);
	addStub(c, aB(e, C_LT, NULL), r15, c->jc->rest, 0);
	liveFlags(core, insts, count, c->live);
	bool ended = false;
	const struct Inst* bl1 = NULL;
	for (int i = 0; i < count && !ended; ++i) {
		const struct Inst* const in = &insts[i];
		++c->pending;
		c->flagsLive = c->live[i];
		const struct Inst* const before = bl1;
		bl1 = NULL;
		bool compiled = true;
		// Whether the instruction's code keeps hostOk right; any other leaves the host's flags changed
		bool keeps = false;
		switch (in->kind) {
		case I_ALU:
			if ((compiled = aluCompiles(in))) {
				emitAlu(c, in);
				keeps = true;
			}
			break;
		case I_MEM:
			if ((compiled = memCompiles(in))) {
				emitMem(c, in);
			}
			break;
		case I_B:
		case I_BL2:
		case I_BLX:
		case I_BLX2:
			emitBranch(c, in, before && before->cond == COND_AL ? before : NULL);
			ended = true;
			break;
		case I_BLOCK:
			if ((compiled = blockCompiles(in))) {
				emitMultiple(c, in);
			}
			break;
		case I_BX:
			emitBx(c, in);
			break;
		case I_MUL:
			if ((compiled = mulCompiles(in))) {
				emitMul(c, in);
				keeps = true;
			}
			break;
		case I_MULL:
			if ((compiled = mullCompiles(in))) {
				emitMull(c, in);
				keeps = true;
			}
			break;
		case I_SMUL:
			if ((compiled = smulCompiles(in))) {
				emitSmul(c, in);
			}
			break;
		case I_CLZ:
			if ((compiled = in->rd != 15 && in->rm != 15)) {
				emitClz(c, in);
				keeps = true;
			}
			break;
		case I_MRS:
			if ((compiled = in->rd != 15)) {
				emitMrs(c, in);
			}
			break;
		case I_COPROC:
			// (nothing to do for the caches)
			compiled = keeps = cacheOp(core, in);
			break;
		case I_MSR:
			if ((compiled = msrCompiles(in))) {
				emitMsrFlags(c, in);
			}
			break;
		case I_SWP:
			if ((compiled = in->rd != 15 && in->rn != 15 && in->rm != 15)) {
				emitSwap(c, in);
			}
			break;
		case I_NOP:
			keeps = true;
			break;
		case I_BL1: {
			uint8_t* const skip = condSkip(c, in->cond);
			bool const skipOk = c->hostOk;
			storeGuestImm(c, 14, in->target);
			skipHere(c, skip, skipOk);
			bl1 = in;
			keeps = true;
			break;
		}
		default:
			compiled = false;
			break;
		}
		if (!compiled) {
			ended = emitInterpret(c, in);
		}
		if (!keeps) {
			c->hostOk = false;
		}
	}
	if (!ended) {
		goOn(c, insts[count - 1].address + (c->thumb ? 2 : 4), c->thumb);
	}
	// Cold code: the stubs, one for each r15 and routine
	for (int i = 0; i < c->stubCount; ++i) {
		struct Stub* const s = &c->stubs[i];
		uint8_t* const site = s->site;
		int j = 0;
		while (j < i && (c->stubs[j].r15 != s->r15 || c->stubs[j].to != s->to)) {
			++j;
		}
		if (j < i) {
			s->site = c->stubs[j].site;
		} else {
			s->site = e->p;
			if (s->to) {
				aMovI(e, R12, s->r15);
				strF(e, R12, regOffset(15));
				aB(e, C_AL, s->to);
			} else {
				aBl(e, c->jc->bail);
				jitAddSite(jit, e->p, s->r15, (unsigned) s->before);
			}
		}
		if (e->p <= e->end) {
			patchBranch(site, s->site);
		}
	}
	block->leave = e->p;
	aMovI(e, R12, r15);
	strF(e, R12, regOffset(15));
	aB(e, C_AL, c->jc->look);
	if (e->p > e->end) {
		jit->siteCount = siteCount;
		return false;
	}
	flushCode(e->start, e->p);
	jit->codeNext = (uint8_t*) (((uintptr_t) e->p + 15) & ~(uintptr_t) 15);
	return true;
}
