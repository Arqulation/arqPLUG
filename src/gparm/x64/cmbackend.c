/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../cmjit-internal.h"
#include "x64/emit.h"

#include <string.h>

// Register use in generated code:
//   r15  the machine (struct GpArm)     r14d  instructions left (m->left)
//   ebp  guest NZCV in lahf/seto form: N bit 15, Z bit 14, C bit 8 (ARM sense), V bit 0
//   rbx rsi rdi r8-r12  guest r0-r7     r13d  guest r13
//   rax rcx rdx  scratch; memory routines take the address in ecx and a store's value in edx, return a load in eax and change
//   only these three
// The other guest registers stay in the CPU's struct. A routine that can't do an access goes to bail, which leaves with its return
// address: cmjit.c finds the instruction by that, and the interpreter runs it, so nothing may have changed yet by then that the
// instruction changes. Right after an addition or subtraction the host's flags are the guest's too, its carry in ARM's sense
// (struct Compiler, host)

static const int8_t hostReg[16] = { RBX, RSI, RDI, R8, R9, R10, R11, R12, -1, -1, -1, -1, -1, R13, -1, -1 };

enum {
	GP_AT = R15,
	LEFT = R14,
	FLAGS = RBP,
	FX_N = 0x8000,
	FX_Z = 0x4000,
	FX_C = 0x100,
	FX_V = 1,
	FX_ALL = FX_N | FX_Z | FX_C | FX_V,
	FRAME = 8,
	PSR_NZCV_SHIFT = 28,
};

static struct Opnd at(size_t offset) { return M(GP_AT, (int32_t) offset); }
static struct Opnd regSlot(int r) { return at(offsetof(struct GpArm, s.cpu) + offsetof(struct GpArmCpu, r) + 4 * (size_t) r); }
#define CPSR at(offsetof(struct GpArm, s.cpu) + offsetof(struct GpArmCpu, cpsr))
// Below the stack's end, where signals leave 128 bytes alone
#define KEPT_VALUE M(RSP, -8)
#define KEPT_ADDRESS M(RSP, -16)

void cmBackendPatchJump(uint8_t* site, const void* target) {
	*site = 0xE9;
	patchRel32(site + 1, target);
}

// Shared routines

// The guest's registers and flags, and the instructions left; changes only rax. One multiplication moves N and Z up 16 bits, C up
// 21 and V up 28; the other copies land below bit 28 or past bit 31
static void emitSpill(struct Emitter* e) {
	for (int r = 0; r < 16; r++) if (hostReg[r] >= 0) xStore(e, 4, regSlot(r), hostReg[r]);
	xStore(e, 4, at(offsetof(struct GpArm, left)), LEFT);
	xMovRR(e, 4, RAX, FLAGS);
	xAluI(e, X_AND, 4, R(RAX), FX_ALL);
	emitOp1(e, 4, 0x69, RAX, R(RAX));
	e32(e, 1u << 16 | 1u << 21 | 1u << 28);
	xAluI(e, X_AND, 4, R(RAX), (int32_t) 0xF0000000);
	xAluI(e, X_AND, 4, CPSR, 0x0FFFFFFF);
	xAluRR(e, X_OR, 4, CPSR, RAX);
	xRet(e);
}

// The other way; NZCV shifted down to bits 3-0, then one multiplication puts N and Z 12 bits up, C 7 and V where it is
static void emitReload(struct Emitter* e) {
	for (int r = 0; r < 16; r++) if (hostReg[r] >= 0) xLoad(e, 4, hostReg[r], regSlot(r));
	xLoad(e, 4, LEFT, at(offsetof(struct GpArm, left)));
	xLoad(e, 4, RAX, CPSR);
	xShiftI(e, X_SHR, 4, R(RAX), PSR_NZCV_SHIFT);
	emitOp1(e, 4, 0x69, FLAGS, R(RAX));
	e32(e, 1u << 12 | 1u << 7 | 1);
	xAluI(e, X_AND, 4, R(FLAGS), FX_ALL);
	xRet(e);
}

static const int saved[] = { RBX, RBP, R12, R13, R14, R15 };

static void emitEnter(struct Emitter* e, const struct CmJit* j) {
	for (int i = 0; i < 6; i++) xPush(e, saved[i]);
	xAluI(e, X_SUB, 8, R(RSP), FRAME);
	xMovRR(e, 8, GP_AT, RDI);
	xMovRR(e, 8, RCX, RSI);
	xCall(e, j->reload);
	xJmpR(e, RCX);
}

static void emitExits(struct Emitter* e, struct CmJit* j) {
	j->look = e->p;
	xMovI(e, RCX, EXIT_LOOK);
	uint8_t* const look = xJmp(e, NULL);
	j->rest = e->p;
	xMovI(e, RCX, EXIT_REST);
	uint8_t* const rest = xJmp(e, NULL);
	j->bail = e->p;
	xPop(e, RAX);
	xStore(e, 8, at(offsetof(struct GpArm, jitSite)), RAX);
	xMovI(e, RCX, EXIT_SITE);
	patchHere(e, look);
	patchHere(e, rest);
	xCall(e, j->spill);
	xMovRR(e, 4, RAX, RCX);
	xAluI(e, X_ADD, 8, R(RSP), FRAME);
	for (int i = 5; i >= 0; i--) xPop(e, saved[i]);
	xRet(e);
}

