/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../jit-compile.h"
#include "a64/emit.h"
#include "codemem.h"

#include <stddef.h>
#include <string.h>

// Register use in generated code:
//   x19  the machine (struct Plx)      w20  instructions left in the slice (m->left)
//   w21  guest NZCV in bits 31-28, as in the CPSR, the other bits clear
//   w22-w29  guest r0-r7               w9-w15  guest r8-r14
//   x7   the pages last used (m->pages), for this block's mode
//   w0-w6, w8, w16, w17  scratch; memory routines take the address in w0 and a store's value in w1, return a load in w0, and
//   change only w0, w1, w8, w16, w17, x30 and the host's flags
// r15 stays in the CPU's struct. Blocks run on enter's frame and reach the shared routines with BL and B. A routine that
// can't do an access goes to bail, which leaves with its return address: jit.c finds the instruction by that, and the
// interpreter runs it, so nothing may have changed yet by then that the instruction changes

static const int8_t hostReg[15] = { 22, 23, 24, 25, 26, 27, 28, 29, 9, 10, 11, 12, 13, 14, 15 };

enum {
	PLX_AT = 19,
	LEFT = 20,
	FLAGS = 21,
	PAGES = 7,
	LR = 30,
	PSR_NZCV = 0xf0000000u,
	BIT_N = 31,
	BIT_Z = 30,
	BIT_C = 29,
	BIT_V = 28,
};

enum { CPSR = offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, cpsr), SPSR = offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, spsr) };

static uint32_t regOffset(int r) { return (uint32_t) (offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, r) + 4 * (size_t) r); }

// Tells the host about code that was written or changed.
static void flushCode(void* start, void* end) {
	codeMemFlush((char*) start, (char*) end);
}

void backendPatchJump(uint8_t* site, const void* target) {
	uint32_t const jump = 0x14000000;
	memcpy(site, &jump, 4);
	patchBranch(site, target);
	flushCode(site, site + 4);
}

// rd = rn & value, through tmp when the constant has no encoding.
static void andImm(struct Emitter* e, int rd, int rn, uint32_t value, int tmp) {
	if (!aLogicImm(e, A_AND_IMM, rd, rn, value)) {
		aMovImm(e, tmp, value);
		aDp(e, A_AND, rd, rn, tmp, S_LSL, 0);
	}
}

// CBZ on 64 bits.
static uint8_t* cbzX(struct Emitter* e, int rt, const void* target) {
	uint8_t* site = emitSite(e, 0xB4000000 | rt);
	if (target && site + 4 <= e->end) {
		patchBranch(site, target);
	}
	return site;
}

// LDR xt, literal: a 64-bit constant the routines keep before themselves.
static void ldrLiteral(struct Emitter* e, int rt, const uint64_t* literal) {
	int64_t offset = ((const uint8_t*) literal - e->p) / 4;
	emit32(e, 0x58000000 | ((uint32_t) offset & 0x7FFFF) << 5 | rt);
}

// Shared routines.

// The constants a core's routines load
enum { LIT_ENTRIES, LIT_LOAD, LIT_STORE, LIT_PROBE, LIT_SYSTEM, LITERALS };

static const uint64_t* emitLiterals(struct Emitter* e, const struct JitCore* jc) {
	while ((uintptr_t) e->p & 7) {
		emit32(e, 0xd503201f);
	}
	const uint64_t* const at = (const uint64_t*) (void*) e->p;
	uint64_t const values[LITERALS] = { (uint64_t) (uintptr_t) jc->entries, (uint64_t) (uintptr_t) plxJitLoad, (uint64_t) (uintptr_t) plxJitStore, (uint64_t) (uintptr_t) plxJitProbe,
		(uint64_t) (uintptr_t) plxJitSystem };
	for (int i = 0; i < LITERALS; ++i) {
		emit32(e, (uint32_t) values[i]);
		emit32(e, (uint32_t) (values[i] >> 32));
	}
	return at;
}

// The CPU's NZCV from FLAGS; changes w16 and w17
static void emitFlagsOut(struct Emitter* e) {
	aLdr(e, 17, PLX_AT, CPSR);
	andImm(e, 17, 17, ~PSR_NZCV, 16);
	aDp(e, A_ORR, 17, 17, FLAGS, S_LSL, 0);
	aStr(e, 17, PLX_AT, CPSR);
}

static void emitFlagsIn(struct Emitter* e) {
	aLdr(e, 17, PLX_AT, CPSR);
	andImm(e, FLAGS, 17, PSR_NZCV, 16);
}

// Stores the guest registers, the instructions left and the flags; changes w16 and w17
static void emitSpill(struct Emitter* e) {
	aAddImmX(e, 16, PLX_AT, regOffset(0));
	for (int r = 0; r < 14; r += 2) {
		aStpW(e, hostReg[r], hostReg[r + 1], 16, 4 * r);
	}
	aStr(e, hostReg[14], 16, 56);
	aStr(e, LEFT, PLX_AT, offsetof(struct Plx, left));
	emitFlagsOut(e);
	aRet(e);
}

// The other way; keeps w0-w6
static void emitReload(struct Emitter* e, int core) {
	aAddImmX(e, 16, PLX_AT, regOffset(0));
	for (int r = 0; r < 14; r += 2) {
		aLdpW(e, hostReg[r], hostReg[r + 1], 16, 4 * r);
	}
	aLdr(e, hostReg[14], 16, 56);
	aLdr(e, LEFT, PLX_AT, offsetof(struct Plx, left));
	aLdrX(e, PAGES, PLX_AT, offsetof(struct Plx, pages));
	if (jitPrivileged(core)) {
		aAddImmX(e, PAGES, PAGES, 2 * PLX_JIT_PAGES * sizeof(struct PlxPage));
	}
	emitFlagsIn(e);
	aRet(e);
}

