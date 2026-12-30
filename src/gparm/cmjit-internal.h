/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ARQPLUG_GPARM_CMJIT_INTERNAL_H
#define ARQPLUG_GPARM_CMJIT_INTERNAL_H

#include "../../arqulators/cpu/arm/arm.h"
#include "cmjit.h"

#include <stddef.h>

// What cmjit.c and the backends share

enum {
	MAX_INSTS = 64,
	MAX_BLOCKS = 1 << 16,
	MAX_SITES = 1 << 19,
	SITE_CACHE_SIZE = 1024,
	// The code memory, the backend's shared routines first and blocks after them. A block takes at most BLOCK_ROOM; with less
	// left, the code memory is emptied
	CODE_SIZE = 32 << 20,
	BLOCK_ROOM = 64 << 10,
	MAX_LINKS = 4,
	JIT_TABLE_BITS = 16,
	CODE_LINES = GPARM_CODE_LINES,
};

// The instructions as they are compiled. What a kind doesn't use is 0
enum CmKind {
	K_OTHER,   // the interpreter's
	K_NOP,
	K_ALU,     // rd = rn op operand (rd 15: only the flags; rn 15: none), op as in the 32-bit forms (enum CmOp)
	K_SHIFT,   // rd = rn shifted by rm's low byte
	K_MUL,     // rd = rn * rm, added to ra or taken from it (ra 15: none)
	K_HIGH,    // rd = the upper half of rn * rm, with ra as in K_MUL and rounded or not (op)
	K_HALVES,  // rd = a half of rn (all of it for op 1, and then the product's bits 47-16) times one of rm, and ra
	K_LONG,    // ra and rd, low and high = rn * rm, added to them or not
	K_DIVIDE,
	K_EXTEND,  // rd = rn (15: none) + a byte or half of rm turned right by amount
	K_PACK,    // rd = a half of rn and one of rm, shifted
	K_FIELD,   // rd = bits of rn from amount on, imm of them
	K_INSERT,  // bits of rd from amount on, imm of them, = rn's lowest (15: 0)
	K_TOP,     // rd's upper half = imm
	K_ZEROS,   // rd = the zeros at the top of rm
	K_TURN,    // rd = rm with its bytes or bits turned round (op: REV, REV16, RBIT, REVSH)
	K_LIMIT,   // rd = rn shifted, no less than imm and no more than list, Q set when it was
	K_MEM,     // one load or store: at rn + imm, or rn + rm << amount, or (rn 15) at imm
	K_PAIR,    // two words, of ra and rd
	K_MANY,    // many registers, from rn + imm on, and rn moved by amount words (back)
	K_BRANCH,  // to imm
	K_ZERO,    // to imm if rn is 0, or isn't (op)
	K_GO,      // to rm, or to an exception's end
	K_JUMP,    // to rm, whatever it is
	K_TABLE,   // over as many halfwords as a byte or half at rn + rm says
};

enum CmOp { OP_AND, OP_BIC, OP_ORR, OP_ORN, OP_EOR, OP_ADD = 8, OP_ADC = 10, OP_SBC = 11, OP_SUB = 13, OP_RSB = 14 };
enum { CARRY_SAME, CARRY_0, CARRY_1, CARRY_REG };   // an operand's carry
enum { F_V = 1, F_C = 2, F_Z = 4, F_N = 8, F_ALL = 15 };

struct CmInst {
	uint32_t at;
	uint8_t kind, wide, cond, it;   // it: what is left of an IT block as this one comes
	uint8_t op, rd, rn, rm, ra;
	bool flags, isImm, load, sign, back, before, link, minus;   // before: the address is moved before it is used
	uint8_t type, amount, size, carry;
	int32_t words;
	uint32_t imm, list;
};

static inline uint32_t cmNext(const struct CmInst* in) { return in->at + (in->wide ? 4 : 2); }

enum MemKind { MEM_LOAD32, MEM_LOAD16, MEM_LOAD8, MEM_LOADS8, MEM_LOADS16, MEM_STORE32, MEM_STORE16, MEM_STORE8, MEM_KINDS };

static inline int accessSize(int kind) {
	return kind == MEM_LOAD32 || kind == MEM_STORE32 ? 4 : kind == MEM_LOAD8 || kind == MEM_LOADS8 || kind == MEM_STORE8 ? 1 : 2;
}
static inline bool isStore(int kind) { return kind >= MEM_STORE32; }
static inline int memKind(const struct CmInst* in) {
	if (!in->load) return in->size == 4 ? MEM_STORE32 : in->size == 2 ? MEM_STORE16 : MEM_STORE8;
	if (in->size == 4) return MEM_LOAD32;
	return in->size == 2 ? in->sign ? MEM_LOADS16 : MEM_LOAD16 : in->sign ? MEM_LOADS8 : MEM_LOAD8;
}