// Goes to the block of the address in ecx, or leaves with r15 at it
static void emitDispatch(struct Emitter* e, const struct CmJit* j) {
	xMovRR(e, 4, RDX, RCX);
	xShiftI(e, X_SHR, 4, R(RDX), 1);
	xAluI(e, X_AND, 4, R(RDX), (1 << JIT_TABLE_BITS) - 1);
	xShiftI(e, X_SHL, 4, R(RDX), 4);
	xMovI64(e, RAX, (uint64_t) (uintptr_t) j->entries);
	xAluRM(e, X_CMP, 4, RCX, MI(RAX, RDX, 1, offsetof(struct JitEntry, key)));
	uint8_t* const miss = xJcc(e, CC_NE, NULL);
	xJmpM(e, MI(RAX, RDX, 1, offsetof(struct JitEntry, entry)));
	patchHere(e, miss);
	xStore(e, 4, regSlot(15), RCX);
	xJmp(e, j->look);
}

// rax = the host's memory for the segment of the address in ecx, and rdx its lines for a store; leaves when it isn't memory
static void emitSegment(struct Emitter* e, const struct CmJit* j, bool lines) {
	xMovRR(e, 4, RDX, RCX);
	xShiftI(e, X_SHR, 4, R(RDX), 16);
	xShiftI(e, X_SHL, 4, R(RDX), 4);
	xMovI64(e, RAX, (uint64_t) (uintptr_t) j->segments);
	if (lines) {
		xAluRR(e, X_ADD, 8, R(RAX), RDX);
		xLoad(e, 8, RDX, M(RAX, offsetof(struct JitSegment, lines)));
		xLoad(e, 8, RAX, M(RAX, offsetof(struct JitSegment, host)));
	} else {
		xLoad(e, 8, RAX, MI(RAX, RDX, 1, offsetof(struct JitSegment, host)));
	}
	xTest(e, 8, R(RAX), RAX);
	xJcc(e, CC_E, j->bail);
}

static void emitMemRoutine(struct Emitter* e, const struct CmJit* j, int kind) {
	int const size = accessSize(kind);
	bool const store = isStore(kind);
	struct Opnd const there = MI(RAX, RCX, 1, 0);
	uint8_t* odd = NULL;
	if (store) xStore(e, 4, KEPT_VALUE, RDX);
	emitSegment(e, j, store);
	if (size > 1) {
		xTestI(e, 4, R(RCX), (uint32_t) size - 1);
		odd = xJcc(e, CC_NE, NULL);
	}
	uint8_t* const even = e->p;
	if (store) {   // (not into a line with code)
		xStore(e, 4, KEPT_ADDRESS, RCX);
		xShiftI(e, X_SHR, 4, R(RCX), 8);
		xAluI(e, X_CMP, 1, MI(RDX, RCX, 1, 0), 0);
		xLoad(e, 4, RCX, KEPT_ADDRESS);
		xJcc(e, CC_NE, j->bail);
		xLoad(e, 4, RDX, KEPT_VALUE);
	}
	switch (kind) {
	case MEM_LOAD32: xLoad(e, 4, RAX, there); break;
	case MEM_LOAD16: xMovzx(e, RAX, 2, there); break;
	case MEM_LOAD8: xMovzx(e, RAX, 1, there); break;
	case MEM_LOADS16: xMovsx(e, RAX, 2, there); break;
	case MEM_LOADS8: xMovsx(e, RAX, 1, there); break;
	default: xStore(e, size, there, RDX); break;
	}
	xRet(e);
	if (odd) {   // an odd address: not across segments, nor a store across lines
		patchHere(e, odd);
		xStore(e, 4, KEPT_ADDRESS, RCX);
		xAluI(e, X_AND, 4, R(RCX), store ? 0xFF : 0xFFFF);
		xAluI(e, X_CMP, 4, R(RCX), (store ? 0x100 : 0x10000) - size);
		xLoad(e, 4, RCX, KEPT_ADDRESS);
		xJcc(e, CC_A, j->bail);
		xJmp(e, even);
	}
}