// The way in from C (enter(m, entry)): saves the host's registers, loads the guest's, and jumps to the block. Which core's
// reload is used is told by the CPU's mode, as jit.c tells the core
static void emitEnter(struct Emitter* e, const struct PlxJit* jit) {
	aPush(e, 29, LR, 96);
	aStp(e, 19, 20, 16);
	aStp(e, 21, 22, 32);
	aStp(e, 23, 24, 48);
	aStp(e, 25, 26, 64);
	aStp(e, 27, 28, 80);
	aMovX(e, PLX_AT, 0);
	aLdr(e, 16, PLX_AT, CPSR);
	aLogicImm(e, A_AND_IMM, 16, 16, 0x1f);
	aDpImm(e, A_SUBS_IMM, ZR, 16, MODE_USER);
	uint8_t* const privileged = aBcond(e, C_NE, NULL);
	aBl(e, jit->core[0].reload);
	aBr(e, 1);
	patchHere(e, privileged);
	aBl(e, jit->core[1].reload);
	aBr(e, 1);
}

// The ways back out: stores the guest registers and restores the host's. For look and rest r15 is set; bail is called
static void emitExits(struct Emitter* e, struct JitCore* jc) {
	jc->look = e->p;
	aMovImm(e, 0, EXIT_LOOK);
	uint8_t* const look = aB(e, NULL);
	jc->rest = e->p;
	aMovImm(e, 0, EXIT_REST);
	uint8_t* const rest = aB(e, NULL);
	jc->bail = e->p;
	aStrX(e, LR, PLX_AT, offsetof(struct Plx, jitSite));
	aMovImm(e, 0, EXIT_SITE);
	patchHere(e, look);
	patchHere(e, rest);
	aBl(e, jc->spill);
	aLdp(e, 19, 20, 16);
	aLdp(e, 21, 22, 32);
	aLdp(e, 23, 24, 48);
	aLdp(e, 25, 26, 64);
	aLdp(e, 27, 28, 80);
	aPop(e, 29, LR, 96);
	aRet(e);
}

// Goes to the block of the key in w1, or leaves with r15 at it
static void emitDispatch(struct Emitter* e, const struct JitCore* jc, const uint64_t* literals) {
	aUbfx(e, 16, 1, 1, JIT_TABLE_BITS);
	ldrLiteral(e, 17, &literals[LIT_ENTRIES]);
	aDp(e, A_ADD | W64, 17, 17, 16, S_LSL, 4);
	aLdr(e, 16, 17, offsetof(struct JitEntry, key));
	aDp(e, A_SUBS, ZR, 16, 1, S_LSL, 0);
	uint8_t* const miss = aBcond(e, C_NE, NULL);
	aLdrX(e, 16, 17, offsetof(struct JitEntry, entry));
	aBr(e, 16);
	patchHere(e, miss);
	aLogicImm(e, A_AND_IMM, 0, 1, ~1u);
	aLogicImm(e, A_AND_IMM, 1, 1, 1);
	aDpImm(e, A_ADD_IMM, 0, 0, 4);
	aDp(e, A_SUB, 0, 0, 1, S_LSL, 1);
	aStr(e, 0, PLX_AT, regOffset(15));
	aB(e, jc->look);
}

// x8 = the host's page for the address in w0, less its own, when it is one last used; returns the branch taken when not (also
// for an address that isn't a multiple of size). Changes x16 and x17
static uint8_t* findPage(struct Emitter* e, int size, bool write) {
	unsigned const table = write ? PLX_JIT_PAGES * sizeof(struct PlxPage) : 0;
	aLogicImm(e, A_AND_IMM, 16, 0, 0xfffff000u | (uint32_t) (size - 1));
	aUbfx(e, 17, 0, 12, (unsigned) __builtin_ctz(PLX_JIT_PAGES));
	aDp(e, A_ADD | W64, 17, PAGES, 17, S_LSL, 4);
	aLdrX(e, 8, 17, table + offsetof(struct PlxPage, tag));
	aDp(e, A_SUBS | W64, ZR, 8, 16, S_LSL, 0);
	uint8_t* const other = aBcond(e, C_NE, NULL);
	aLdrX(e, 8, 17, table + offsetof(struct PlxPage, host));
	return other;
}

// Around a call of C: the registers it may change
static void keepRegisters(struct Emitter* e) {
	aPush(e, LR, 2, 128);
	for (int r = 3; r < 15; r += 2) {
		aStp(e, r, r + 1, 16 * ((r - 1) / 2));
	}
	aStrX(e, 15, SP, 112);
}
static void backRegisters(struct Emitter* e) {
	for (int r = 3; r < 15; r += 2) {
		aLdp(e, r, r + 1, 16 * ((r - 1) / 2));
	}
	aLdrX(e, 15, SP, 112);
	aPop(e, LR, 2, 128);
}

// A load or store: in a page last used, else as C does it, else by the interpreter
static void emitMemRoutine(struct Emitter* e, const struct JitCore* jc, int kind, const uint64_t* literals) {
	int const size = accessSize(kind);
	bool const store = isStore(kind);
	static const uint32_t ops[MEM_KINDS] = { L_LDR, L_LDRH, L_LDRB, L_LDRSB, L_LDRSH, L_STR, L_STRH, L_STRB };
#ifdef JIT_FLAT
	if (!store) {   // the RAM first, where it is without asking
		aLogicImm(e, A_AND_IMM, 16, 0, ~JIT_FLAT);
		aLdrX(e, 8, PLX_AT, offsetof(struct Plx, ram));
		aLogicImm(e, A_ANDS_IMM, ZR, 16, 0xF0000000u | (uint32_t) (size - 1));
		aLogicImm(e, A_AND_IMM, 17, 0, PLX_RAM - 1);
		uint8_t* const elsewhere = aBcond(e, C_NE, NULL);
		aLdst(e, ops[kind], 0, 8, 17, L_UXTW);
		aRet(e);
		patchHere(e, elsewhere);
	}
#endif
	uint8_t* const other = findPage(e, size, store);
	aLdst(e, ops[kind], store ? 1 : 0, 8, 0, L_UXTW);
	aRet(e);
	patchHere(e, other);
	// (for what depends on when this is: plxJitWhen)
	aStrX(e, LR, PLX_AT, offsetof(struct Plx, jitSite));
	aStr(e, LEFT, PLX_AT, offsetof(struct Plx, left));
	keepRegisters(e);
	if (store) {
		aMov(e, 2, 1);
		aMovImm(e, 3, (uint32_t) size);
	} else {
		aMovImm(e, 2, (uint32_t) size);
		aMovImm(e, 3, isSigned(kind));
	}
	aMov(e, 1, 0);
	aMovX(e, 0, PLX_AT);
	ldrLiteral(e, 16, &literals[store ? LIT_STORE : LIT_LOAD]);
	aBlr(e, 16);
	backRegisters(e);
	if (store) {
		aCbz(e, 0, jc->bail);
	} else {
		aLsrImmX(e, 16, 0, 32);
		aCbz(e, 16, jc->bail);
	}
	aRet(e);
}

