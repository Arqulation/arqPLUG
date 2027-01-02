/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../cmjit-internal.h"
#include "a64/emit.h"
#include "codemem.h"

#include <string.h>

// Register use in generated code:
//   x19  the machine (struct GpArm)    w20  instructions left (m->left)
//   w21  guest NZCV in bits 31-28, as in the CPSR, the other bits clear
//   w22-w29  guest r0-r7               w9-w15  guest r8-r14
//   x7   the segments of the address space
//   w0-w6, w8, w16, w17  scratch; memory routines take the address in w0 and a store's value in w1, return a load in w0, and
//   change only w0, w8, w16, w17 and x30
// r15 stays in the CPU's struct. Blocks run on enter's frame and reach the shared routines with BL and B. A routine that
// can't do an access goes to bail, which leaves with its return address: cmjit.c finds the instruction by that, and the
// interpreter runs it, so nothing may have changed yet by then that the instruction changes. The host's own flags stay the
// guest's from one instruction to the next as long as nothing else sets them (struct Compiler, host)

static const int8_t hostReg[15] = { 22, 23, 24, 25, 26, 27, 28, 29, 9, 10, 11, 12, 13, 14, 15 };

enum {
	GP_AT = 19,
	LEFT = 20,
	FLAGS = 21,
	SEGMENTS = 7,
	LR = 30,
	PSR_NZCV = 0xf0000000u,
	BIT_N = 31,
	BIT_Z = 30,
	BIT_C = 29,
	BIT_V = 28,
};

enum { CPSR = offsetof(struct GpArm, s.cpu) + offsetof(struct GpArmCpu, cpsr) };
enum { CC_EXCEPTION = 32 };   // (addresses from 0xFFFFFFE0 on end an exception)

static uint32_t regOffset(int r) { return (uint32_t) (offsetof(struct GpArm, s.cpu) + offsetof(struct GpArmCpu, r) + 4 * (size_t) r); }

static void flushCode(void* start, void* end) {
	codeMemFlush((char*) start, (char*) end);
}

void cmBackendPatchJump(uint8_t* site, const void* target) {
	codeMemWrite();
	uint32_t const jump = 0x14000000;
	memcpy(site, &jump, 4);
	patchBranch(site, target);
	flushCode(site, site + 4);
	codeMemRun();
}

static uint8_t* cbzX(struct Emitter* e, int rt, const void* target) {
	uint8_t* site = emitSite(e, 0xB4000000 | rt);
	if (target && site + 4 <= e->end) patchBranch(site, target);
	return site;
}

static void ldrLiteral(struct Emitter* e, int rt, const uint64_t* literal) {
	int64_t offset = ((const uint8_t*) literal - e->p) / 4;
	emit32(e, 0x58000000 | ((uint32_t) offset & 0x7FFFF) << 5 | rt);
}

// Shared routines

static void emitSpill(struct Emitter* e) {   // changes w16 and w17
	aAddImmX(e, 16, GP_AT, regOffset(0));
	for (int r = 0; r < 14; r += 2) aStpW(e, hostReg[r], hostReg[r + 1], 16, 4 * r);
	aStr(e, hostReg[14], 16, 56);
	aStr(e, LEFT, GP_AT, offsetof(struct GpArm, left));
	aLdr(e, 17, GP_AT, CPSR);
	aLogicImm(e, A_AND_IMM, 17, 17, ~PSR_NZCV);
	aDp(e, A_ORR, 17, 17, FLAGS, S_LSL, 0);
	aStr(e, 17, GP_AT, CPSR);
	aRet(e);
}

static void emitReload(struct Emitter* e, const uint64_t* segments) {
	aAddImmX(e, 16, GP_AT, regOffset(0));
	for (int r = 0; r < 14; r += 2) aLdpW(e, hostReg[r], hostReg[r + 1], 16, 4 * r);
	aLdr(e, hostReg[14], 16, 56);
	aLdr(e, LEFT, GP_AT, offsetof(struct GpArm, left));
	ldrLiteral(e, SEGMENTS, segments);
	aLdr(e, 17, GP_AT, CPSR);
	aLogicImm(e, A_AND_IMM, FLAGS, 17, PSR_NZCV);
	aRet(e);
}

static void emitEnter(struct Emitter* e, const struct CmJit* j) {
	aPush(e, 29, LR, 96);
	aStp(e, 19, 20, 16);
	aStp(e, 21, 22, 32);
	aStp(e, 23, 24, 48);
	aStp(e, 25, 26, 64);
	aStp(e, 27, 28, 80);
	aMovX(e, GP_AT, 0);
	aBl(e, j->reload);
	aBr(e, 1);
}

