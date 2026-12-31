/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../jit-compile.h"
#include "x64/emit.h"

#include <stddef.h>
#include <string.h>

// Register use in generated code:
//   r15  the machine (struct Plx)       r14d  instructions left in the slice (m->left)
//   ebp  guest NZCV in lahf/seto form: N bit 15, Z bit 14, C bit 8 (ARM sense), V bit 0
//   rbx rsi rdi r8-r12  guest r0-r7    r13d  guest r13
//   rax rcx rdx  scratch; memory routines take the address in ecx and a store's value in edx, return a load in eax and change
//   only these three
// The other guest registers stay in the CPU's struct. Blocks run with nothing on the stack but enter's frame, whose first
// words are scratch slots. A routine that can't do an access goes to bail, which leaves with its return address: jit.c finds
// the instruction by that, and the interpreter runs it, so nothing may have changed yet by then that the instruction changes

static const int8_t hostReg[16] = { RBX, RSI, RDI, R8, R9, R10, R11, R12, -1, -1, -1, -1, -1, R13, -1, -1 };

enum {
	PLX_AT = R15,
	LEFT = R14,
	FLAGS = RBP,
	// Each flag's bit in FLAGS
	FX_N = 0x8000,
	FX_Z = 0x4000,
	FX_C = 0x100,
	FX_V = 1,
	FX_ALL = FX_N | FX_Z | FX_C | FX_V,
	// enter's scratch slots
	FRAME = 24,
	SLOT_ADDRESS = 0,
	SLOT_MOVED = 4,
	SLOT_VALUE = 8,
};

static struct Opnd field(size_t at) { return M(PLX_AT, (int32_t) at); }
static struct Opnd regSlot(int r) { return field(offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, r) + 4 * (size_t) r); }
static struct Opnd slot(int at) { return M(RSP, at); }
#define CPSR field(offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, cpsr))
#define SPSR field(offsetof(struct Plx, s.cpu) + offsetof(struct PlxCpu, spsr))

// Calls a C function anywhere in the address space.
static void callAbs(struct Emitter* e, const void* fn) {
	xMovI64(e, RAX, (uint64_t) (uintptr_t) fn);
	xCallR(e, RAX);
}

void backendPatchJump(uint8_t* site, const void* target) {
	*site = 0xe9;
	patchRel32(site + 1, target);
}

// Shared routines.

// FLAGS into the CPSR's NZCV; changes rax. One multiply moves N and Z up 16 bits, C up 21 and V
// up 28; the other copies land below bit 28 or past bit 31.
static void emitFlagsOut(struct Emitter* e) {
	xMovRR(e, 4, RAX, FLAGS);
	xAluI(e, X_AND, 4, R(RAX), FX_ALL);
	emitOp1(e, 4, 0x69, RAX, R(RAX));
	e32(e, 1u << 16 | 1u << 21 | 1u << 28);
	xAluI(e, X_AND, 4, R(RAX), (int32_t) 0xF0000000);
	xAluI(e, X_AND, 4, CPSR, 0x0FFFFFFF);
	xAluRR(e, X_OR, 4, CPSR, RAX);
}

// The CPSR's NZCV into FLAGS; changes rax. NZCV shifted down to bits 3-0, then one multiply puts N
// and Z 12 bits up, C 7 and V where it is, the other copies in bits the mask clears.
static void emitFlagsIn(struct Emitter* e) {
	xLoad(e, 4, RAX, CPSR);
	xShiftI(e, X_SHR, 4, R(RAX), 28);
	emitOp1(e, 4, 0x69, FLAGS, R(RAX));
	e32(e, 1u << 12 | 1u << 7 | 1);
	xAluI(e, X_AND, 4, R(FLAGS), FX_ALL);
}

// Stores the guest registers held in host registers, the instructions left and the flags; changes only rax
static void emitSpill(struct Emitter* e) {
	for (int r = 0; r < 16; ++r) {
		if (hostReg[r] >= 0) {
			xStore(e, 4, regSlot(r), hostReg[r]);
		}
	}
	xStore(e, 4, field(offsetof(struct Plx, left)), LEFT);
	emitFlagsOut(e);
	xRet(e);
}

// The other way; changes rax, keeps rcx and rdx
static void emitReload(struct Emitter* e) {
	for (int r = 0; r < 16; ++r) {
		if (hostReg[r] >= 0) {
			xLoad(e, 4, hostReg[r], regSlot(r));
		}
	}
	xLoad(e, 4, LEFT, field(offsetof(struct Plx, left)));
	emitFlagsIn(e);
	xRet(e);
}

// The way in from C (enter(m, entry)): saves the host's registers, loads the guest's, and jumps to the block
static void emitEnter(struct Emitter* e, const struct PlxJit* jit) {
	static const int saved[] = { RBX, RBP, R12, R13, R14, R15 };
	for (int i = 0; i < 6; ++i) {
		xPush(e, saved[i]);
	}
	xAluI(e, X_SUB, 8, R(RSP), FRAME);
	xMovRR(e, 8, PLX_AT, RDI);
	xMovRR(e, 8, RCX, RSI);
	xCall(e, jit->core[0].reload);
	xJmpR(e, RCX);
}