// x0 = the host's page for the address in w0, less its own; keeps w2-w6
static void emitProbe(struct Emitter* e, const struct JitCore* jc, bool write, const uint64_t* literals) {
	uint8_t* const other = findPage(e, 1, write);
	aMovX(e, 0, 8);
	aRet(e);
	patchHere(e, other);
	keepRegisters(e);
	aMov(e, 1, 0);
	aMovX(e, 0, PLX_AT);
	aMovImm(e, 2, write);
	ldrLiteral(e, 16, &literals[LIT_PROBE]);
	aBlr(e, 16);
	backRegisters(e);
	cbzX(e, 0, jc->bail);
	aRet(e);
}

// An instruction of the system's: its address in w1, the block's instructions up to it in w2
static void emitSystem(struct Emitter* e, const struct JitCore* jc, const uint64_t* literals) {
	aPush(e, 29, LR, 16);
	aBl(e, jc->spill);
	aMovX(e, 0, PLX_AT);
	ldrLiteral(e, 16, &literals[LIT_SYSTEM]);
	aBlr(e, 16);
	aBl(e, jc->reload);
	aPop(e, 29, LR, 16);
	cbzX(e, 0, jc->bail);
	aBr(e, 0);
}

// A shift by a register: w0 shifted by the low byte of w1, into w1 with the carry in w17, as
// ARM(shifter) has them; changes w0, w1, w16 and w17.
static void emitShiftRoutine(struct Emitter* e, int type) {
	aLogicImm(e, A_AND_IMM, 1, 1, 0xFF);
	uint8_t* zero = aCbz(e, 1, NULL);
	if (type == SHIFT_ROR) {
		aLogicImm(e, A_AND_IMM, 16, 1, 31);
		uint8_t* whole = aCbz(e, 16, NULL);
		aDpImm(e, A_SUB_IMM, 16, 16, 1);
		aDp(e, A_LSRV, 17, 0, 16, 0, 0);
		aLogicImm(e, A_AND_IMM, 17, 17, 1);
		aDp(e, A_RORV, 1, 0, 1, 0, 0);
		aRet(e);
		patchHere(e, whole);
		aLsrImm(e, 17, 0, 31);
		aMov(e, 1, 0);
		aRet(e);
	} else {
		aDpImm(e, A_SUBS_IMM, ZR, 1, 32);
		uint8_t* far = aBcond(e, C_HS, NULL);
		if (type == SHIFT_LSL) {
			aMovImm(e, 16, 32);
			aDp(e, A_SUB, 16, 16, 1, S_LSL, 0);
		} else {
			aDpImm(e, A_SUB_IMM, 16, 1, 1);
		}
		aDp(e, A_LSRV, 17, 0, 16, 0, 0);
		aLogicImm(e, A_AND_IMM, 17, 17, 1);
		aDp(e, type == SHIFT_LSL ? A_LSLV : type == SHIFT_LSR ? A_LSRV : A_ASRV, 1, 0, 1, 0, 0);
		aRet(e);
		patchHere(e, far);
		if (type == SHIFT_ASR) {
			aAsrImm(e, 1, 0, 31);
			aLogicImm(e, A_AND_IMM, 17, 1, 1);
			aRet(e);
		} else {
			uint8_t* exactly = aBcond(e, C_EQ, NULL);
			aMov(e, 17, ZR);
			aMov(e, 1, ZR);
			aRet(e);
			patchHere(e, exactly);
			if (type == SHIFT_LSL) {
				aLogicImm(e, A_AND_IMM, 17, 0, 1);
			} else {
				aLsrImm(e, 17, 0, 31);
			}
			aMov(e, 1, ZR);
			aRet(e);
		}
	}
	patchHere(e, zero);
	aUbfx(e, 17, FLAGS, BIT_C, 1);
	aMov(e, 1, 0);
	aRet(e);
}

static void align16(struct Emitter* e) {
	while ((uintptr_t) e->p & 15) {
		emit32(e, 0xD503201F);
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
		const uint64_t* const literals = emitLiterals(e, jc);
		jc->spill = routine(e, "spill");
		emitSpill(e);
		jc->reload = routine(e, "reload");
		emitReload(e, core);
		jc->flagsOut = routine(e, "flagsOut");
		emitFlagsOut(e);
		aRet(e);
		jc->flagsIn = routine(e, "flagsIn");
		emitFlagsIn(e);
		aRet(e);
		routine(e, "exits");
		emitExits(e, jc);
		jc->dispatch = routine(e, "dispatch");
		emitDispatch(e, jc, literals);
		for (int kind = 0; kind < MEM_KINDS; ++kind) {
			jc->mem[kind] = routine(e, memNames[kind]);
			emitMemRoutine(e, jc, kind, literals);
		}
		for (int write = 0; write < 2; ++write) {
			jc->probe[write] = routine(e, "probe");
			emitProbe(e, jc, write, literals);
		}
		jc->system = routine(e, "system");
		emitSystem(e, jc, literals);
		for (int type = 0; type < 4; ++type) {
			jc->shift[type] = routine(e, "shift");
			emitShiftRoutine(e, type);
		}
	}
	uint8_t* const enter = routine(e, "enter");
	emitEnter(e, jit);
	routine(e, NULL);
	if (e->p > e->end) {
		return false;
	}
	jit->enter = (uint32_t (*)(struct Plx*, const uint8_t*)) (void*) enter;
	flushCode(jit->code, e->p);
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
		aDpImm(&c->e, A_SUB_IMM, LEFT, LEFT, (unsigned) c->pending);
		c->pending = 0;
	}
}