static void emitExits(struct Emitter* e, struct CmJit* j) {
	j->look = e->p;
	aMovImm(e, 0, EXIT_LOOK);
	uint8_t* const look = aB(e, NULL);
	j->rest = e->p;
	aMovImm(e, 0, EXIT_REST);
	uint8_t* const rest = aB(e, NULL);
	j->bail = e->p;
	aStrX(e, LR, GP_AT, offsetof(struct GpArm, jitSite));
	aMovImm(e, 0, EXIT_SITE);
	patchHere(e, look);
	patchHere(e, rest);
	aBl(e, j->spill);
	aLdp(e, 19, 20, 16);
	aLdp(e, 21, 22, 32);
	aLdp(e, 23, 24, 48);
	aLdp(e, 25, 26, 64);
	aLdp(e, 27, 28, 80);
	aPop(e, 29, LR, 96);
	aRet(e);
}

// Goes to the block of the address in w1, or leaves with r15 at it
static void emitDispatch(struct Emitter* e, const struct CmJit* j, const uint64_t* entries) {
	aUbfx(e, 16, 1, 1, JIT_TABLE_BITS);
	ldrLiteral(e, 17, entries);
	aDp(e, A_ADD | W64, 17, 17, 16, S_LSL, 4);
	aLdr(e, 16, 17, offsetof(struct JitEntry, key));
	aDp(e, A_SUB, 16, 16, 1, S_LSL, 0);
	uint8_t* const miss = aCbnz(e, 16, NULL);
	aLdrX(e, 16, 17, offsetof(struct JitEntry, entry));
	aBr(e, 16);
	patchHere(e, miss);
	aStr(e, 1, GP_AT, regOffset(15));
	aB(e, j->look);
}

// x16 = the segment of the address in w0
static void emitSegment(struct Emitter* e) {
	aLsrImm(e, 16, 0, 16);
	aDp(e, A_ADD | W64, 16, SEGMENTS, 16, S_LSL, 4);
}

// Leaves if a store at w0 is in a line with code; x17 = the segment's lines
static void emitLineCheck(struct Emitter* e, const struct CmJit* j) {
	aLsrImm(e, 8, 0, 8);
	aLdst(e, L_LDRB, 17, 17, 8, L_UXTW);
	aCbnz(e, 17, j->bail);
}

static void emitMemRoutine(struct Emitter* e, const struct CmJit* j, int kind) {
	static const uint32_t ops[MEM_KINDS] = { L_LDR, L_LDRH, L_LDRB, L_LDRSB, L_LDRSH, L_STR, L_STRH, L_STRB };
	int const size = accessSize(kind);
	bool const store = isStore(kind);
	uint8_t* odd = NULL;
	emitSegment(e);
	if (store) emit32(e, 0xA9400000 | 17 << 10 | 16 << 5 | 16);   // LDP x16, x17, [x16]
	else aLdrX(e, 16, 16, 0);
	cbzX(e, 16, j->bail);
	if (size > 1) {
		aLogicImm(e, A_AND_IMM, 8, 0, (uint32_t) size - 1);
		odd = aCbnz(e, 8, NULL);
	}
	uint8_t* const even = e->p;
	if (store) emitLineCheck(e, j);
	aLdst(e, ops[kind], store ? 1 : 0, 16, 0, L_UXTW);
	aRet(e);
	if (odd) {   // an odd address: not across segments, nor a store across lines
		patchHere(e, odd);
		aUbfx(e, 8, 0, 0, store ? 8 : 16);
		aDpImm(e, A_ADD_IMM, 8, 8, (unsigned) size - 1);
		aLsrImm(e, 8, 8, store ? 8 : 16);
		aCbnz(e, 8, j->bail);
		aB(e, even);
	}
}

// x0 = the host's address of the words from w0 to w1
static void emitProbe(struct Emitter* e, const struct CmJit* j, bool write) {
	aDp(e, A_EOR, 16, 0, 1, S_LSL, 0);
	aLsrImm(e, 16, 16, 16);
	aCbnz(e, 16, j->bail);
	emitSegment(e);
	emit32(e, 0xA9400000 | 17 << 10 | 16 << 5 | 16);   // LDP x16, x17, [x16]
	cbzX(e, 16, j->bail);
	if (write) {
		aMovX(e, 6, 17);
		emitLineCheck(e, j);
		aLsrImm(e, 8, 1, 8);
		aLdst(e, L_LDRB, 17, 6, 8, L_UXTW);
		aCbnz(e, 17, j->bail);
	}
	aUbfx(e, 0, 0, 0, 32);
	aDp(e, A_ADD | W64, 0, 0, 16, S_LSL, 0);
	aRet(e);
}