// The ways back out: stores the guest registers and restores the host's. For look and rest r15 is set; bail is called
static void emitExits(struct Emitter* e, struct JitCore* jc) {
	jc->look = e->p;
	xMovI(e, RCX, EXIT_LOOK);
	uint8_t* const look = xJmp(e, NULL);
	jc->rest = e->p;
	xMovI(e, RCX, EXIT_REST);
	uint8_t* const rest = xJmp(e, NULL);
	jc->bail = e->p;
	xPop(e, RAX);
	xStore(e, 8, field(offsetof(struct Plx, jitSite)), RAX);
	xMovI(e, RCX, EXIT_SITE);
	patchHere(e, look);
	patchHere(e, rest);
	xCall(e, jc->spill);
	xMovRR(e, 4, RAX, RCX);
	xAluI(e, X_ADD, 8, R(RSP), FRAME);
	static const int saved[] = { RBX, RBP, R12, R13, R14, R15 };
	for (int i = 5; i >= 0; --i) {
		xPop(e, saved[i]);
	}
	xRet(e);
}

// Goes to the block of the key in ecx, or leaves with r15 at it
static void emitDispatch(struct Emitter* e, const struct JitCore* jc) {
	xMovRR(e, 4, RDX, RCX);
	xShiftI(e, X_SHR, 4, R(RDX), 1);
	xAluI(e, X_AND, 4, R(RDX), (1 << JIT_TABLE_BITS) - 1);
	xShiftI(e, X_SHL, 4, R(RDX), 4);
	xMovI64(e, RAX, (uint64_t) (uintptr_t) jc->entries);
	xAluRM(e, X_CMP, 4, RCX, MI(RAX, RDX, 1, offsetof(struct JitEntry, key)));
	uint8_t* const miss = xJcc(e, CC_NE, NULL);
	xJmpM(e, MI(RAX, RDX, 1, offsetof(struct JitEntry, entry)));
	patchHere(e, miss);
	xMovRR(e, 4, RAX, RCX);
	xAluI(e, X_AND, 4, R(RAX), 1);
	xAluI(e, X_AND, 4, R(RCX), ~1);
	xAluI(e, X_ADD, 4, R(RCX), 4);
	xAluRR(e, X_SUB, 4, R(RCX), RAX);
	xAluRR(e, X_SUB, 4, R(RCX), RAX);
	xStore(e, 4, regSlot(15), RCX);
	xJmp(e, jc->look);
}

// rax = the host's page for the address in ecx, less its own, when it is one last used; returns the jump taken when not (also
// for an address that isn't a multiple of size). Changes rdx
static uint8_t* findPage(struct Emitter* e, int core, int size, bool write) {
	int32_t const table = (int32_t) ((size_t) (jitPrivileged(core) * 2 + write) * PLX_JIT_PAGES * sizeof(struct PlxPage));
	xMovRR(e, 4, RAX, RCX);
	xShiftI(e, X_SHR, 4, R(RAX), 12);
	xAluI(e, X_AND, 4, R(RAX), PLX_JIT_PAGES - 1);
	xShiftI(e, X_SHL, 4, R(RAX), 4);
	xAluRM(e, X_ADD, 8, RAX, field(offsetof(struct Plx, pages)));
	xMovRR(e, 4, RDX, RCX);
	xAluI(e, X_AND, 4, R(RDX), (int32_t) (0xfffff000u | (uint32_t) (size - 1)));
	xAluRM(e, X_CMP, 8, RDX, M(RAX, table + (int32_t) offsetof(struct PlxPage, tag)));
	uint8_t* const other = xJcc(e, CC_NE, NULL);
	xLoad(e, 8, RAX, M(RAX, table + (int32_t) offsetof(struct PlxPage, host)));
	return other;
}

// The registers a call of C may change, kept around it on the stack, which is then as C wants it
static const int kept[] = { RSI, RDI, R8, R9, R10, R11 };
static void keepRegisters(struct Emitter* e) {
	for (int i = 0; i < 6; ++i) {
		xPush(e, kept[i]);
	}
	xAluI(e, X_SUB, 8, R(RSP), 8);
}
static void backRegisters(struct Emitter* e) {
	xAluI(e, X_ADD, 8, R(RSP), 8);
	for (int i = 5; i >= 0; --i) {
		xPop(e, kept[i]);
	}
}