// Calls a routine that may bail
static void callMem(struct Compiler* c, const struct Inst* in, const uint8_t* to) {
	aBl(&c->e, to);
	jitAddSite(c->jit, c->e.p, in->address, (unsigned) c->pending - 1);
}

// A guest register's host register; r15 is put in scratch first, as it reads in the instruction.
static int guest(struct Compiler* c, int r, int scratch, const struct Inst* in) {
	if (r == 15) {
		aMovImm(&c->e, scratch, pcRead(in));
		return scratch;
	}
	return hostReg[r];
}

static void storeGuest(struct Compiler* c, int r, int src) {
	if (r == 15) {
		aStr(&c->e, src, PLX_AT, regOffset(15));
	} else if (hostReg[r] != src) {
		aMov(&c->e, hostReg[r], src);
	}
}

static void storeGuestImm(struct Compiler* c, int r, uint32_t value) {
	aMovImm(&c->e, hostReg[r], value);
}

// Skips the instruction when its condition fails: returns the branch to patch, or NULL.
static uint8_t* condSkip(struct Compiler* c, int cond) {
	struct Emitter* e = &c->e;
	if (cond == COND_AL) {
		return NULL;
	}
	if (cond == 0xF) {
		return aB(e, NULL);
	}
	if (cond < 8) {
		static const int bit[4] = { BIT_Z, BIT_C, BIT_N, BIT_V };
		return (cond & 1) ? aTbnz(e, FLAGS, bit[cond >> 1], NULL) : aTbz(e, FLAGS, bit[cond >> 1], NULL);
	}
	aMsrNzcv(e, FLAGS);
	return aBcond(e, cond ^ 1, NULL);
}

// N and Z from a result (of 4 or 8 bytes) into FLAGS, C as the shifter left it (in w17 for
// CARRY_REG), V kept.
static void logicalFlags(struct Compiler* c, int result, bool wide, int carry) {
	struct Emitter* e = &c->e;
	aDp(e, A_ANDS | (wide ? W64 : 0), ZR, result, result, S_LSL, 0);
	aMrsNzcv(e, 16);
	aLsrImm(e, 16, 16, BIT_Z);
	aBfi(e, FLAGS, 16, BIT_Z, 2);
	if (carry == CARRY_0) {
		aBfi(e, FLAGS, ZR, BIT_C, 1);
	} else if (carry == CARRY_1) {
		aLogicImm(e, A_ORR_IMM, FLAGS, FLAGS, 1u << BIT_C);
	} else if (carry == CARRY_REG) {
		aBfi(e, FLAGS, 17, BIT_C, 1);
	}
}

// The second operand of a data-processing instruction: a register, shifted by a constant where
// the operation can take that.
struct Operand2 {
	int reg;
	int shift;
	unsigned amount;
};

// The shifter's operand: into w1 when it can't be a shifted register here, with its carry in w17
// when wanted.
static struct Operand2 shifter(struct Compiler* c, const struct Inst* in, bool wantCarry, bool shiftable, bool rorable) {
	struct Emitter* e = &c->e;
	const struct Operand* op = &in->op2;
	if (op->isImm) {
		aMovImm(e, 1, op->imm);
		return (struct Operand2) { 1, S_LSL, 0 };
	}
	if (op->byReg) {
		aMov(e, 0, hostReg[op->rm]);
		aMov(e, 1, hostReg[op->rs]);
		aBl(e, c->jc->shift[op->type]);
		return (struct Operand2) { 1, S_LSL, 0 };
	}
	int const m = guest(c, op->rm, 1, in);
	unsigned const a = op->amount;
	switch (op->type) {
	case SHIFT_LSL:
		if (a && wantCarry) {
			aUbfx(e, 17, m, 32 - a, 1);
		}
		if (a && !shiftable) {
			aLslImm(e, 1, m, a);
			return (struct Operand2) { 1, S_LSL, 0 };
		}
		return (struct Operand2) { m, S_LSL, a };
	case SHIFT_LSR:
		if (wantCarry) {
			aUbfx(e, 17, m, a ? a - 1 : 31, 1);
		}
		if (!a) {
			return (struct Operand2) { ZR, S_LSL, 0 };
		}
		if (!shiftable) {
			aLsrImm(e, 1, m, a);
			return (struct Operand2) { 1, S_LSL, 0 };
		}
		return (struct Operand2) { m, S_LSR, a };
	case SHIFT_ASR:
		if (wantCarry) {
			aUbfx(e, 17, m, a ? a - 1 : 31, 1);
		}
		if (!shiftable) {
			aAsrImm(e, 1, m, a ? a : 31);
			return (struct Operand2) { 1, S_LSL, 0 };
		}
		return (struct Operand2) { m, S_ASR, a ? a : 31 };
	default:
		if (!a) {
			// RRX: the carry in at the top.
			if (wantCarry) {
				aUbfx(e, 17, m, 0, 1);
			}
			aUbfx(e, 16, FLAGS, BIT_C, 1);
			aLsrImm(e, 1, m, 1);
			aBfi(e, 1, 16, 31, 1);
			return (struct Operand2) { 1, S_LSL, 0 };
		}
		if (wantCarry) {
			aUbfx(e, 17, m, a - 1, 1);
		}
		if (!shiftable || !rorable) {
			aRorImm(e, 1, m, a);
			return (struct Operand2) { 1, S_LSL, 0 };
		}
		return (struct Operand2) { m, S_ROR, a };
	}
}