// rax = the host's address of the words from ecx to edx; changes rcx and rdx
static void emitProbe(struct Emitter* e, const struct CmJit* j, bool write) {
	xMovRR(e, 4, RAX, RCX);
	xAluRR(e, X_XOR, 4, R(RAX), RDX);
	xShiftI(e, X_SHR, 4, R(RAX), 16);
	xJcc(e, CC_NE, j->bail);
	xStore(e, 4, KEPT_VALUE, RDX);
	emitSegment(e, j, write);
	xAluRR(e, X_ADD, 8, R(RAX), RCX);
	if (write) {
		xShiftI(e, X_SHR, 4, R(RCX), 8);
		xAluI(e, X_CMP, 1, MI(RDX, RCX, 1, 0), 0);
		xJcc(e, CC_NE, j->bail);
		xLoad(e, 4, RCX, KEPT_VALUE);
		xShiftI(e, X_SHR, 4, R(RCX), 8);
		xAluI(e, X_CMP, 1, MI(RDX, RCX, 1, 0), 0);
		xJcc(e, CC_NE, j->bail);
	}
	xRet(e);
}

// eax shifted by the low byte of ecx, with the carry in dl; changes rax, rcx and rdx
static void emitShiftRoutine(struct Emitter* e, int type) {
	xAluI(e, X_AND, 4, R(RCX), 0xFF);
	uint8_t* const zero = xJcc(e, CC_E, NULL);
	if (type == SHIFT_ROR) {
		xShiftCl(e, X_ROR, 4, R(RAX));   // (by its low five bits)
		xMovRR(e, 4, RDX, RAX);
		xShiftI(e, X_SHR, 4, R(RDX), 31);
		xRet(e);
	} else {
		xAluI(e, X_CMP, 4, R(RCX), 32);
		uint8_t* const far = xJcc(e, CC_AE, NULL);
		xShiftCl(e, type == SHIFT_LSL ? X_SHL : type == SHIFT_LSR ? X_SHR : X_SAR, 4, R(RAX));
		xSetcc(e, CC_B, R(RDX));
		xRet(e);
		patchHere(e, far);
		if (type == SHIFT_ASR) {
			xShiftI(e, X_SAR, 4, R(RAX), 31);
			xMovRR(e, 4, RDX, RAX);
			xAluI(e, X_AND, 4, R(RDX), 1);
			xRet(e);
		} else {
			uint8_t* const exactly = xJcc(e, CC_E, NULL);
			xMovI(e, RAX, 0);
			xMovI(e, RDX, 0);
			xRet(e);
			patchHere(e, exactly);
			xMovRR(e, 4, RDX, RAX);
			if (type == SHIFT_LSL) xAluI(e, X_AND, 4, R(RDX), 1);
			else xShiftI(e, X_SHR, 4, R(RDX), 31);
			xMovI(e, RAX, 0);
			xRet(e);
		}
	}
	patchHere(e, zero);
	xBtI(e, 4, R(FLAGS), 8);
	xSetcc(e, CC_B, R(RDX));
	xRet(e);
}

static uint8_t* routine(struct Emitter* e, const char* name) {
	static uint8_t* start;
	static const char* last;
	if (last) cmJitName(start, e->p, last);
	while ((uintptr_t) e->p & 15) e8(e, 0xCC);
	last = name;
	return start = e->p;
}

bool cmBackendInit(struct CmJit* j) {
	struct Emitter emitter = { .start = j->code, .p = j->code, .end = j->codeEnd };
	struct Emitter* const e = &emitter;
	static const char* const memNames[MEM_KINDS] = { "load32", "load16", "load8", "loads8", "loads16", "store32", "store16", "store8" };
	j->spill = routine(e, "spill");
	emitSpill(e);
	j->reload = routine(e, "reload");
	emitReload(e);
	routine(e, "exits");
	emitExits(e, j);
	j->dispatch = routine(e, "dispatch");
	emitDispatch(e, j);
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
	j->codeStart = e->p;
	return true;
}

// Compiling a block

enum { MAX_STUBS = 2 * MAX_INSTS + 8 };

struct Compiler {
	struct Emitter e;
	struct CmJit* j;
	// Instructions not yet taken off those left, the one being compiled with them
	int pending;
	bool live;
	bool host;   // the host's flags are the guest's, for the next instruction's condition
	// Jumps to cold code: to set r15 and go on to a shared routine, or, without one, to bail for an instruction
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
	else c->e.p = c->e.end + 1;   // the block is thrown away
}

static void takeOff(struct Compiler* c) {   // for a way out that isn't always taken
	if (c->pending) xAluI(&c->e, X_SUB, 4, R(LEFT), c->pending);
}

static void flush(struct Compiler* c) {
	takeOff(c);
	c->pending = 0;
}

static void call(struct Compiler* c, const struct CmInst* in, const uint8_t* to) {   // a routine that may bail
	xCall(&c->e, to);
	cmJitAddSite(c->j, c->e.p, in, (unsigned) c->pending - 1);
}

static struct Opnd guest(int r) { return hostReg[r] >= 0 ? R(hostReg[r]) : regSlot(r); }
static void load(struct Compiler* c, int dst, int r) { hostReg[r] >= 0 ? xMovRR(&c->e, 4, dst, hostReg[r]) : xLoad(&c->e, 4, dst, regSlot(r)); }
static void store(struct Compiler* c, int r, int src) { hostReg[r] >= 0 ? xMovRR(&c->e, 4, hostReg[r], src) : xStore(&c->e, 4, regSlot(r), src); }
static void storeImm(struct Compiler* c, int r, uint32_t v) { hostReg[r] >= 0 ? xMovIKeepFlags(&c->e, hostReg[r], v) : xStoreI(&c->e, 4, regSlot(r), v); }