// A load or store: in a page last used, else as C does it, else by the interpreter
static void emitMemRoutine(struct Emitter* e, const struct JitCore* jc, int core, int kind) {
	int const size = accessSize(kind);
	bool const store = isStore(kind);
	// (below the stack's end, where signals leave 128 bytes alone)
	struct Opnd const value = M(RSP, -8);
	if (store) {
		xStore(e, 4, value, RDX);
	}
	uint8_t* const other = findPage(e, core, size, store);
	struct Opnd const at = MI(RAX, RCX, 1, 0);
	switch (kind) {
	case MEM_LOAD32:
		xLoad(e, 4, RAX, at);
		break;
	case MEM_LOAD16:
		xMovzx(e, RAX, 2, at);
		break;
	case MEM_LOAD8:
		xMovzx(e, RAX, 1, at);
		break;
	case MEM_LOADS16:
		xMovsx(e, RAX, 2, at);
		break;
	case MEM_LOADS8:
		xMovsx(e, RAX, 1, at);
		break;
	default:
		xLoad(e, 4, RDX, value);
		xStore(e, size, at, RDX);
		break;
	}
	xRet(e);
	patchHere(e, other);
	if (store) {
		xLoad(e, 4, RDX, value);
	}
	// (for what depends on when this is: plxJitWhen)
	xLoad(e, 8, RAX, M(RSP, 0));
	xStore(e, 8, field(offsetof(struct Plx, jitSite)), RAX);
	xStore(e, 4, field(offsetof(struct Plx, left)), LEFT);
	keepRegisters(e);
	xMovRR(e, 8, RDI, PLX_AT);
	xMovRR(e, 4, RSI, RCX);
	if (store) {
		xMovI(e, RCX, (uint32_t) size);
	} else {
		xMovI(e, RDX, (uint32_t) size);
		xMovI(e, RCX, isSigned(kind));
	}
	callAbs(e, store ? (const void*) plxJitStore : (const void*) plxJitLoad);
	backRegisters(e);
	if (store) {
		xTest(e, 4, R(RAX), RAX);
	} else {
		xBtI(e, 8, R(RAX), 32);
		xCmc(e);
	}
	xJcc(e, store ? CC_E : CC_B, jc->bail);
	xRet(e);
}

// rax = the host's page for the address in ecx, less its own; keeps ecx
static void emitProbe(struct Emitter* e, const struct JitCore* jc, int core, bool write) {
	uint8_t* const other = findPage(e, core, 1, write);
	xRet(e);
	patchHere(e, other);
	xStore(e, 4, M(RSP, 8 + SLOT_ADDRESS), RCX);
	keepRegisters(e);
	xMovRR(e, 8, RDI, PLX_AT);
	xMovRR(e, 4, RSI, RCX);
	xMovI(e, RDX, write);
	callAbs(e, (const void*) plxJitProbe);
	backRegisters(e);
	xLoad(e, 4, RCX, M(RSP, 8 + SLOT_ADDRESS));
	xTest(e, 8, R(RAX), RAX);
	xJcc(e, CC_E, jc->bail);
	xRet(e);
}

// A shift by a register: eax shifted by the low byte of ecx, with the carry in dl, as
// ARM(shifter) has them; changes rax, rcx and rdx.
static void emitShiftRoutine(struct Emitter* e, int type) {
	xAluI(e, X_AND, 4, R(RCX), 0xFF);
	uint8_t* zero = xJcc(e, CC_E, NULL);
	if (type == SHIFT_ROR) {
		xAluI(e, X_AND, 4, R(RCX), 31);
		uint8_t* whole = xJcc(e, CC_E, NULL);
		xShiftCl(e, X_ROR, 4, R(RAX));
		xSetcc(e, CC_B, R(RDX));
		xRet(e);
		patchHere(e, whole);
		xMovRR(e, 4, RDX, RAX);
		xShiftI(e, X_SHR, 4, R(RDX), 31);
		xRet(e);
	} else {
		xAluI(e, X_CMP, 4, R(RCX), 32);
		uint8_t* far = xJcc(e, CC_AE, NULL);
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
			uint8_t* exactly = xJcc(e, CC_E, NULL);
			xMovI(e, RAX, 0);
			xMovI(e, RDX, 0);
			xRet(e);
			patchHere(e, exactly);
			xMovRR(e, 4, RDX, RAX);
			if (type == SHIFT_LSL) {
				xAluI(e, X_AND, 4, R(RDX), 1);
			} else {
				xShiftI(e, X_SHR, 4, R(RDX), 31);
			}
			xMovI(e, RAX, 0);
			xRet(e);
		}
	}
	patchHere(e, zero);
	xBtI(e, 4, R(FLAGS), 8);
	xSetcc(e, CC_B, R(RDX));
	xRet(e);
}