// A jump to the address in w0, in the instruction set the code is in
static void jumpW0(struct Compiler* c) {
	struct Emitter* const e = &c->e;
	aLogicImm(e, A_AND_IMM, 1, 0, ~1u);
	if (c->thumb) {
		aLogicImm(e, A_ORR_IMM, 1, 1, 1);
	}
	flush(c);
	aB(e, c->jc->dispatch);
}

// A jump to the address in w0, in the instruction set its bit 0 says
static void interworkW0(struct Compiler* c) {
	struct Emitter* const e = &c->e;
	uint8_t* const same = c->thumb ? aTbnz(e, 0, 0, NULL) : aTbz(e, 0, 0, NULL);
	aLdr(e, 16, PLX_AT, CPSR);
	aLogicImm(e, A_EOR_IMM, 16, 16, PSR_T);
	aStr(e, 16, PLX_AT, CPSR);
	patchHere(e, same);
	aMov(e, 1, 0);
	flush(c);
	aB(e, c->jc->dispatch);
}

static void emitAlu(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	int const op = in->op;
	bool const logical = isLogical(op);
	bool const pack = in->setFlags && c->flagsLive;
	int const carry = shifterCarry(in);
	if (in->rd == 15) {
		flush(c);
	}
	uint8_t* skip = condSkip(c, in->cond);
	bool const swapped = op == ALU_RSB || op == ALU_RSC;
	bool const withCarry = op == ALU_ADC || op == ALU_SBC || op == ALU_RSC;
	// AArch64 takes a constant shift on the second operand but for ADC/SBC, and ROR only for the
	// logical operations.
	struct Operand2 m = shifter(c, in, pack && logical && carry == CARRY_REG, !swapped && !withCarry, logical);
	int const n = op == ALU_MOV || op == ALU_MVN ? ZR : guest(c, in->rn, 2, in);
	// The result's register; TST and TEQ need theirs for the flags.
	int d = in->rd == 15 ? 0 : hostReg[in->rd];
	if (isTest(op)) {
		d = logical ? 16 : ZR;
	}
	bool const s = pack && !logical;
	if (withCarry) {
		aMsrNzcv(e, FLAGS);
	}
	switch (op) {
	case ALU_AND:
	case ALU_TST:
		aDp(e, A_AND, d, n, m.reg, m.shift, m.amount);
		break;
	case ALU_EOR:
	case ALU_TEQ:
		aDp(e, A_EOR, d, n, m.reg, m.shift, m.amount);
		break;
	case ALU_ORR:
	case ALU_MOV:
		aDp(e, A_ORR, d, n, m.reg, m.shift, m.amount);
		break;
	case ALU_BIC:
		aDp(e, A_BIC, d, n, m.reg, m.shift, m.amount);
		break;
	case ALU_MVN:
		aDp(e, A_ORN, d, ZR, m.reg, m.shift, m.amount);
		break;
	case ALU_ADD:
	case ALU_CMN:
		aDp(e, s ? A_ADDS : A_ADD, d, n, m.reg, m.shift, m.amount);
		break;
	case ALU_SUB:
	case ALU_CMP:
		aDp(e, s ? A_SUBS : A_SUB, d, n, m.reg, m.shift, m.amount);
		break;
	case ALU_RSB:
		aDp(e, s ? A_SUBS : A_SUB, d, m.reg, n, S_LSL, 0);
		break;
	case ALU_ADC:
		aDp(e, s ? A_ADCS : A_ADC, d, n, m.reg, S_LSL, 0);
		break;
	case ALU_SBC:
		aDp(e, s ? A_SBCS : A_SBC, d, n, m.reg, S_LSL, 0);
		break;
	default:
		aDp(e, s ? A_SBCS : A_SBC, d, m.reg, n, S_LSL, 0);
		break;
	}
	if (s) {
		aMrsNzcv(e, FLAGS);
	} else if (pack) {
		logicalFlags(c, d, false, carry);
	}
	if (in->rd == 15 && !isTest(op)) {
		jumpW0(c);
	}
	if (skip) {
		patchHere(e, skip);
	}
}

// Interrupts turned off or on as jitQuickMsr does it, but in the block, with none waiting; the flags stay where they are. Returns
// the jump past the way for all else, which follows, or NULL: the block's last instruction is always that way's, as the interrupt
// mask is looked at one instruction late
static uint8_t* emitQuickMsr(struct Compiler* c, const struct Inst* in, bool last) {
	static const uint32_t lines[2][2] = JIT_LINES;
	struct Emitter* const e = &c->e;
	if (last || !systemCall(c->core, in) || in->spsr || in->fieldMask != 0xFF) {
		return NULL;
	}
	int value = 1;
	if (in->op2.isImm) {
		aMovImm(e, 1, in->op2.imm);
	} else {
		value = hostReg[in->op2.rm];
	}
	aLdr(e, 0, PLX_AT, CPSR);
	aDp(e, A_EOR, 16, 0, value, S_LSL, 0);
	aLogicImm(e, A_AND_IMM, 16, 16, 0x3F);
	uint8_t* const other = aCbnz(e, 16, NULL);
	uint8_t* waits[2] = { NULL, NULL };
	uint8_t* off = NULL;
	if (!in->op2.isImm || (in->op2.imm & (PSR_I | PSR_F)) != (PSR_I | PSR_F)) {
		aDp(e, A_ORN, 16, 31, value, S_LSL, 0);
		aLogicImm(e, A_AND_IMM, 16, 16, PSR_I | PSR_F);
		off = aCbz(e, 16, NULL);
		for (int i = 0; i < 2; ++i) {
			aAddImmX(e, 16, PLX_AT, lines[i][0] & ~0xFFFu);
			aLdr(e, 16, 16, lines[i][0] & 0xFFF);
			aAddImmX(e, 17, PLX_AT, lines[i][1] & ~0xFFFu);
			aLdr(e, 17, 17, lines[i][1] & 0xFFF);
			aDp(e, A_BIC, 16, 16, 17, S_LSL, 0);
			waits[i] = aCbnz(e, 16, NULL);
		}
		patchHere(e, off);
	}
	aBfi(e, 0, value, 0, 8);
	aStr(e, 0, PLX_AT, CPSR);
	uint8_t* const done = aB(e, NULL);
	patchHere(e, other);
	for (int i = 0; i < 2; ++i) {
		if (waits[i]) {
			patchHere(e, waits[i]);
		}
	}
	return done;
}