// w0 shifted by the low byte of w1, into w1 with the carry in w17; changes w0, w1, w16 and w17
static void emitShiftRoutine(struct Emitter* e, int type) {
	aLogicImm(e, A_AND_IMM, 1, 1, 0xFF);
	uint8_t* const zero = aCbz(e, 1, NULL);
	if (type == SHIFT_ROR) {
		aDp(e, A_RORV, 1, 0, 1, 0, 0);
		aLsrImm(e, 17, 1, 31);
		aRet(e);
	} else {
		aLsrImm(e, 16, 1, 5);
		uint8_t* const far = aCbnz(e, 16, NULL);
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
			aDpImm(e, A_SUB_IMM, 16, 1, 32);
			uint8_t* const exactly = aCbz(e, 16, NULL);
			aMov(e, 17, ZR);
			aMov(e, 1, ZR);
			aRet(e);
			patchHere(e, exactly);
			if (type == SHIFT_LSL) aLogicImm(e, A_AND_IMM, 17, 0, 1);
			else aLsrImm(e, 17, 0, 31);
			aMov(e, 1, ZR);
			aRet(e);
		}
	}
	patchHere(e, zero);
	aUbfx(e, 17, FLAGS, BIT_C, 1);
	aMov(e, 1, 0);
	aRet(e);
}

static uint8_t* routine(struct Emitter* e, const char* name) {
	static uint8_t* start;
	static const char* last;
	if (last) cmJitName(start, e->p, last);
	while ((uintptr_t) e->p & 15) emit32(e, 0xD503201F);
	last = name;
	return start = e->p;
}

bool cmBackendInit(struct CmJit* j) {
	struct Emitter emitter = { .start = j->code, .p = j->code, .end = j->codeEnd };
	struct Emitter* const e = &emitter;
	static const char* const memNames[MEM_KINDS] = { "load32", "load16", "load8", "loads8", "loads16", "store32", "store16", "store8" };
	const uint64_t* const literals = (const uint64_t*) (void*) e->p;
	uint64_t const values[2] = { (uint64_t) (uintptr_t) j->entries, (uint64_t) (uintptr_t) j->segments };
	for (int i = 0; i < 2; i++) {
		emit32(e, (uint32_t) values[i]);
		emit32(e, (uint32_t) (values[i] >> 32));
	}
	j->spill = routine(e, "spill");
	emitSpill(e);
	j->reload = routine(e, "reload");
	emitReload(e, &literals[1]);
	routine(e, "exits");
	emitExits(e, j);
	j->dispatch = routine(e, "dispatch");
	emitDispatch(e, j, &literals[0]);
	for (int kind = 0; kind < MEM_KINDS; kind++) {
		j->mem[kind] = routine(e, memNames[kind]);
		emitMemRoutine(e, j, kind);
	}
	for (int write = 0; write < 2; write++) {
		j->probe[write] = routine(e, "probe");
		emitProbe(e, j, write);
	}
	for (int type = 0; type < 4; type++) {
		j->shift[type] = routine(e, "shift");
		emitShiftRoutine(e, type);
	}
	uint8_t* const enter = routine(e, "enter");
	emitEnter(e, j);
	routine(e, NULL);
	if (e->p > e->end) return false;
	j->enter = (uint32_t (*)(struct GpArm*, const uint8_t*)) (void*) enter;
	flushCode(j->code, e->p);
	j->codeStart = e->p;
	return true;
}

// Compiling a block

enum { MAX_STUBS = 2 * MAX_INSTS + 8 };

struct Compiler {
	struct Emitter e;
	struct CmJit* j;
	struct Block* block;
	// Instructions not yet taken off those left, the one being compiled with them
	int pending;
	bool live;
	// The flags the host's own have as the guest's, and a count of the times that changed
	int host;
	unsigned hostChanges;
	// Branches to cold code: to set r15 and go on to a shared routine, or, without one, to bail for an instruction
	struct Stub {
		uint8_t* site;
		uint32_t r15;
		uint8_t* to;
		const struct CmInst* in;
		int before;
	} stubs[MAX_STUBS];
	int stubCount;
	struct JitLink* links;
	int* linkCount;
};

static void addStub(struct Compiler* c, struct Stub stub) {
	if (c->stubCount < MAX_STUBS) c->stubs[c->stubCount++] = stub;
	else c->e.p = c->e.end + 4;   // the block is thrown away
}

static void hostFlags(struct Compiler* c, int have) {
	c->host = have;
	c->hostChanges++;
}

static void takeOff(struct Compiler* c) {   // for a way out that isn't always taken
	if (c->pending) aDpImm(&c->e, A_SUB_IMM, LEFT, LEFT, (unsigned) c->pending);
}

static void flush(struct Compiler* c) {
	takeOff(c);
	c->pending = 0;
}

static void call(struct Compiler* c, const struct CmInst* in, const uint8_t* to) {   // a routine that may bail
	aBl(&c->e, to);
	cmJitAddSite(c->j, c->e.p, in, (unsigned) c->pending - 1);
}