// Why compiled code came back
enum JitExit {
	EXIT_LOOK,   // r15 is set, to code that isn't linked yet
	EXIT_REST,   // r15 is set, to a block with more instructions than are left
	EXIT_SITE,   // the interpreter is to run the instruction at m->jitSite
};

static inline uint32_t jitSlot(uint32_t key) { return key >> 1 & ((1u << JIT_TABLE_BITS) - 1); }

// For compiled code's indirect jumps, by jitSlot: the address and its block's code (NO_KEY for none)
struct JitEntry {
	uint32_t key, unused;
	uint8_t* entry;
};
enum { NO_KEY = -1 };

// 64 KB of addresses as compiled code uses them: the host's address of the memory there, less their own, and the same of its lines
// in m->codeLines (by address / 256). NULL for what isn't memory
struct JitSegment {
	uint8_t* host;
	uint8_t* lines;
};

// A place where a block goes on to another, to be pointed at that block's code
struct JitLink {
	uint32_t key;
	uint8_t* site;
};

struct Block {
	uint32_t key;
	// The bytes of memory it was compiled from
	uint32_t start, end;
	uint16_t count;
	bool valid;
	// Its code; where a branch to leave is put when the code it came from changes; and leave, which sets r15 to the block's
	// address and goes back
	uint8_t* entry;
	uint8_t* guard;
	uint8_t* leave;
	uint32_t next;   // the next block (index + 1) in the same slot of the table, 0 for none
};

struct LinkSites {
	uint32_t key;
	bool used;
	uint32_t count, capacity;
	uint8_t** sites;
};

// A place in compiled code that may leave to the interpreter, by the return address of its call (in order, as the code memory
// fills): the instruction there, how many before it aren't counted yet, and what is left of its IT block
struct JitSite {
	uint32_t at, pc;
	uint8_t before, it;
};

// The blocks compiled from a line of memory (their indexes)
struct LineBlocks {
	uint32_t* list;
	uint32_t count, capacity;
};

struct CmJit {
	uint8_t* code;
	uint8_t* codeStart;
	uint8_t* codeNext;
	uint8_t* codeEnd;
	// The way in from C: runs compiled code from entry until it leaves, and says why
	uint32_t (*enter)(struct GpArm*, const uint8_t* entry);
	struct JitSegment* segments;
	struct Block* blocks;
	uint32_t blockCount;
	uint32_t table[1 << JIT_TABLE_BITS];
	struct LinkSites* links;
	uint32_t linksUsed;
	struct JitEntry* entries;
	// The backend's shared routines: the CPU's registers, instructions left and flags out of and back into the host's, the ways out
	// (enum JitExit; bail takes its site from the return address), the jump to the block of an address, the memory accesses by
	// enum MemKind, the host's address of up to 16 words for reading and for writing, and shifts by a register
	uint8_t* spill;
	uint8_t* reload;
	uint8_t* look;
	uint8_t* rest;
	uint8_t* bail;
	uint8_t* dispatch;
	uint8_t* mem[MEM_KINDS];
	uint8_t* probe[2];
	uint8_t* shift[4];
	struct LineBlocks* lines;
	struct JitSite* sites;
	uint32_t siteCount;
	const struct JitSite* siteCache[SITE_CACHE_SIZE];
	bool count;                 // (GPARM_JITLOG: what goes to the interpreter, by its first bits)
	uint32_t bails[1 << 16];
	uint64_t entered;
};

void cmJitName(const void* start, const void* end, const char* name);
void cmJitAddSite(struct CmJit*, const uint8_t* at, const struct CmInst* in, unsigned before);

// The flags a condition looks at, those an instruction writes, and those it reads. (An access to memory may leave to the interpreter
// with flags not worked out that later ones write again before anything reads them)
int cmCondReads(int cond);
int cmFlagsWritten(const struct CmInst*);

// The backend. Emits the shared routines at the start of the code memory and sets codeStart past them; false when this host
// has none
bool cmBackendInit(struct CmJit*);
// Compiles a block at codeNext and moves codeNext past it: fills in the block's entry, guard and leave, and its jumps on to
// other blocks (each leaving until linked). False when it didn't fit
bool cmBackendCompile(struct CmJit*, struct Block*, const struct CmInst*, const bool* live, struct JitLink* links, int* linkCount);
// Puts a jump at site, or points the one there somewhere else
void cmBackendPatchJump(uint8_t* site, const void* target);

#endif