// Skips the instruction when its condition fails: returns the jump to patch, or NULL
static uint8_t* condSkip(struct Compiler* c, int cond) {
	struct Emitter* const e = &c->e;
	if (cond >= COND_AL) return NULL;
	static const int fails[14] = { CC_NE, CC_E, CC_AE, CC_B, CC_NS, CC_S, CC_NO, CC_O, CC_BE, CC_A, CC_L, CC_GE, CC_LE, CC_G };
	if (!c->host) {
		if (cond < 8) {
			static const int mask[4] = { FX_Z, FX_C, FX_N, FX_V };
			xTestI(e, 4, R(FLAGS), (uint32_t) mask[cond >> 1]);
			return xJcc(e, cond & 1 ? CC_NE : CC_E, NULL);
		}
		// The guest's flags into the host's: OF from al (1 + 7Fh overflows), the rest by SAHF
		xMovRR(e, 4, RAX, FLAGS);
		xAluI(e, X_ADD, 1, R(RAX), 0x7F);
		xSahf(e);
	}
	if (cond == 8 || cond == 9) xCmc(e);   // HI and LS go by a borrow
	return xJcc(e, fails[cond], NULL);
}

// After an addition or subtraction: the host's flags into FLAGS
static void sumFlags(struct Compiler* c, bool borrow) {
	struct Emitter* const e = &c->e;
	if (borrow) xCmc(e);
	xSetcc(e, CC_O, R(RAX));
	xLahf(e);
	xMovzx(e, FLAGS, 2, R(RAX));
	c->host = true;
}

// N and Z as the host has them, C from the shifter (in dl for CARRY_REG), V kept
static void logicalFlags(struct Compiler* c, int carry) {
	struct Emitter* const e = &c->e;
	xLahf(e);
	xAluI(e, X_AND, 4, R(RAX), FX_N | FX_Z);
	xAluI(e, X_AND, 4, R(FLAGS), carry == CARRY_SAME ? FX_C | FX_V : FX_V);
	xAluRR(e, X_OR, 4, R(FLAGS), RAX);
	if (carry == CARRY_1) {
		xAluI(e, X_OR, 4, R(FLAGS), FX_C);
	} else if (carry == CARRY_REG) {
		xMovzx(e, RAX, 1, R(RDX));
		xShiftI(e, X_SHL, 4, R(RAX), 8);
		xAluRR(e, X_OR, 4, R(FLAGS), RAX);
	}
}

// ecx = a register shifted by a constant, with its carry in dl when wanted
static void shifter(struct Compiler* c, const struct CmInst* in, bool wantCarry) {
	struct Emitter* const e = &c->e;
	int const a = in->amount;
	load(c, RCX, in->rm);
	if (in->type == SHIFT_LSL && !a) return;
	if (!a && in->type != SHIFT_ROR) {   // by 32
		if (wantCarry) {
			xBtI(e, 4, R(RCX), 31);
			xSetcc(e, CC_B, R(RDX));
		}
		if (in->type == SHIFT_LSR) xMovI(e, RCX, 0);
		else xShiftI(e, X_SAR, 4, R(RCX), 31);
		return;
	}
	if (!a) {   // RRX
		xBtI(e, 4, R(FLAGS), 8);
		xShiftI(e, X_RCR, 4, R(RCX), 1);
	} else {
		static const int how[4] = { X_SHL, X_SHR, X_SAR, X_ROR };
		xShiftI(e, how[in->type], 4, R(RCX), a);
	}
	if (wantCarry) xSetcc(e, CC_B, R(RDX));
}