static void bailIf(struct Compiler* c, const struct CmInst* in, uint8_t* site) {
	addStub(c, (struct Stub) { .site = site, .in = in, .before = c->pending - 1 });
}

// Skips the instruction when its condition fails: returns the branch to patch, or NULL
static uint8_t* condSkip(struct Compiler* c, int cond) {
	struct Emitter* const e = &c->e;
	if (cond >= COND_AL) return NULL;
	int const reads = cmCondReads(cond);
	if ((c->host & reads) == reads) return aBcond(e, cond ^ 1, NULL);
	if (cond < 8) {
		static const int bit[4] = { BIT_Z, BIT_C, BIT_N, BIT_V };
		return cond & 1 ? aTbnz(e, FLAGS, bit[cond >> 1], NULL) : aTbz(e, FLAGS, bit[cond >> 1], NULL);
	}
	aMsrNzcv(e, FLAGS);
	hostFlags(c, F_ALL);
	return aBcond(e, cond ^ 1, NULL);
}

static void carryIn(struct Compiler* c) {   // the host's carry
	if (c->host & F_C) return;
	aMsrNzcv(&c->e, FLAGS);
	hostFlags(c, F_ALL);
}

// N and Z of the host into FLAGS, C as the shifter left it (in w17 for CARRY_REG), V kept
static void logicalFlags(struct Compiler* c, int carry) {
	struct Emitter* const e = &c->e;
	aMrsNzcv(e, 16);
	aLsrImm(e, 16, 16, BIT_Z);
	aBfi(e, FLAGS, 16, BIT_Z, 2);
	if (carry == CARRY_0) aBfi(e, FLAGS, ZR, BIT_C, 1);
	else if (carry == CARRY_1) aLogicImm(e, A_ORR_IMM, FLAGS, FLAGS, 1u << BIT_C);
	else if (carry == CARRY_REG) aBfi(e, FLAGS, 17, BIT_C, 1);
	hostFlags(c, F_N | F_Z);
}

static void resultFlags(struct Compiler* c, int result, int carry) {
	aDp(&c->e, A_ANDS, ZR, result, result, S_LSL, 0);
	logicalFlags(c, carry);
}

struct Operand2 {
	int reg, shift;
	unsigned amount;
};

// A register shifted by a constant: into w1 when the operation can't take the shift, with its carry in w17 when wanted
static struct Operand2 shifter(struct Compiler* c, const struct CmInst* in, bool wantCarry, bool shiftable, bool rorable) {
	struct Emitter* const e = &c->e;
	int const m = hostReg[in->rm];
	unsigned const a = in->amount;
	struct Operand2 const done = { 1, S_LSL, 0 };
	switch (in->type) {
	case SHIFT_LSL:
		if (a && wantCarry) aUbfx(e, 17, m, 32 - a, 1);
		if (!a || shiftable) return (struct Operand2) { m, S_LSL, a };
		aLslImm(e, 1, m, a);
		return done;
	case SHIFT_LSR:
		if (wantCarry) aUbfx(e, 17, m, a ? a - 1 : 31, 1);
		if (!a) return (struct Operand2) { ZR, S_LSL, 0 };
		if (shiftable) return (struct Operand2) { m, S_LSR, a };
		aLsrImm(e, 1, m, a);
		return done;
	case SHIFT_ASR:
		if (wantCarry) aUbfx(e, 17, m, a ? a - 1 : 31, 1);
		if (shiftable) return (struct Operand2) { m, S_ASR, a ? a : 31 };
		aAsrImm(e, 1, m, a ? a : 31);
		return done;
	default:
		if (!a) {   // RRX
			if (wantCarry) aUbfx(e, 17, m, 0, 1);
			aUbfx(e, 16, FLAGS, BIT_C, 1);
			aLsrImm(e, 1, m, 1);
			aBfi(e, 1, 16, 31, 1);
			return done;
		}
		if (wantCarry) aUbfx(e, 17, m, a - 1, 1);
		if (shiftable && rorable) return (struct Operand2) { m, S_ROR, a };
		aRorImm(e, 1, m, a);
		return done;
	}
}

static bool addable(uint32_t v) { return !(v >> 12) || (!(v & 0xFFF) && !(v >> 24)); }