static void align16(struct Emitter* e) {
	while ((uintptr_t) e->p & 15) {
		e8(e, 0xCC);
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

// An instruction of the system's: its address in ecx, the block's instructions up to it in edx
static void emitSystem(struct Emitter* e, const struct JitCore* jc) {
	xCall(e, jc->spill);
	xMovRR(e, 8, RDI, PLX_AT);
	xMovRR(e, 4, RSI, RCX);
	xAluI(e, X_SUB, 8, R(RSP), 8);
	callAbs(e, (const void*) plxJitSystem);
	xAluI(e, X_ADD, 8, R(RSP), 8);
	xMovRR(e, 8, RDX, RAX);
	xCall(e, jc->reload);
	xTest(e, 8, R(RDX), RDX);
	xJcc(e, CC_E, jc->bail);
	xAluI(e, X_ADD, 8, R(RSP), 8);
	xJmpR(e, RDX);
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
		xRet(e);
		jc->flagsIn = routine(e, "flagsIn");
		emitFlagsIn(e);
		xRet(e);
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
		c->e.p = c->e.end + 1;
	}
}

static void flush(struct Compiler* c) {
	if (c->pending) {
		xAluI(&c->e, X_SUB, 4, R(LEFT), c->pending);
		c->pending = 0;
	}
}

// Calls a routine that may bail
static void callMem(struct Compiler* c, const struct Inst* in, const uint8_t* to) {
	xCall(&c->e, to);
	jitAddSite(c->jit, c->e.p, in->address, (unsigned) c->pending - 1);
}

static struct Opnd guest(const struct Compiler* c, int r) {
	return hostReg[r] >= 0 ? R(hostReg[r]) : regSlot(r);
}

static void loadGuest(struct Compiler* c, int dst, int r, const struct Inst* in) {
	if (r == 15) {
		xMovIKeepFlags(&c->e, dst, pcRead(in));
	} else if (hostReg[r] >= 0) {
		xMovRR(&c->e, 4, dst, hostReg[r]);
	} else {
		xLoad(&c->e, 4, dst, regSlot(r));
	}
}

static void storeGuest(struct Compiler* c, int r, int src) {
	if (hostReg[r] >= 0) {
		xMovRR(&c->e, 4, hostReg[r], src);
	} else {
		xStore(&c->e, 4, regSlot(r), src);
	}
}

static void storeGuestImm(struct Compiler* c, int r, uint32_t value) {
	if (hostReg[r] >= 0) {
		xMovIKeepFlags(&c->e, hostReg[r], value);
	} else {
		xStoreI(&c->e, 4, regSlot(r), value);
	}
}

// Skips the instruction when its condition fails: returns the jump to patch, or NULL.
static uint8_t* condSkip(struct Compiler* c, int cond) {
	struct Emitter* e = &c->e;
	if (cond == COND_AL) {
		return NULL;
	}
	if (cond == 0xF) {
		return xJmp(e, NULL);
	}
	if (cond < 8) {
		static const int mask[4] = { FX_Z, FX_C, FX_N, FX_V };
		xTestI(e, 4, R(FLAGS), (uint32_t) mask[cond >> 1]);
		return xJcc(e, (cond & 1) ? CC_NE : CC_E, NULL);
	}
	// The guest's flags into the host's: OF from al (1 + 7Fh overflows), the rest by SAHF.
	xMovRR(e, 4, RAX, FLAGS);
	xAluI(e, X_ADD, 1, R(RAX), 0x7F);
	xSahf(e);
	static const int fails[6] = { CC_BE, CC_A, CC_L, CC_GE, CC_LE, CC_G };
	if (cond < 0xA) {
		// HI and LS test x86's carry, which is a borrow: the opposite sense.
		xCmc(e);
	}
	return xJcc(e, fails[cond - 8], NULL);
}

// After an arithmetic operation: the host's flags into FLAGS (C inverted after a subtraction).
static void captureArithmetic(struct Compiler* c, bool borrow) {
	struct Emitter* e = &c->e;
	if (borrow) {
		xCmc(e);
	}
	xSetcc(e, CC_O, R(RAX));
	xLahf(e);
	xMovzx(e, FLAGS, 2, R(RAX));
}

// N and Z from a result register (not rax) of 4 or 8 bytes, C from the shifter (in dl for
// CARRY_REG), V kept.
static void captureLogical(struct Compiler* c, int result, int width, int carry) {
	struct Emitter* e = &c->e;
	xTest(e, width, R(result), result);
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

// ecx = the shifter operand, with its carry in dl when wanted.
static void shifter(struct Compiler* c, const struct Inst* in, bool wantCarry) {
	struct Emitter* e = &c->e;
	const struct Operand* op = &in->op2;
	if (op->isImm) {
		xMovI(e, RCX, op->imm);
		return;
	}
	loadGuest(c, RCX, op->rm, in);
	int const a = op->amount;
	switch (op->type) {
	case SHIFT_LSL:
		if (!a) {
			return;
		}
		xShiftI(e, X_SHL, 4, R(RCX), a);
		break;
	case SHIFT_LSR:
		if (!a) {
			if (wantCarry) {
				xBtI(e, 4, R(RCX), 31);
				xSetcc(e, CC_B, R(RDX));
			}
			xMovI(e, RCX, 0);
			return;
		}
		xShiftI(e, X_SHR, 4, R(RCX), a);
		break;
	case SHIFT_ASR:
		if (!a) {
			if (wantCarry) {
				xBtI(e, 4, R(RCX), 31);
				xSetcc(e, CC_B, R(RDX));
			}
			xShiftI(e, X_SAR, 4, R(RCX), 31);
			return;
		}
		xShiftI(e, X_SAR, 4, R(RCX), a);
		break;
	default:
		if (!a) {
			xBtI(e, 4, R(FLAGS), 8);
			xShiftI(e, X_RCR, 4, R(RCX), 1);
		} else {
			xShiftI(e, X_ROR, 4, R(RCX), a);
		}
		break;
	}
	if (wantCarry) {
		xSetcc(e, CC_B, R(RDX));
	}
}

// A jump to the address in eax, in the instruction set the code is in
static void jumpEax(struct Compiler* c) {
	struct Emitter* const e = &c->e;
	xMovRR(e, 4, RCX, RAX);
	xAluI(e, X_AND, 4, R(RCX), ~1);
	if (c->thumb) {
		xAluI(e, X_OR, 4, R(RCX), 1);
	}
	flush(c);
	xJmp(e, c->jc->dispatch);
}

// A jump to the address in eax, in the instruction set its bit 0 says
static void interworkEax(struct Compiler* c) {
	struct Emitter* const e = &c->e;
	xTestI(e, 1, R(RAX), 1);
	uint8_t* const same = xJcc(e, c->thumb ? CC_NE : CC_E, NULL);
	xAluI(e, X_XOR, 4, CPSR, PSR_T);
	patchHere(e, same);
	xMovRR(e, 4, RCX, RAX);
	flush(c);
	xJmp(e, c->jc->dispatch);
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
	if (shiftsByReg(in)) {
		loadGuest(c, RAX, in->op2.rm, in);
		loadGuest(c, RCX, in->op2.rs, in);
		xCall(e, c->jc->shift[in->op2.type]);
		xMovRR(e, 4, RCX, RAX);
	} else {
		shifter(c, in, pack && logical && carry == CARRY_REG);
	}
	if (op != ALU_MOV && op != ALU_MVN) {
		loadGuest(c, RAX, in->rn, in);
	}
	bool borrow = false;
	switch (op) {
	case ALU_AND:
	case ALU_TST:
		xAluRR(e, X_AND, 4, R(RAX), RCX);
		break;
	case ALU_EOR:
	case ALU_TEQ:
		xAluRR(e, X_XOR, 4, R(RAX), RCX);
		break;
	case ALU_ORR:
		xAluRR(e, X_OR, 4, R(RAX), RCX);
		break;
	case ALU_BIC:
		xNot(e, 4, R(RCX));
		xAluRR(e, X_AND, 4, R(RAX), RCX);
		break;
	case ALU_MOV:
		xMovRR(e, 4, RAX, RCX);
		break;
	case ALU_MVN:
		xNot(e, 4, R(RCX));
		xMovRR(e, 4, RAX, RCX);
		break;
	case ALU_ADD:
	case ALU_CMN:
		xAluRR(e, X_ADD, 4, R(RAX), RCX);
		break;
	case ALU_SUB:
	case ALU_CMP:
		xAluRR(e, X_SUB, 4, R(RAX), RCX);
		borrow = true;
		break;
	case ALU_RSB:
		xAluRR(e, X_SUB, 4, R(RCX), RAX);
		xMovRR(e, 4, RAX, RCX);
		borrow = true;
		break;
	case ALU_ADC:
		xBtI(e, 4, R(FLAGS), 8);
		xAluRR(e, X_ADC, 4, R(RAX), RCX);
		break;
	case ALU_SBC:
		xBtI(e, 4, R(FLAGS), 8);
		xCmc(e);
		xAluRR(e, X_SBB, 4, R(RAX), RCX);
		borrow = true;
		break;
	default:
		xBtI(e, 4, R(FLAGS), 8);
		xCmc(e);
		xAluRR(e, X_SBB, 4, R(RCX), RAX);
		xMovRR(e, 4, RAX, RCX);
		borrow = true;
		break;
	}
	// The result in ecx; mov leaves the host's flags alone.
	xMovRR(e, 4, RCX, RAX);
	if (pack) {
		if (logical) {
			captureLogical(c, RCX, 4, carry);
		} else {
			captureArithmetic(c, borrow);
		}
	}
	if (in->rd == 15) {
		xMovRR(e, 4, RAX, RCX);
		jumpEax(c);
	} else if (!isTest(op)) {
		storeGuest(c, in->rd, RCX);
	}
	if (skip) {
		patchHere(e, skip);
	}
}

// Leaves an instruction to the interpreter; true when what follows in the block is never come to
static bool emitInterpret(struct Compiler* c, const struct Inst* in) {
	if (systemCall(c->core, in)) {
		xMovI(&c->e, RCX, in->address);
		xMovI(&c->e, RDX, (uint32_t) c->pending);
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

// A load or store's base: r15 is word-aligned in Thumb.
static void loadBase(struct Compiler* c, int dst, const struct Inst* in) {
	if (in->rn == 15) {
		xMovIKeepFlags(&c->e, dst, in->thumb ? pcRead(in) & ~3u : pcRead(in));
	} else {
		loadGuest(c, dst, in->rn, in);
	}
}

// ecx = a load or store's offset, as ARM(offsetOf) makes it.
static void memOffset(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	const struct Operand* op = &in->op2;
	loadGuest(c, RCX, op->rm, in);
	int const a = op->amount;
	switch (op->type) {
	case SHIFT_LSL:
		if (a) {
			xShiftI(e, X_SHL, 4, R(RCX), a);
		}
		break;
	case SHIFT_LSR:
		if (a) {
			xShiftI(e, X_SHR, 4, R(RCX), a);
		} else {
			xMovI(e, RCX, 0);
		}
		break;
	case SHIFT_ASR:
		xShiftI(e, X_SAR, 4, R(RCX), a ? a : 31);
		break;
	default:
		if (a) {
			xShiftI(e, X_ROR, 4, R(RCX), a);
		} else {
			xBtI(e, 4, R(FLAGS), 8);
			xShiftI(e, X_RCR, 4, R(RCX), 1);
		}
		break;
	}
}

// eax = a load or store's base moved by the offset; ecx = its address.
static void memAddress(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->op2.isImm) {
		loadBase(c, RCX, in);
		xLea(e, 4, RAX, M(RCX, in->up ? (int32_t) in->op2.imm : -(int32_t) in->op2.imm));
	} else {
		memOffset(c, in);
		loadBase(c, RAX, in);
		xAluRR(e, in->up ? X_ADD : X_SUB, 4, R(RAX), RCX);
		loadBase(c, RCX, in);
	}
	if (in->pre) {
		xMovRR(e, 4, RCX, RAX);
	}
}

// LDRD and STRD: two words from the address with its low bits clear, registers changed after both
static void emitMemDouble(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	memAddress(c, in);
	xAluI(e, X_AND, 4, R(RCX), ~3);
	xStore(e, 4, slot(SLOT_ADDRESS), RCX);
	xStore(e, 4, slot(SLOT_MOVED), RAX);
	int const kind = in->load ? MEM_LOAD32 : MEM_STORE32;
	if (!in->load) {
		loadGuest(c, RDX, in->rd, in);
	}
	callMem(c, in, c->jc->mem[kind]);
	xStore(e, 4, slot(SLOT_VALUE), RAX);
	xLoad(e, 4, RCX, slot(SLOT_ADDRESS));
	xAluI(e, X_ADD, 4, R(RCX), 4);
	if (!in->load) {
		loadGuest(c, RDX, in->rd + 1, in);
	}
	callMem(c, in, c->jc->mem[kind]);
	if (in->writeback) {
		xLoad(e, 4, RCX, slot(SLOT_MOVED));
		storeGuest(c, in->rn, RCX);
	}
	if (in->load) {
		xLoad(e, 4, RCX, slot(SLOT_VALUE));
		storeGuest(c, in->rd, RCX);
		storeGuest(c, in->rd + 1, RAX);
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
			xMovI(e, RDX, pcRead(in) + 4);
		} else {
			loadGuest(c, RDX, in->rd, in);
		}
	}
	if (in->writeback) {
		xStore(e, 4, slot(SLOT_MOVED), RAX);
	}
	callMem(c, in, c->jc->mem[memKind(in)]);
	if (in->writeback) {
		xLoad(e, 4, RCX, slot(SLOT_MOVED));
		storeGuest(c, in->rn, RCX);
	}
	if (jumps) {
		int const pending = c->pending;
		interworkEax(c);
		c->pending = pending;
	} else if (in->load) {
		storeGuest(c, in->rd, RAX);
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
	loadGuest(c, RAX, in->rn, in);
	xLea(e, 4, RCX, M(RAX, transferStart(in)));
	if (in->writeback) {
		xStore(e, 4, slot(SLOT_MOVED), RCX);
	}
	xAluI(e, X_AND, 4, R(RCX), ~3);
	if (count > 1) {
		xLea(e, 4, RAX, M(RCX, 4 * (count - 1)));
		xAluRR(e, X_XOR, 4, R(RAX), RCX);
		xShiftI(e, X_SHR, 4, R(RAX), 12);
		addStub(c, xJcc(e, CC_NE, NULL), in->address, NULL, c->pending - 1);
	}
	callMem(c, in, c->jc->probe[!in->load]);
	xAluRR(e, X_ADD, 8, R(RAX), RCX);
	int words = 0;
	for (int i = 0; i < 16; ++i) {
		if (!(in->list & (1u << i))) {
			continue;
		}
		struct Opnd const at = M(RAX, 4 * words++);
		if (in->load) {
			xLoad(e, 4, RDX, at);
			storeGuest(c, i, RDX);
		} else {
			if (i == 15) {
				xMovI(e, RDX, pcRead(in) + (in->thumb ? 2 : 4));
			} else {
				loadGuest(c, RDX, i, in);
			}
			xStore(e, 4, at, RDX);
		}
	}
	if (in->writeback) {
		xLoad(e, 4, RCX, slot(SLOT_MOVED));
		xAluI(e, X_ADD, 4, R(RCX), transferEnd(in) - transferStart(in));
		storeGuest(c, in->rn, RCX);
	}
	if (in->load && (in->list & 0x8000)) {
		int const pending = c->pending;
		xLoad(e, 4, RAX, regSlot(15));
		interworkEax(c);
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
	loadGuest(c, RAX, in->thumb ? in->rs : in->rm, in);
	loadGuest(c, RCX, in->thumb ? in->rd : in->rs, in);
	xImul(e, 4, RAX, R(RCX));
	if (in->accumulate) {
		xAluRM(e, X_ADD, 4, RAX, guest(c, in->rn));
	}
	xMovRR(e, 4, RCX, RAX);
	if (in->setFlags && c->flagsLive) {
		captureLogical(c, RCX, 4, CARRY_SAME);
	}
	storeGuest(c, in->rd, RCX);
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMull(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	loadGuest(c, RAX, in->rm, in);
	loadGuest(c, RCX, in->rs, in);
	if (in->signedMul) {
		xMovsxd(e, RAX, R(RAX));
		xMovsxd(e, RCX, R(RCX));
	}
	xImul(e, 8, RAX, R(RCX));
	if (in->accumulate) {
		loadGuest(c, RDX, in->rdHi, in);
		xShiftI(e, X_SHL, 8, R(RDX), 32);
		loadGuest(c, RCX, in->rd, in);
		xAluRR(e, X_OR, 8, R(RDX), RCX);
		xAluRR(e, X_ADD, 8, R(RAX), RDX);
	}
	xMovRR(e, 8, RCX, RAX);
	if (in->setFlags && c->flagsLive) {
		captureLogical(c, RCX, 8, CARRY_SAME);
	}
	storeGuest(c, in->rd, RCX);
	xShiftI(e, X_SHR, 8, R(RCX), 32);
	storeGuest(c, in->rdHi, RCX);
	if (skip) {
		patchHere(e, skip);
	}
}

// The signed top or bottom half of a register, as bit 5 (x) or 6 (y) of the opcode picks.
static void smulHalf(struct Emitter* e, int reg, bool top) {
	if (top) {
		xShiftI(e, X_SAR, 4, R(reg), 16);
	} else {
		xMovsx(e, reg, 2, R(reg));
	}
}

// Rd = eax + Rn, setting Q when the sum overflows; changes eax and edx.
static void smulAccumulate(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	xAluRM(e, X_ADD, 4, RAX, guest(c, in->rn));
	xSetcc(e, CC_O, R(RDX));
	xMovzx(e, RDX, 1, R(RDX));
	xShiftI(e, X_SHL, 4, R(RDX), 27);
	xAluRR(e, X_OR, 4, CPSR, RDX);
	storeGuest(c, in->rd, RAX);
}

static void emitSmul(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	bool const xTop = in->opcode & 0x20;
	loadGuest(c, RAX, in->rm, in);
	loadGuest(c, RCX, in->rs, in);
	smulHalf(e, RCX, in->opcode & 0x40);
	if (in->op == 0x9) {
		// Rm times the half, bits 47-16 of the 48-bit product.
		xMovsxd(e, RAX, R(RAX));
		xMovsxd(e, RCX, R(RCX));
		xImul(e, 8, RAX, R(RCX));
		xShiftI(e, X_SAR, 8, R(RAX), 16);
		if (xTop) {
			storeGuest(c, in->rd, RAX);
		} else {
			smulAccumulate(c, in);
		}
	} else {
		smulHalf(e, RAX, xTop);
		xImul(e, 4, RAX, R(RCX));
		if (in->op == 0x8) {
			smulAccumulate(c, in);
		} else if (in->op == 0xA) {
			// RdHi is in the Rd field, RdLo in the accumulator's.
			xMovsxd(e, RAX, R(RAX));
			loadGuest(c, RDX, in->rd, in);
			xShiftI(e, X_SHL, 8, R(RDX), 32);
			loadGuest(c, RCX, in->rn, in);
			xAluRR(e, X_OR, 8, R(RDX), RCX);
			xAluRR(e, X_ADD, 8, R(RAX), RDX);
			storeGuest(c, in->rn, RAX);
			xShiftI(e, X_SHR, 8, R(RAX), 32);
			storeGuest(c, in->rd, RAX);
		} else {
			storeGuest(c, in->rd, RAX);
		}
	}
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitClz(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	loadGuest(c, RCX, in->rm, in);
	xBsr(e, 4, RAX, R(RCX));
	xMovI(e, RDX, 63);
	xCmov(e, CC_E, 4, RAX, R(RDX));
	xAluI(e, X_XOR, 4, R(RAX), 31);
	storeGuest(c, in->rd, RAX);
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMrs(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	xCall(e, c->jc->flagsOut);
	xLoad(e, 4, RCX, in->spsr ? SPSR : CPSR);
	storeGuest(c, in->rd, RCX);
	if (skip) {
		patchHere(e, skip);
	}
}

static void emitMsrFlags(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* skip = condSkip(c, in->cond);
	uint32_t const mask = in->fieldMask & 0xF8000000;
	xCall(e, c->jc->flagsOut);
	if (in->op2.isImm) {
		xMovI(e, RCX, in->op2.imm & mask);
	} else {
		loadGuest(c, RCX, in->op2.rm, in);
		xAluI(e, X_AND, 4, R(RCX), (int32_t) mask);
	}
	xAluI(e, X_AND, 4, CPSR, (int32_t) ~mask);
	xAluRR(e, X_OR, 4, CPSR, RCX);
	xCall(e, c->jc->flagsIn);
	if (skip) {
		patchHere(e, skip);
	}
}

// SWP
static void emitSwap(struct Compiler* c, const struct Inst* in) {
	struct Emitter* const e = &c->e;
	uint8_t* const skip = condSkip(c, in->cond);
	loadGuest(c, RCX, in->rn, in);
	callMem(c, in, c->jc->mem[in->size == 4 ? MEM_LOAD32 : MEM_LOAD8]);
	xStore(e, 4, slot(SLOT_VALUE), RAX);
	loadGuest(c, RCX, in->rn, in);
	loadGuest(c, RDX, in->rm, in);
	callMem(c, in, c->jc->mem[in->size == 4 ? MEM_STORE32 : MEM_STORE8]);
	xLoad(e, 4, RCX, slot(SLOT_VALUE));
	storeGuest(c, in->rd, RCX);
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
	loadGuest(c, RAX, in->rm, &from);
	if (in->link) {
		storeGuestImm(c, 14, in->thumb ? (in->address + 2) | 1 : in->address + 4);
	}
	interworkEax(c);
	if (skip) {
		patchHere(e, skip);
	}
}

// Goes on to the block at target
static void goOn(struct Compiler* c, uint32_t target, bool thumb) {
	struct Emitter* const e = &c->e;
	flush(c);
	uint8_t* const site = xJmp(e, NULL);
	addStub(c, site, (target & ~1u) + (thumb ? 2 : 4), c->jc->look, 0);
	if (*c->linkCount < MAX_LINKS) {
		c->links[(*c->linkCount)++] = (struct JitLink) { .key = (target & ~1u) | thumb, .site = site - 1 };
	}
}

// A reading loop's branch back: when the registers it writes and the flags are as the last pass left them, all the passes
// that fit are taken as run; otherwise they are kept for the next pass
static void emitIdleLoop(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	struct JitIdle* idle = &c->block->idle;
	struct Opnd const valid = M(RAX, (int32_t) offsetof(struct JitIdle, valid));
	xMovI64(e, RAX, (uint64_t) (uintptr_t) idle);
	xAluI(e, X_CMP, 1, valid, 0);
	uint8_t* keeps[18];
	int keepCount = 0;
	keeps[keepCount++] = xJcc(e, CC_E, NULL);
	for (int r = 0; r < 15; ++r) {
		if (idle->written >> r & 1) {
			loadGuest(c, RCX, r, in);
			xAluRM(e, X_CMP, 4, RCX, M(RAX, (int32_t) (offsetof(struct JitIdle, regs) + 4 * (size_t) r)));
			keeps[keepCount++] = xJcc(e, CC_NE, NULL);
		}
	}
	if (idle->written >> 16 & 1) {
		xMovRR(e, 4, RCX, FLAGS);
		xAluI(e, X_AND, 4, R(RCX), FX_ALL);
		xAluRM(e, X_CMP, 4, RCX, M(RAX, (int32_t) (offsetof(struct JitIdle, regs) + 64)));
		keeps[keepCount++] = xJcc(e, CC_NE, NULL);
	}
	// All the passes that fit are taken as run
	xMovRR(e, 4, RAX, LEFT);
	xMovI(e, RDX, 0);
	xMovI(e, RCX, c->block->count);
	xDiv(e, 4, R(RCX));
	xMovRR(e, 4, LEFT, RDX);
	xJmp(e, c->loop);
	for (int i = 0; i < keepCount; ++i) {
		patchHere(e, keeps[i]);
	}
	for (int r = 0; r < 15; ++r) {
		if (idle->written >> r & 1) {
			loadGuest(c, RCX, r, in);
			xStore(e, 4, M(RAX, (int32_t) (offsetof(struct JitIdle, regs) + 4 * (size_t) r)), RCX);
		}
	}
	xMovRR(e, 4, RCX, FLAGS);
	xAluI(e, X_AND, 4, R(RCX), FX_ALL);
	xStore(e, 4, M(RAX, (int32_t) (offsetof(struct JitIdle, regs) + 64)), RCX);
	xStoreI(e, 1, valid, 1);
	xJmp(e, c->loop);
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
		xAluI(e, X_OR, 4, CPSR, PSR_T);
		goOn(c, in->target, true);
	} else if (in->kind == I_BLX2) {
		// Thumb's BLX, second half, to ARM.
		if (!bl1) {
			loadGuest(c, RAX, 14, in);
			xAluI(e, X_ADD, 4, R(RAX), (int32_t) in->target);
			xAluI(e, X_AND, 4, R(RAX), ~3);
		}
		storeGuestImm(c, 14, (in->address + 2) | 1);
		xAluI(e, X_AND, 4, CPSR, ~PSR_T);
		if (bl1) {
			goOn(c, (bl1->target + in->target) & ~3u, false);
		} else {
			xMovRR(e, 4, RCX, RAX);
			xJmp(e, c->jc->dispatch);
		}
	} else if (bl1) {
		// Thumb's BL, second half: the target is known when the first half came just before.
		storeGuestImm(c, 14, (in->address + 2) | 1);
		goOn(c, bl1->target + in->target, true);
	} else {
		loadGuest(c, RAX, 14, in);
		xAluI(e, X_ADD, 4, R(RAX), (int32_t) in->target);
		storeGuestImm(c, 14, (in->address + 2) | 1);
		jumpEax(c);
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
		xMovI64(e, RAX, (uint64_t) (uintptr_t) &block->idle.valid);
		xStoreI(e, 1, M(RAX, 0), 0);
	}
	// All of it runs, or, with fewer instructions left, none. (These first bytes are what a jump to leave replaces)
	c->loop = block->guard = e->p;
	xAluI(e, X_CMP, 4, R(LEFT), count);
	addStub(c, xJcc(e, CC_L, NULL), r15, c->jc->rest, 0);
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
			ended = emitInterpret(c, in);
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
				xStoreI(e, 4, regSlot(15), s->r15);
				xJmp(e, s->to);
			} else {
				xCall(e, c->jc->bail);
				jitAddSite(jit, e->p, s->r15, (unsigned) s->before);
			}
		}
		if (e->p <= e->end) {
			patchRel32(site, s->site);
		}
	}
	block->leave = e->p;
	xStoreI(e, 4, regSlot(15), r15);
	xJmp(e, c->jc->look);
	if (e->p > e->end) {
		jit->siteCount = siteCount;
		return false;
	}
	jit->codeNext = (uint8_t*) (((uintptr_t) e->p + 15) & ~(uintptr_t) 15);
	return true;
}