static void emitAlu(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int op = in->op;
	bool const logical = op < OP_ADD, test = in->rd == 15, s = in->flags && c->live;
	if (test && !s) return;
	uint32_t imm = in->imm;
	bool isImm = in->isImm;
	if (isImm && op == OP_BIC) op = OP_AND, imm = ~imm;
	if (isImm && op == OP_ORN) op = OP_ORR, imm = ~imm;
	if (isImm && op == OP_ORR && in->rn == 15 && !s) {
		storeImm(c, in->rd, imm);
		return;
	}
	bool const plain = !isImm && in->type == SHIFT_LSL && !in->amount && op != OP_BIC && op != OP_ORN && op != OP_RSB;
	if (!isImm && !plain) shifter(c, in, s && logical && in->carry == CARRY_REG);
	if (op == OP_BIC || op == OP_ORN) {
		xNot(e, 4, R(RCX));
		op = op == OP_BIC ? OP_AND : OP_ORR;
	}
	if (op == OP_RSB) {
		if (isImm) xMovI(e, RCX, imm);
		xMovRR(e, 4, RAX, RCX);
		xAluRM(e, X_SUB, 4, RAX, guest(in->rn));
	} else if (in->rn == 15) {   // a move
		if (isImm) xMovI(e, RAX, imm);
		else if (plain) load(c, RAX, in->rm);
		else xMovRR(e, 4, RAX, RCX);
	} else {
		static const int8_t how[14] = { [OP_AND] = X_AND, [OP_ORR] = X_OR, [OP_EOR] = X_XOR, [OP_ADD] = X_ADD, [OP_ADC] = X_ADC, [OP_SBC] = X_SBB, [OP_SUB] = X_SUB };
		load(c, RAX, in->rn);
		if (op == OP_ADC || op == OP_SBC) xBtI(e, 4, R(FLAGS), 8);
		if (op == OP_SBC) xCmc(e);
		if (isImm) xAluI(e, how[op], 4, R(RAX), (int32_t) imm);
		else xAluRM(e, how[op], 4, RAX, plain ? guest(in->rm) : R(RCX));
	}
	if (s && logical) xTest(e, 4, R(RAX), RAX);
	if (!test) store(c, in->rd, RAX);   // (which leaves the host's flags alone)
	if (s && logical) logicalFlags(c, in->carry);
	else if (s) sumFlags(c, op == OP_SUB || op == OP_RSB || op == OP_SBC);
}

static void addToTop(struct Compiler* c) {   // eax's bit 0 into the CPSR's Q
	xShiftI(&c->e, X_SHL, 4, R(RAX), 27);
	xAluRR(&c->e, X_OR, 4, CPSR, RAX);
}

static void emitHalves(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	load(c, RCX, in->rm);
	if (in->type & 1) xShiftI(e, X_SAR, 4, R(RCX), 16);
	else xMovsx(e, RCX, 2, R(RCX));
	if (in->op) {
		xMovsxd(e, RAX, guest(in->rn));
		xMovsxd(e, RCX, R(RCX));
		xImul(e, 8, RAX, R(RCX));
		xShiftI(e, X_SAR, 8, R(RAX), 16);
	} else {
		load(c, RAX, in->rn);
		if (in->type & 2) xShiftI(e, X_SAR, 4, R(RAX), 16);
		else xMovsx(e, RAX, 2, R(RAX));
		xImul(e, 4, RAX, R(RCX));
	}
	if (in->ra != 15) xAluRM(e, X_ADD, 4, RAX, guest(in->ra));
	store(c, in->rd, RAX);
	if (in->ra != 15) {
		xSetcc(e, CC_O, R(RAX));
		xMovzx(e, RAX, 1, R(RAX));
		addToTop(c);
	}
}

static void emitHigh(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	xMovsxd(e, RAX, guest(in->rn));
	xMovsxd(e, RCX, guest(in->rm));
	xImul(e, 8, RAX, R(RCX));
	if (in->ra != 15) {
		load(c, RDX, in->ra);
		xShiftI(e, X_SHL, 8, R(RDX), 32);
		if (in->minus) {
			xAluRR(e, X_SUB, 8, R(RDX), RAX);
			xMovRR(e, 8, RAX, RDX);
		} else {
			xAluRR(e, X_ADD, 8, R(RAX), RDX);
		}
	}
	if (in->op) {
		xMovI(e, RDX, 0x80000000u);
		xAluRR(e, X_ADD, 8, R(RAX), RDX);
	}
	xShiftI(e, X_SHR, 8, R(RAX), 32);
	store(c, in->rd, RAX);
}

static void emitLong(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	if (in->sign) {
		xMovsxd(e, RAX, guest(in->rn));
		xMovsxd(e, RCX, guest(in->rm));
	} else {
		load(c, RAX, in->rn);
		load(c, RCX, in->rm);
	}
	xImul(e, 8, RAX, R(RCX));
	if (in->load) {
		load(c, RDX, in->rd);
		load(c, RCX, in->ra);
		xShiftI(e, X_SHL, 8, R(RDX), 32);
		xAluRR(e, X_OR, 8, R(RDX), RCX);
		xAluRR(e, X_ADD, 8, R(RAX), RDX);
	}
	store(c, in->ra, RAX);
	xShiftI(e, X_SHR, 8, R(RAX), 32);
	store(c, in->rd, RAX);
}

static void emitDivide(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	if (in->sign) xMovsxd(e, RCX, guest(in->rm));
	else load(c, RCX, in->rm);
	xMovI(e, RAX, 0);
	xTest(e, 4, R(RCX), RCX);
	uint8_t* const none = xJcc(e, CC_E, NULL);
	if (in->sign) {   // (in 64 bits, where no quotient is too large)
		xMovsxd(e, RAX, guest(in->rn));
		e8(e, 0x48), e8(e, 0x99);               // CQO
		emitOp1(e, 8, 0xF7, 7, R(RCX));         // IDIV
	} else {
		load(c, RAX, in->rn);
		xMovI(e, RDX, 0);
		xDiv(e, 4, R(RCX));
	}
	patchHere(e, none);
	store(c, in->rd, RAX);
}