static void emitAlu(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const op = in->op;
	bool const logical = op < OP_ADD, test = in->rd == 15;
	bool const s = in->flags && c->live;
	int const n = in->rn == 15 ? ZR : hostReg[in->rn];
	int d = test ? ZR : hostReg[in->rd];
	if (test && !s) return;
	if (in->isImm) {
		uint32_t const v = in->imm;
		if (!s && op == OP_ORR && n == ZR) {
			aMovImm(e, d, v);
			return;
		}
		if ((op == OP_ADD || op == OP_SUB) && addable(v)) {
			aDpImm(e, op == OP_ADD ? s ? A_ADDS_IMM : A_ADD_IMM : s ? A_SUBS_IMM : A_SUB_IMM, d, n, v);
			if (s) {
				aMrsNzcv(e, FLAGS);
				hostFlags(c, F_ALL);
			}
			return;
		}
		if (logical && n != ZR && op != OP_ORN) {
			uint32_t const w = op == OP_BIC ? ~v : v;
			uint32_t const code = op == OP_ORR ? A_ORR_IMM : op == OP_EOR ? A_EOR_IMM : s ? A_ANDS_IMM : A_AND_IMM;
			int const to = test && code != A_ANDS_IMM ? 0 : d;
			if (aLogicImm(e, code, to, n, w)) {
				if (s && code != A_ANDS_IMM) resultFlags(c, to, in->carry);
				else if (s) logicalFlags(c, in->carry);
				return;
			}
		}
	}
	struct Operand2 m = { 1, S_LSL, 0 };
	bool const withCarry = op == OP_ADC || op == OP_SBC;
	if (!in->isImm) m = shifter(c, in, s && logical && in->carry == CARRY_REG, !withCarry && op != OP_RSB, logical);
	else if (in->imm) aMovImm(e, 1, in->imm);
	else m.reg = ZR;
	if (withCarry) carryIn(c);
	switch (op) {
	case OP_AND: aDp(e, s ? A_ANDS : A_AND, d, n, m.reg, m.shift, m.amount); break;
	case OP_BIC: aDp(e, s ? A_BICS : A_BIC, d, n, m.reg, m.shift, m.amount); break;
	case OP_ORR: aDp(e, A_ORR, test ? d = 0 : d, n, m.reg, m.shift, m.amount); break;
	case OP_ORN: aDp(e, A_ORN, test ? d = 0 : d, n, m.reg, m.shift, m.amount); break;
	case OP_EOR: aDp(e, A_EOR, test ? d = 0 : d, n, m.reg, m.shift, m.amount); break;
	case OP_ADD: aDp(e, s ? A_ADDS : A_ADD, d, n, m.reg, m.shift, m.amount); break;
	case OP_SUB: aDp(e, s ? A_SUBS : A_SUB, d, n, m.reg, m.shift, m.amount); break;
	case OP_RSB: aDp(e, s ? A_SUBS : A_SUB, d, m.reg, n, S_LSL, 0); break;
	case OP_ADC: aDp(e, s ? A_ADCS : A_ADC, d, n, m.reg, S_LSL, 0); break;
	default: aDp(e, s ? A_SBCS : A_SBC, d, n, m.reg, S_LSL, 0); break;
	}
	if (!s) return;
	if (!logical) {
		aMrsNzcv(e, FLAGS);
		hostFlags(c, F_ALL);
	} else if (op == OP_AND || op == OP_BIC) {
		logicalFlags(c, in->carry);
	} else {
		resultFlags(c, d, in->carry);
	}
}

static void emitShift(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const d = hostReg[in->rd];
	if (in->type == SHIFT_ROR && !(in->flags && c->live)) {
		aDp(e, A_RORV, d, hostReg[in->rn], hostReg[in->rm], 0, 0);
		return;
	}
	aMov(e, 0, hostReg[in->rn]);
	aMov(e, 1, hostReg[in->rm]);
	aBl(e, c->j->shift[in->type]);
	aMov(e, d, 1);
	if (in->flags && c->live) resultFlags(c, d, CARRY_REG);
}

// Rd = w0 + Ra, setting Q when the sum overflows
static void addSettingQ(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	aDp(e, A_ADDS, hostReg[in->rd], 0, hostReg[in->ra], S_LSL, 0);
	aCset(e, 1, C_VS);
	hostFlags(c, 0);
	aLdr(e, 16, GP_AT, CPSR);
	aDp(e, A_ORR, 16, 16, 1, S_LSL, 27);
	aStr(e, 16, GP_AT, CPSR);
}

static void half(struct Emitter* e, int rd, int rn, bool top) {
	if (top) aAsrImm(e, rd, rn, 16);
	else aSxth(e, rd, rn);
}

static void emitHalves(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	half(e, 1, hostReg[in->rm], in->type & 1);
	if (in->op) {
		aSmull(e, 0, hostReg[in->rn], 1);
		aAsrImmX(e, 0, 0, 16);
	} else {
		half(e, 0, hostReg[in->rn], in->type & 2);
		aMadd(e, 0, 0, 1, ZR);
	}
	if (in->ra == 15) aMov(e, hostReg[in->rd], 0);
	else addSettingQ(c, in);
}