// Leaves an instruction to the interpreter; true when what follows in the block is never come to
static bool emitInterpret(struct Compiler* c, const struct Inst* in) {
	if (systemCall(c->core, in)) {
		aMovImm(&c->e, 1, in->address);
		aMovImm(&c->e, 2, (uint32_t) c->pending);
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

// A load or store's base register: r15 is word-aligned in Thumb.
static int memBase(struct Compiler* c, const struct Inst* in) {
	if (in->rn == 15) {
		aMovImm(&c->e, 2, in->thumb ? pcRead(in) & ~3u : pcRead(in));
		return 2;
	}
	return hostReg[in->rn];
}

// w0 = a load or store's address, and to = its base moved by the offset (w2 when that is wanted, else w0 as well)
static void memAddress(struct Compiler* c, const struct Inst* in, int to) {
	struct Emitter* e = &c->e;
	int const n = memBase(c, in);
	const struct Operand* op = &in->op2;
	if (op->isImm) {
		aAddImm(e, to, n, in->up ? (int32_t) op->imm : -(int32_t) op->imm, 16);
	} else {
		int const m = hostReg[op->rm];
		uint32_t const dp = in->up ? A_ADD : A_SUB;
		unsigned const a = op->amount;
		switch (op->type) {
		case SHIFT_LSL:
			aDp(e, dp, to, n, m, S_LSL, a);
			break;
		case SHIFT_LSR:
			aDp(e, dp, to, n, a ? m : ZR, S_LSR, a);
			break;
		case SHIFT_ASR:
			aDp(e, dp, to, n, m, S_ASR, a ? a : 31);
			break;
		default:
			if (a) {
				aRorImm(e, 16, m, a);
			} else {
				aUbfx(e, 17, FLAGS, BIT_C, 1);
				aLsrImm(e, 16, m, 1);
				aBfi(e, 16, 17, 31, 1);
			}
			aDp(e, dp, to, n, 16, S_LSL, 0);
			break;
		}
	}
	if (!in->pre || to) {
		aMov(e, 0, in->pre ? to : n);
	}
}

// LDRD and STRD: two words from the address with its low bits clear (kept in w3), registers changed after both
static void emitMemDouble(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	memAddress(c, in, 2);
	aLogicImm(e, A_AND_IMM, 3, 0, ~3u);
	aMov(e, 0, 3);
	if (in->load) {
		callMem(c, in, c->jc->mem[MEM_LOAD32]);
		aMov(e, 4, 0);
		aDpImm(e, A_ADD_IMM, 0, 3, 4);
		callMem(c, in, c->jc->mem[MEM_LOAD32]);
	} else {
		aMov(e, 1, hostReg[in->rd]);
		callMem(c, in, c->jc->mem[MEM_STORE32]);
		aDpImm(e, A_ADD_IMM, 0, 3, 4);
		aMov(e, 1, hostReg[in->rd + 1]);
		callMem(c, in, c->jc->mem[MEM_STORE32]);
	}
	if (in->writeback) {
		storeGuest(c, in->rn, 2);
	}
	if (in->load) {
		storeGuest(c, in->rd, 4);
		storeGuest(c, in->rd + 1, 0);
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
	memAddress(c, in, in->pre && !in->writeback ? 0 : 2);
	if (!in->load) {
		if (in->rd == 15) {
			aMovImm(e, 1, pcRead(in) + 4);
		} else {
			aMov(e, 1, hostReg[in->rd]);
		}
	}
	callMem(c, in, c->jc->mem[memKind(in)]);
	if (in->writeback) {
		storeGuest(c, in->rn, 2);
	}
	if (jumps) {
		int const pending = c->pending;
		interworkW0(c);
		c->pending = pending;
	} else if (in->load) {
		storeGuest(c, in->rd, 0);
	}
	if (skip) {
		patchHere(e, skip);
	}
}

// LDM and STM, in pairs in the host's memory; one that isn't all in a page last used is the interpreter's. w2 = the first
// word's address, w3 = the base after it
static void emitMultiple(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	int const n = hostReg[in->rn];
	int const count = __builtin_popcount(in->list);
	aAddImm(e, 3, n, transferEnd(in), 16);
	aAddImm(e, 2, n, transferStart(in), 16);
	aLogicImm(e, A_AND_IMM, 2, 2, ~3u);
	if (count > 1) {
		aAddImm(e, 4, 2, 4 * (count - 1), 16);
		aDp(e, A_EOR, 4, 4, 2, S_LSL, 0);
		aLsrImm(e, 4, 4, 12);
		addStub(c, aCbnz(e, 4, NULL), in->address, NULL, c->pending - 1);
	}
	aMov(e, 0, 2);
	callMem(c, in, c->jc->probe[!in->load]);
	aDp(e, A_ADD | W64, 4, 0, 2, S_LSL, 0);
	int regs[16];
	int words = 0;
	for (int i = 0; i < 16; ++i) {
		if (in->list & (1u << i)) {
			regs[words++] = i == 15 ? 0 : hostReg[i];
		}
	}
	if (!in->load && (in->list & 0x8000)) {
		aMovImm(e, 0, pcRead(in) + (in->thumb ? 2 : 4));
	}
	int k = 0;
	for (; k + 1 < words; k += 2) {
		if (in->load) {
			aLdpW(e, regs[k], regs[k + 1], 4, 4 * k);
		} else {
			aStpW(e, regs[k], regs[k + 1], 4, 4 * k);
		}
	}
	if (k < words) {
		if (in->load) {
			aLdr(e, regs[k], 4, 4 * (unsigned) k);
		} else {
			aStr(e, regs[k], 4, 4 * (unsigned) k);
		}
	}
	if (in->writeback) {
		storeGuest(c, in->rn, 3);
	}
	if (in->load && (in->list & 0x8000)) {
		int const pending = c->pending;
		interworkW0(c);
		c->pending = pending;
	}
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMul(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	// Thumb's MUL multiplies by the destination's old value; ARM's by Rs.
	int const a = guest(c, in->thumb ? in->rs : in->rm, 0, in);
	int const b = guest(c, in->thumb ? in->rd : in->rs, 1, in);
	int const d = hostReg[in->rd];
	aMadd(e, d, a, b, in->accumulate ? hostReg[in->rn] : ZR);
	if (in->setFlags && c->flagsLive) {
		logicalFlags(c, d, false, CARRY_SAME);
	}
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMull(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	int const m = guest(c, in->rm, 0, in);
	int const s = guest(c, in->rs, 1, in);
	if (in->signedMul) {
		aSmull(e, 0, m, s);
	} else {
		aUmull(e, 0, m, s);
	}
	if (in->accumulate) {
		aMov(e, 16, hostReg[in->rd]);
		aDp(e, A_ORR | W64, 16, 16, hostReg[in->rdHi], S_LSL, 32);
		aDp(e, A_ADD | W64, 0, 0, 16, S_LSL, 0);
	}
	if (in->setFlags && c->flagsLive) {
		logicalFlags(c, 0, true, CARRY_SAME);
	}
	aMov(e, hostReg[in->rd], 0);
	aLsrImmX(e, hostReg[in->rdHi], 0, 32);
	if (skip) {
		patchHere(e, skip);
	}
}

// rd = the signed top or bottom half of rn, as bit 5 (x) or 6 (y) of the opcode picks.
static void smulHalf(struct Emitter* e, int rd, int rn, bool top) {
	if (top) {
		aAsrImm(e, rd, rn, 16);
	} else {
		aSxth(e, rd, rn);
	}
}

// Rd = w0 + Rn, setting Q when the sum overflows; changes w1, w16 and the host's flags.
static void smulAccumulate(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	aDp(e, A_ADDS, hostReg[in->rd], 0, hostReg[in->rn], S_LSL, 0);
	aCset(e, 1, C_VS);
	aLdr(e, 16, PLX_AT, CPSR);
	aDp(e, A_ORR, 16, 16, 1, S_LSL, 27);
	aStr(e, 16, PLX_AT, CPSR);
}

static void emitSmul(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	bool const xTop = in->opcode & 0x20;
	smulHalf(e, 1, hostReg[in->rs], in->opcode & 0x40);
	switch (in->op) {
	case 0x8:
		smulHalf(e, 0, hostReg[in->rm], xTop);
		aMadd(e, 0, 0, 1, ZR);
		smulAccumulate(c, in);
		break;
	case 0x9:
		// Rm times the half, bits 47-16 of the 48-bit product.
		aSmull(e, 0, hostReg[in->rm], 1);
		aAsrImmX(e, 0, 0, 16);
		if (xTop) {
			aMov(e, hostReg[in->rd], 0);
		} else {
			smulAccumulate(c, in);
		}
		break;
	case 0xA:
		// RdHi is in the Rd field, RdLo in the accumulator's.
		smulHalf(e, 0, hostReg[in->rm], xTop);
		aSmull(e, 0, 0, 1);
		aMov(e, 16, hostReg[in->rn]);
		aDp(e, A_ORR | W64, 16, 16, hostReg[in->rd], S_LSL, 32);
		aDp(e, A_ADD | W64, 0, 0, 16, S_LSL, 0);
		aMov(e, hostReg[in->rn], 0);
		aLsrImmX(e, hostReg[in->rd], 0, 32);
		break;
	default:
		smulHalf(e, 0, hostReg[in->rm], xTop);
		aMadd(e, hostReg[in->rd], 0, 1, ZR);
		break;
	}
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitClz(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	aClz(e, hostReg[in->rd], hostReg[in->rm]);
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMrs(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	aBl(e, c->jc->flagsOut);
	aLdr(e, hostReg[in->rd], PLX_AT, in->spsr ? SPSR : CPSR);
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMsrFlags(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	uint32_t const mask = in->fieldMask & 0xF8000000;
	aBl(e, c->jc->flagsOut);
	if (in->op2.isImm) {
		aMovImm(e, 1, in->op2.imm & mask);
	} else {
		andImm(e, 1, hostReg[in->op2.rm], mask, 16);
	}
	aLdr(e, 0, PLX_AT, CPSR);
	andImm(e, 0, 0, ~mask, 16);
	aDp(e, A_ORR, 0, 0, 1, S_LSL, 0);
	aStr(e, 0, PLX_AT, CPSR);
	aBl(e, c->jc->flagsIn);
	if (skip) {
		patchHere(e, skip);
	}
}

// SWP: the address in w3 and the loaded value in w4, which the routines keep
static void emitSwap(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	aMov(e, 3, hostReg[in->rn]);
	aMov(e, 0, 3);
	callMem(c, in, c->jc->mem[in->size == 4 ? MEM_LOAD32 : MEM_LOAD8]);
	aMov(e, 4, 0);
	aMov(e, 0, 3);
	aMov(e, 1, hostReg[in->rm]);
	callMem(c, in, c->jc->mem[in->size == 4 ? MEM_STORE32 : MEM_STORE8]);
	storeGuest(c, in->rd, 4);
	if (skip) {
		patchHere(e, skip);
	}
}

// BX and BLX to a register
static void emitBx(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	struct Inst from = *in;
	from.address &= in->thumb ? ~3u : ~0u;   // (as decodedAt has it: BX PC goes to a whole word)
	flush(c);
	uint8_t* const skip = condSkip(c, in->cond);
	aMov(e, 0, guest(c, in->rm, 0, &from));
	if (in->link) {
		storeGuestImm(c, 14, in->thumb ? (in->address + 2) | 1 : in->address + 4);
	}
	interworkW0(c);
	if (skip) {
		patchHere(e, skip);
	}
}

// Goes on to the block at target
static void goOn(struct Compiler* c, uint32_t target, bool thumb) {
	struct Emitter* const e = &c->e;
	flush(c);
	uint8_t* const site = aB(e, NULL);
	addStub(c, site, (target & ~1u) + (thumb ? 2 : 4), c->jc->look, 0);
	if (*c->linkCount < MAX_LINKS) {
		c->links[(*c->linkCount)++] = (struct JitLink) { .key = (target & ~1u) | thumb, .site = site };
	}
}

// A reading loop's branch back: when the registers it writes and the flags are as the last pass left them, all the passes
// that fit are taken as run; otherwise they are kept for the next pass
static void emitIdleLoop(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	struct JitIdle* const idle = &c->block->idle;
	uint32_t const regs = offsetof(struct JitIdle, regs);
	aMovImm64(e, 5, (uint64_t) (uintptr_t) idle);
	aLdrb(e, 16, 5, offsetof(struct JitIdle, valid));
	uint8_t* keeps[18];
	int keepCount = 0;
	keeps[keepCount++] = aCbz(e, 16, NULL);
	for (int r = 0; r < 15; ++r) {
		if (idle->written >> r & 1) {
			aLdr(e, 16, 5, regs + 4 * (uint32_t) r);
			aDp(e, A_SUBS, ZR, hostReg[r], 16, S_LSL, 0);
			keeps[keepCount++] = aBcond(e, C_NE, NULL);
		}
	}
	aLdr(e, 16, 5, regs + 64);
	aDp(e, A_SUBS, ZR, FLAGS, 16, S_LSL, 0);
	keeps[keepCount++] = aBcond(e, C_NE, NULL);
	aMovImm(e, 16, c->block->count);
	aUdiv(e, 17, LEFT, 16);
	aMadd(e, 17, 17, 16, ZR);
	aDp(e, A_SUB, LEFT, LEFT, 17, S_LSL, 0);
	aB(e, c->loop);
	for (int i = 0; i < keepCount; ++i) {
		patchHere(e, keeps[i]);
	}
	for (int r = 0; r < 15; ++r) {
		if (idle->written >> r & 1) {
			aStr(e, hostReg[r], 5, regs + 4 * (uint32_t) r);
		}
	}
	aStr(e, FLAGS, 5, regs + 64);
	aMovImm(e, 16, 1);
	aStrb(e, 16, 5, offsetof(struct JitIdle, valid));
	aB(e, c->loop);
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
		aLdr(e, 16, PLX_AT, CPSR);
		aLogicImm(e, A_ORR_IMM, 16, 16, PSR_T);
		aStr(e, 16, PLX_AT, CPSR);
		goOn(c, in->target, true);
	} else if (in->kind == I_BLX2) {
		// Thumb's BLX, second half, to ARM.
		if (!bl1) {
			aAddImm(e, 0, hostReg[14], (int32_t) in->target, 16);
			aLogicImm(e, A_AND_IMM, 0, 0, ~3u);
		}
		storeGuestImm(c, 14, (in->address + 2) | 1);
		aLdr(e, 16, PLX_AT, CPSR);
		aLogicImm(e, A_AND_IMM, 16, 16, ~PSR_T);
		aStr(e, 16, PLX_AT, CPSR);
		if (bl1) {
			goOn(c, (bl1->target + in->target) & ~3u, false);
		} else {
			aMov(e, 1, 0);
			aB(e, c->jc->dispatch);
		}
	} else if (bl1) {
		// Thumb's BL, second half: the target is known when the first half came just before.
		storeGuestImm(c, 14, (in->address + 2) | 1);
		goOn(c, bl1->target + in->target, true);
	} else {
		aAddImm(e, 0, hostReg[14], (int32_t) in->target, 16);
		storeGuestImm(c, 14, (in->address + 2) | 1);
		jumpW0(c);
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
		aMovImm64(e, 16, (uint64_t) (uintptr_t) &block->idle.valid);
		aStrb(e, ZR, 16, 0);
	}
	// All of it runs, or, with fewer instructions left, none. (This first instruction is what a branch to leave replaces)
	c->loop = block->guard = e->p;
	aDpImm(e, A_SUBS_IMM, ZR, LEFT, (unsigned) count);
	addStub(c, aBcond(e, C_LT, NULL), r15, c->jc->rest, 0);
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
		switch (in->kind) {
		case I_ALU:
			if ((compiled = aluCompiles(in))) {
				emitAlu(c, in);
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
			}
			break;
		case I_MULL:
			if ((compiled = mullCompiles(in))) {
				emitMull(c, in);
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
			}
			break;
		case I_MRS:
			if ((compiled = in->rd != 15)) {
				emitMrs(c, in);
			}
			break;
		case I_COPROC:
			// (nothing to do for the caches)
			compiled = cacheOp(core, in);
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
			break;
		case I_BL1: {
			uint8_t* const skip = condSkip(c, in->cond);
			storeGuestImm(c, 14, in->target);
			if (skip) {
				patchHere(e, skip);
			}
			bl1 = in;
			break;
		}
		default:
			compiled = false;
			break;
		}
		if (!compiled) {
			uint8_t* const done = in->kind == I_MSR ? emitQuickMsr(c, in, i == count - 1) : NULL;
			ended = emitInterpret(c, in);
			if (done) {
				patchHere(e, done);
				ended = false;
			}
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
				aMovImm(e, 16, s->r15);
				aStr(e, 16, PLX_AT, regOffset(15));
				aB(e, s->to);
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
	aMovImm(e, 16, r15);
	aStr(e, 16, PLX_AT, regOffset(15));
	aB(e, c->jc->look);
	if (e->p > e->end) {
		jit->siteCount = siteCount;
		return false;
	}
	flushCode(e->start, e->p);
	jit->codeNext = (uint8_t*) (((uintptr_t) e->p + 15) & ~(uintptr_t) 15);
	return true;
}