static void emitExtend(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	load(c, RCX, in->rm);
	if (in->amount) xShiftI(e, X_ROR, 4, R(RCX), in->amount);
	if (in->size == 3) {   // both halves' low bytes
		xMovRR(e, 4, RAX, RCX);
		xAluI(e, X_AND, 4, R(RAX), 0x00FF00FF);
	} else {
		in->sign ? xMovsx(e, RAX, in->size, R(RCX)) : xMovzx(e, RAX, in->size, R(RCX));
		if (in->rn != 15) xAluRM(e, X_ADD, 4, RAX, guest(in->rn));
	}
	store(c, in->rd, RAX);
}

static void emitTurn(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	load(c, RAX, in->rm);
	xBswap(e, 4, RAX);
	if (in->op == 1 || in->op == 3) xShiftI(e, X_ROR, 4, R(RAX), 16);
	if (in->op == 3) xMovsx(e, RAX, 2, R(RAX));
	if (in->op == 2) {   // the bits too: by fours, twos and ones
		static const uint32_t mask[3] = { 0x0F0F0F0F, 0x33333333, 0x55555555 };
		for (int i = 0; i < 3; i++) {
			int const by = 4 >> i;
			xMovRR(e, 4, RCX, RAX);
			xShiftI(e, X_SHR, 4, R(RCX), by);
			xAluI(e, X_AND, 4, R(RCX), (int32_t) mask[i]);
			xAluI(e, X_AND, 4, R(RAX), (int32_t) mask[i]);
			xShiftI(e, X_SHL, 4, R(RAX), by);
			xAluRR(e, X_OR, 4, R(RAX), RCX);
		}
	}
	store(c, in->rd, RAX);
}

static void emitPack(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	bool const top = in->type == SHIFT_LSL;   // the top of the operand, the bottom of rn
	shifter(c, in, false);
	load(c, RAX, in->rn);
	xAluI(e, X_AND, 4, R(RCX), top ? (int32_t) 0xFFFF0000 : 0xFFFF);
	xAluI(e, X_AND, 4, R(RAX), top ? 0xFFFF : (int32_t) 0xFFFF0000);
	xAluRR(e, X_OR, 4, R(RAX), RCX);
	store(c, in->rd, RAX);
}

static void emitLimit(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	load(c, RAX, in->rn);
	if (in->amount) xShiftI(e, in->type == SHIFT_ASR ? X_SAR : X_SHL, 4, R(RAX), in->amount);
	xMovRR(e, 4, RCX, RAX);
	xMovI(e, RDX, in->list);
	xAluRR(e, X_CMP, 4, R(RCX), RDX);
	xCmov(e, CC_G, 4, RCX, R(RDX));
	xMovI(e, RDX, in->imm);
	xAluRR(e, X_CMP, 4, R(RCX), RDX);
	xCmov(e, CC_L, 4, RCX, R(RDX));
	xAluRR(e, X_CMP, 4, R(RAX), RCX);
	xSetcc(e, CC_NE, R(RAX));
	xMovzx(e, RAX, 1, R(RAX));
	addToTop(c);
	store(c, in->rd, RCX);
}

static void emitField(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const width = (int) in->imm, up = 32 - in->amount - width;
	load(c, RAX, in->rn);
	if (up) xShiftI(e, X_SHL, 4, R(RAX), up);
	if (width < 32) xShiftI(e, in->sign ? X_SAR : X_SHR, 4, R(RAX), 32 - width);
	store(c, in->rd, RAX);
}

static void emitInsert(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	uint32_t const mask = (in->imm == 32 ? ~0u : (1u << in->imm) - 1) << in->amount;
	load(c, RCX, in->rd);
	xAluI(e, X_AND, 4, R(RCX), (int32_t) ~mask);
	if (in->rn != 15) {
		load(c, RAX, in->rn);
		if (in->amount) xShiftI(e, X_SHL, 4, R(RAX), in->amount);
		xAluI(e, X_AND, 4, R(RAX), (int32_t) mask);
		xAluRR(e, X_OR, 4, R(RCX), RAX);
	}
	store(c, in->rd, RCX);
}

// To the address in ecx: one that ends an exception is the interpreter's
static void checkGo(struct Compiler* c, const struct CmInst* in) {
	xAluI(&c->e, X_CMP, 4, R(RCX), -32);
	addStub(c, (struct Stub) { .site = xJcc(&c->e, CC_AE, NULL), .in = in, .before = c->pending - 1 });
}

static void jump(struct Compiler* c) {
	xAluI(&c->e, X_AND, 4, R(RCX), ~1);
	takeOff(c);
	xJmp(&c->e, c->j->dispatch);
}

static void moveBase(struct Compiler* c, const struct CmInst* in, int32_t by) {
	if (by) xAluI(&c->e, X_ADD, 4, guest(in->rn), by);
}