static void emitHigh(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	aSmull(e, 0, hostReg[in->rn], hostReg[in->rm]);
	if (in->ra != 15 || in->minus) {
		aMov(e, 1, hostReg[in->ra]);
		aLslImmX(e, 1, 1, 32);
		if (in->minus) aDp(e, A_SUB | W64, 0, 1, 0, S_LSL, 0);
		else aDp(e, A_ADD | W64, 0, 0, 1, S_LSL, 0);
	}
	if (in->op) {
		aMovImm(e, 1, 0x80000000u);
		aDp(e, A_ADD | W64, 0, 0, 1, S_LSL, 0);
	}
	aLsrImmX(e, 0, 0, 32);
	aMov(e, hostReg[in->rd], 0);
}

static void emitLong(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	if (in->sign) aSmull(e, 0, hostReg[in->rn], hostReg[in->rm]);
	else aUmull(e, 0, hostReg[in->rn], hostReg[in->rm]);
	if (in->load) {
		aMov(e, 16, hostReg[in->ra]);
		aDp(e, A_ORR | W64, 16, 16, hostReg[in->rd], S_LSL, 32);
		aDp(e, A_ADD | W64, 0, 0, 16, S_LSL, 0);
	}
	aLsrImmX(e, 1, 0, 32);
	aMov(e, hostReg[in->ra], 0);
	aMov(e, hostReg[in->rd], 1);
}

static void emitExtend(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const d = hostReg[in->rd];
	int m = hostReg[in->rm];
	int const to = in->rn == 15 ? d : 1;
	if (in->size == 3) {   // both halves' low bytes
		if (in->amount) aRorImm(e, 1, m, in->amount), m = 1;
		aLogicImm(e, A_AND_IMM, d, m, 0x00FF00FF);
		return;
	}
	if (in->amount) aRorImm(e, 1, m, in->amount), m = 1;
	if (in->size == 2) in->sign ? aSxth(e, to, m) : aUxth(e, to, m);
	else if (in->sign) aSxtb(e, to, m);
	else aUbfx(e, to, m, 0, 8);
	if (in->rn != 15) aDp(e, A_ADD, d, hostReg[in->rn], 1, S_LSL, 0);
}

static void emitTurn(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const d = hostReg[in->rd], m = hostReg[in->rm];
	switch (in->op) {
	case 0: aRev(e, d, m); break;
	case 1: aRev16(e, d, m); break;
	case 2: emit32(e, 0x5AC00000 | (uint32_t) m << 5 | (uint32_t) d); break;   // RBIT
	default:
		aRev16(e, d, m);
		aSxth(e, d, d);
		break;
	}
}

static void emitPack(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	struct Operand2 const m = shifter(c, in, false, false, false);
	aMov(e, 0, m.reg);
	if (in->type == SHIFT_LSL) aBfi(e, 0, hostReg[in->rn], 0, 16);   // the top of the operand, the bottom of rn
	else aLsrImm(e, 1, hostReg[in->rn], 16), aBfi(e, 0, 1, 16, 16);
	aMov(e, hostReg[in->rd], 0);
}

static void emitLimit(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const n = hostReg[in->rn];
	if (!in->amount) aMov(e, 0, n);
	else if (in->type == SHIFT_ASR) aAsrImm(e, 0, n, in->amount);
	else aLslImm(e, 0, n, in->amount);
	aMovImm(e, 1, in->list);
	aMovImm(e, 2, in->imm);
	aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
	aCsel(e, 1, 1, 0, C_GT);
	aDp(e, A_SUBS, ZR, 1, 2, S_LSL, 0);
	aCsel(e, 1, 2, 1, C_LT);
	aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
	aCset(e, 0, C_NE);
	hostFlags(c, 0);
	aLdr(e, 16, GP_AT, CPSR);
	aDp(e, A_ORR, 16, 16, 0, S_LSL, 27);
	aStr(e, 16, GP_AT, CPSR);
	aMov(e, hostReg[in->rd], 1);
}

// To the address in w0; when not whatever it is (check), one that ends an exception is the interpreter's
static void checkGo(struct Compiler* c, const struct CmInst* in, int reg) {
	aDpImm(&c->e, A_ADDS_IMM, ZR, reg, CC_EXCEPTION);
	hostFlags(c, 0);
	bailIf(c, in, aBcond(&c->e, C_HS, NULL));
}

static void jump(struct Compiler* c, int reg) {
	aLogicImm(&c->e, A_AND_IMM, 1, reg, ~1u);
	takeOff(c);
	aB(&c->e, c->j->dispatch);
}

static void emitMem(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	bool const jumps = in->load && in->rd == 15;
	int const moved = in->back ? 2 : 0;
	if (in->rn == 15) {
		uint8_t* const base = c->j->segments[in->imm >> 16].host;
		if (base && !jumps && (in->imm & 0xFFFF) + in->size <= 0x10000) {   // beside the code
			static const uint32_t ops[5] = { L_LDR, L_LDRH, L_LDRB, L_LDRSB, L_LDRSH };
			aMovImm64(e, 16, (uint64_t) ((uintptr_t) base + in->imm));
			aLdst(e, ops[memKind(in)], hostReg[in->rd], 16, ZR, L_UXTW);
			return;
		}
		aMovImm(e, 0, in->imm);
	} else {
		int const n = hostReg[in->rn];
		if (!in->isImm) {
			aDp(e, A_ADD, 0, n, hostReg[in->rm], S_LSL, in->amount);
		} else if (in->before) {
			aAddImm(e, moved, n, (int32_t) in->imm, 16);
			if (moved) aMov(e, 0, moved);
		} else {
			if (moved) aAddImm(e, moved, n, (int32_t) in->imm, 16);
			aMov(e, 0, n);
		}
	}
	if (!in->load) aMov(e, 1, hostReg[in->rd]);
	call(c, in, c->j->mem[memKind(in)]);
	if (jumps) checkGo(c, in, 0);
	if (in->back) aMov(e, hostReg[in->rn], 2);
	if (jumps) jump(c, 0);
	else if (in->load) aMov(e, hostReg[in->rd], 0);
}

static void emitPair(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const n = hostReg[in->rn];
	aAddImm(e, 2, n, (int32_t) in->imm, 16);
	aLogicImm(e, A_AND_IMM, 0, in->before ? 2 : n, ~3u);
	aDpImm(e, A_ADD_IMM, 1, 0, 4);
	call(c, in, c->j->probe[!in->load]);
	if (in->load) aLdpW(e, 3, 4, 0, 0);
	else aStpW(e, hostReg[in->ra], hostReg[in->rd], 0, 0);
	if (in->back) aMov(e, n, 2);
	if (in->load) {
		aMov(e, hostReg[in->ra], 3);
		aMov(e, hostReg[in->rd], 4);
	}
}

static void emitMany(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const n = hostReg[in->rn], count = __builtin_popcount(in->list);
	int regs[16], words = 0;
	for (int i = 0; i < 16; i++) if (in->list >> i & 1) regs[words++] = i == 15 ? 3 : hostReg[i];
	aAddImm(e, 0, n, (int32_t) in->imm, 16);
	aLogicImm(e, A_AND_IMM, 0, 0, ~3u);
	aAddImm(e, 1, 0, 4 * (count - 1), 16);
	call(c, in, c->j->probe[!in->load]);
	if (in->load && in->list >> 15) {   // (the last word)
		aLdr(e, 3, 0, 4 * (unsigned) (count - 1));
		checkGo(c, in, 3);
		words--;
	}
	int k = 0;
	for (; k + 1 < words; k += 2) {
		if (in->load) aLdpW(e, regs[k], regs[k + 1], 0, 4 * k);
		else aStpW(e, regs[k], regs[k + 1], 0, 4 * k);
	}
	if (k < words) {
		if (in->load) aLdr(e, regs[k], 0, 4 * (unsigned) k);
		else aStr(e, regs[k], 0, 4 * (unsigned) k);
	}
	if (in->back && !(in->load && (in->list >> in->rn & 1))) aAddImm(e, n, n, 4 * in->words, 16);
	if (in->load && in->list >> 15) jump(c, 3);
}

// Goes on to the block at target
static void goOn(struct Compiler* c, uint32_t target) {
	uint8_t* const site = aB(&c->e, NULL);
	addStub(c, (struct Stub) { .site = site, .r15 = target, .to = c->j->look });
	if (*c->linkCount < MAX_LINKS) c->links[(*c->linkCount)++] = (struct JitLink) { target, site };
}

static void emitTable(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	uint32_t const here = in->at + 4;
	if (in->rn == 15) aMovImm(e, 0, here);
	aDp(e, A_ADD, 0, in->rn == 15 ? 0 : hostReg[in->rn], hostReg[in->rm], S_LSL, in->size - 1u);
	call(c, in, c->j->mem[in->size == 2 ? MEM_LOAD16 : MEM_LOAD8]);
	aMovImm(e, 1, here);
	aDp(e, A_ADD, 1, 1, 0, S_LSL, 1);
	takeOff(c);
	aB(e, c->j->dispatch);
}