static void emitMem(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	bool const jumps = in->load && in->rd == 15;
	int const kind = memKind(in);
	if (in->rn == 15) {
		uint8_t* const base = c->j->segments[in->imm >> 16].host;
		if (base && !jumps && (in->imm & 0xFFFF) + in->size <= 0x10000) {   // beside the code
			xMovI64(e, RAX, (uint64_t) ((uintptr_t) base + in->imm));
			if (in->size == 4) xLoad(e, 4, RAX, M(RAX, 0));
			else in->sign ? xMovsx(e, RAX, in->size, M(RAX, 0)) : xMovzx(e, RAX, in->size, M(RAX, 0));
			store(c, in->rd, RAX);
			return;
		}
		xMovI(e, RCX, in->imm);
	} else if (!in->isImm) {
		load(c, RCX, in->rm);
		if (in->amount) xShiftI(e, X_SHL, 4, R(RCX), in->amount);
		xAluRM(e, X_ADD, 4, RCX, guest(in->rn));
	} else {
		load(c, RCX, in->rn);
		if (in->before && in->imm) xAluI(e, X_ADD, 4, R(RCX), (int32_t) in->imm);
	}
	if (!in->load) load(c, RDX, in->rd);
	call(c, in, c->j->mem[kind]);
	if (jumps) {
		xMovRR(e, 4, RCX, RAX);
		checkGo(c, in);
	}
	if (in->back) moveBase(c, in, (int32_t) in->imm);
	if (jumps) jump(c);
	else if (in->load) store(c, in->rd, RAX);
}

static void emitPair(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	load(c, RCX, in->rn);
	if (in->before && in->imm) xAluI(e, X_ADD, 4, R(RCX), (int32_t) in->imm);
	xAluI(e, X_AND, 4, R(RCX), ~3);
	xLea(e, 4, RDX, M(RCX, 4));
	call(c, in, c->j->probe[!in->load]);
	if (in->load) {
		xLoad(e, 4, RCX, M(RAX, 0));
		xLoad(e, 4, RDX, M(RAX, 4));
	} else {
		load(c, RCX, in->ra);
		load(c, RDX, in->rd);
		xStore(e, 4, M(RAX, 0), RCX);
		xStore(e, 4, M(RAX, 4), RDX);
	}
	if (in->back) moveBase(c, in, (int32_t) in->imm);
	if (in->load) {
		store(c, in->ra, RCX);
		store(c, in->rd, RDX);
	}
}

static void emitMany(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	int const count = __builtin_popcount(in->list);
	bool const jumps = in->load && in->list >> 15;
	load(c, RCX, in->rn);
	if (in->imm) xAluI(e, X_ADD, 4, R(RCX), (int32_t) in->imm);
	xAluI(e, X_AND, 4, R(RCX), ~3);
	xLea(e, 4, RDX, M(RCX, 4 * (count - 1)));
	call(c, in, c->j->probe[!in->load]);
	if (jumps) {
		xLoad(e, 4, RCX, M(RAX, 4 * (count - 1)));
		checkGo(c, in);
	}
	int k = 0;
	for (int r = 0; r < 15; r++) {
		if (!(in->list >> r & 1)) continue;
		int const via = hostReg[r] >= 0 ? hostReg[r] : RDX;
		if (in->load) {
			xLoad(e, 4, via, M(RAX, 4 * k));
			if (via == RDX) store(c, r, RDX);
		} else {
			if (via == RDX) load(c, RDX, r);
			xStore(e, 4, M(RAX, 4 * k), via);
		}
		k++;
	}
	if (in->back && !(in->load && (in->list >> in->rn & 1))) moveBase(c, in, 4 * in->words);
	if (jumps) jump(c);
}

// Goes on to the block at target
static void goOn(struct Compiler* c, uint32_t target) {
	uint8_t* const site = xJmp(&c->e, NULL);
	addStub(c, (struct Stub) { .site = site, .r15 = target, .to = c->j->look });
	if (*c->linkCount < MAX_LINKS) c->links[(*c->linkCount)++] = (struct JitLink) { target, site - 1 };
}