static void emitInst(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const d = in->rd < 15 ? hostReg[in->rd] : ZR, n = in->rn < 15 ? hostReg[in->rn] : ZR, m = in->rm < 15 ? hostReg[in->rm] : ZR, a = in->ra < 15 ? hostReg[in->ra] : ZR;
	switch (in->kind) {
	case K_NOP: break;
	case K_ALU: emitAlu(c, in); break;
	case K_SHIFT: emitShift(c, in); break;
	case K_MUL:
		if (in->minus) emit32(e, 0x1B008000 | (uint32_t) m << 16 | (uint32_t) a << 10 | (uint32_t) n << 5 | (uint32_t) d);   // MSUB
		else aMadd(e, d, n, m, a);
		if (in->flags && c->live) resultFlags(c, d, CARRY_SAME);
		break;
	case K_HIGH: emitHigh(c, in); break;
	case K_HALVES: emitHalves(c, in); break;
	case K_LONG: emitLong(c, in); break;
	case K_DIVIDE: emit32(e, (in->sign ? 0x1AC00C00 : 0x1AC00800) | (uint32_t) m << 16 | (uint32_t) n << 5 | (uint32_t) d); break;
	case K_EXTEND: emitExtend(c, in); break;
	case K_PACK: emitPack(c, in); break;
	case K_FIELD:
		if (in->sign) emit32(e, 0x13000000 | (uint32_t) in->amount << 16 | (in->amount + in->imm - 1) << 10 | (uint32_t) n << 5 | (uint32_t) d);
		else aUbfx(e, d, n, in->amount, in->imm);
		break;
	case K_INSERT: aBfi(e, d, n, in->amount, in->imm); break;
	case K_TOP: emit32(e, 0x72A00000 | in->imm << 5 | (uint32_t) d); break;
	case K_ZEROS: aClz(e, d, m); break;
	case K_TURN: emitTurn(c, in); break;
	case K_LIMIT: emitLimit(c, in); break;
	case K_MEM: emitMem(c, in); break;
	case K_PAIR: emitPair(c, in); break;
	case K_MANY: emitMany(c, in); break;
	case K_BRANCH:
		if (in->link) aMovImm(e, hostReg[14], cmNext(in) | 1);
		takeOff(c);
		goOn(c, in->imm);
		break;
	case K_ZERO: {
		flush(c);
		uint8_t* const no = in->op ? aCbz(e, n, NULL) : aCbnz(e, n, NULL);
		goOn(c, in->imm);
		patchHere(e, no);
		break;
	}
	case K_GO:
		checkGo(c, in, m);
		aMov(e, 0, m);
		if (in->link) aMovImm(e, hostReg[14], cmNext(in) | 1);
		jump(c, 0);
		break;
	case K_JUMP: jump(c, m); break;
	case K_TABLE: emitTable(c, in); break;
	default: call(c, in, c->j->bail); break;
	}
}

bool cmBackendCompile(struct CmJit* j, struct Block* block, const struct CmInst* insts, const bool* live, struct JitLink* links, int* linkCount) {
	struct Compiler compiler = { .j = j, .block = block, .links = links, .linkCount = linkCount };
	struct Compiler* const c = &compiler;
	struct Emitter* const e = &c->e;
	int const count = block->count;
	uint32_t const siteCount = j->siteCount;
	e->start = e->p = j->codeNext;
	e->end = j->codeNext + BLOCK_ROOM;
	*linkCount = 0;
	// All of it runs, or, with fewer instructions left, none. (This first instruction is what a branch to leave replaces)
	block->entry = block->guard = e->p;
	aDpImm(e, A_SUBS_IMM, ZR, LEFT, (unsigned) count);
	addStub(c, (struct Stub) { .site = aBcond(e, C_LT, NULL), .r15 = block->key, .to = j->rest });
	for (int i = 0; i < count; i++) {
		const struct CmInst* const in = &insts[i];
		c->pending++;
		c->live = live[i];
		uint8_t* const skip = condSkip(c, in->cond);
		unsigned const changes = c->hostChanges;
		emitInst(c, in);
		if (skip) {
			patchHere(e, skip);
			if (c->hostChanges != changes) c->host = 0;
		}
	}
	flush(c);
	goOn(c, cmNext(&insts[count - 1]));
	// Cold code: the stubs, one for each place and routine
	for (int i = 0; i < c->stubCount; i++) {
		struct Stub* const s = &c->stubs[i];
		uint8_t* const site = s->site;
		int k = 0;
		while (k < i && (c->stubs[k].r15 != s->r15 || c->stubs[k].to != s->to || c->stubs[k].in != s->in)) k++;
		if (k < i) {
			s->site = c->stubs[k].site;
		} else {
			s->site = e->p;
			if (s->to) {
				aMovImm(e, 16, s->r15);
				aStr(e, 16, GP_AT, regOffset(15));
				aB(e, s->to);
			} else {
				aBl(e, j->bail);
				cmJitAddSite(j, e->p, s->in, (unsigned) s->before);
			}
		}
		if (e->p <= e->end) patchBranch(site, s->site);
	}
	block->leave = e->p;
	aMovImm(e, 16, block->key);
	aStr(e, 16, GP_AT, regOffset(15));
	aB(e, j->look);
	if (e->p > e->end) {
		j->siteCount = siteCount;
		return false;
	}
	flushCode(e->start, e->p);
	j->codeNext = (uint8_t*) (((uintptr_t) e->p + 15) & ~(uintptr_t) 15);
	return true;
}