static void emitInst(struct Compiler* c, const struct CmInst* in) {
	struct Emitter* const e = &c->e;
	uint32_t const here = in->at + 4;
	switch (in->kind) {
	case K_NOP: break;
	case K_ALU: emitAlu(c, in); break;
	case K_SHIFT:
		load(c, RAX, in->rn);
		load(c, RCX, in->rm);
		xCall(e, c->j->shift[in->type]);
		xTest(e, 4, R(RAX), RAX);
		store(c, in->rd, RAX);
		if (in->flags && c->live) logicalFlags(c, CARRY_REG);
		break;
	case K_MUL:
		load(c, RAX, in->rn);
		xImul(e, 4, RAX, guest(in->rm));
		if (in->minus) {
			load(c, RCX, in->ra);
			xAluRR(e, X_SUB, 4, R(RCX), RAX);
			xMovRR(e, 4, RAX, RCX);
		} else if (in->ra != 15) {
			xAluRM(e, X_ADD, 4, RAX, guest(in->ra));
		}
		xTest(e, 4, R(RAX), RAX);
		store(c, in->rd, RAX);
		if (in->flags && c->live) logicalFlags(c, CARRY_SAME);
		break;
	case K_HIGH: emitHigh(c, in); break;
	case K_HALVES: emitHalves(c, in); break;
	case K_LONG: emitLong(c, in); break;
	case K_DIVIDE: emitDivide(c, in); break;
	case K_EXTEND: emitExtend(c, in); break;
	case K_PACK: emitPack(c, in); break;
	case K_FIELD: emitField(c, in); break;
	case K_INSERT: emitInsert(c, in); break;
	case K_TOP:
		load(c, RAX, in->rd);
		xAluI(e, X_AND, 4, R(RAX), 0xFFFF);
		xAluI(e, X_OR, 4, R(RAX), (int32_t) (in->imm << 16));
		store(c, in->rd, RAX);
		break;
	case K_ZEROS:
		load(c, RCX, in->rm);
		xMovI(e, RDX, 63);
		xBsr(e, 4, RAX, R(RCX));
		xCmov(e, CC_E, 4, RAX, R(RDX));
		xAluI(e, X_XOR, 4, R(RAX), 31);
		store(c, in->rd, RAX);
		break;
	case K_TURN: emitTurn(c, in); break;
	case K_LIMIT: emitLimit(c, in); break;
	case K_MEM: emitMem(c, in); break;
	case K_PAIR: emitPair(c, in); break;
	case K_MANY: emitMany(c, in); break;
	case K_BRANCH:
		if (in->link) storeImm(c, 14, cmNext(in) | 1);
		takeOff(c);
		goOn(c, in->imm);
		break;
	case K_ZERO: {
		flush(c);
		xAluI(e, X_CMP, 4, guest(in->rn), 0);
		uint8_t* const no = xJcc(e, in->op ? CC_E : CC_NE, NULL);
		goOn(c, in->imm);
		patchHere(e, no);
		break;
	}
	case K_GO:
		load(c, RCX, in->rm);
		checkGo(c, in);
		if (in->link) storeImm(c, 14, cmNext(in) | 1);
		jump(c);
		break;
	case K_JUMP:
		load(c, RCX, in->rm);
		jump(c);
		break;
	case K_TABLE:
		load(c, RCX, in->rm);
		if (in->size == 2) xShiftI(e, X_SHL, 4, R(RCX), 1);
		if (in->rn == 15) xAluI(e, X_ADD, 4, R(RCX), (int32_t) here);
		else xAluRM(e, X_ADD, 4, RCX, guest(in->rn));
		call(c, in, c->j->mem[in->size == 2 ? MEM_LOAD16 : MEM_LOAD8]);
		xLea(e, 4, RCX, MI(RAX, RAX, 1, 0));
		xAluI(e, X_ADD, 4, R(RCX), (int32_t) here);
		takeOff(c);
		xJmp(e, c->j->dispatch);
		break;
	default: call(c, in, c->j->bail); break;
	}
}

bool cmBackendCompile(struct CmJit* j, struct Block* block, const struct CmInst* insts, const bool* live, struct JitLink* links, int* linkCount) {
	struct Compiler compiler = { .j = j, .links = links, .linkCount = linkCount };
	struct Compiler* const c = &compiler;
	struct Emitter* const e = &c->e;
	int const count = block->count;
	uint32_t const siteCount = j->siteCount;
	e->start = e->p = j->codeNext;
	e->end = j->codeNext + BLOCK_ROOM;
	*linkCount = 0;
	// All of it runs, or, with fewer instructions left, none. (These first bytes are what a jump to leave replaces)
	block->entry = block->guard = e->p;
	xAluI(e, X_CMP, 4, R(LEFT), count);
	addStub(c, (struct Stub) { .site = xJcc(e, CC_L, NULL), .r15 = block->key, .to = j->rest });
	for (int i = 0; i < count; i++) {
		const struct CmInst* const in = &insts[i];
		c->pending++;
		c->live = live[i];
		uint8_t* const skip = condSkip(c, in->cond);
		if (in->kind != K_NOP) c->host = false;
		emitInst(c, in);
		if (skip) {
			patchHere(e, skip);
			c->host = false;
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
				xStoreI(e, 4, regSlot(15), s->r15);
				xJmp(e, s->to);
			} else {
				xCall(e, j->bail);
				cmJitAddSite(j, e->p, s->in, (unsigned) s->before);
			}
		}
		if (e->p <= e->end) patchRel32(site, s->site);
	}
	block->leave = e->p;
	xStoreI(e, 4, regSlot(15), block->key);
	xJmp(e, j->look);
	if (e->p > e->end) {
		j->siteCount = siteCount;
		return false;
	}
	j->codeNext = (uint8_t*) (((uintptr_t) e->p + 15) & ~(uintptr_t) 15);
	return true;
}
