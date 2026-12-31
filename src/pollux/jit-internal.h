/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ARQPLUG_POLLUX_JIT_INTERNAL_H
#define ARQPLUG_POLLUX_JIT_INTERNAL_H

#include "../../arqulators/cpu/arm/arm.h"
#include "jit.h"

#include <stddef.h>

// The recompiler's own structures, and what jit.c and the backends share. Code is kept apart (struct JitCore) for the kernel and for each
// program, as they see memory differently; compiled code never goes from one to the other

enum {
	MAX_INSTS = 64,
	// The kernel's is 1; the rest are the programs' last run
	JIT_CORES = 6,
	JIT_KERNEL = 1,
	MAX_BLOCKS = 1 << 15,
	MAX_SITES = 1 << 19,
	SITE_CACHE_SIZE = 1024,
	// The code memory, the backend's shared routines first and blocks after them. A block takes at most BLOCK_ROOM; with less
	// left, the code memory is emptied
	CODE_SIZE = 32 << 20,
	BLOCK_ROOM = 64 << 10,
	MAX_LINKS = 4,
	JIT_TABLE_BITS = 16,
	RAM_PAGES = PLX_RAM >> 12,
	// The code page of what is never written
	PAGE_FIXED = -1,
};

// Why compiled code came back
enum JitExit {
	EXIT_LOOK,   // r15 is set, to code that isn't linked yet
	EXIT_REST,   // r15 is set, to a block with more instructions than are left
	EXIT_SITE,   // the interpreter is to run the instruction at m->jitSite
};

// Keys are the address with bit 0 set for Thumb; tables have them by their low bits
static inline uint32_t jitSlot(uint32_t key) { return key >> 1 & ((1u << JIT_TABLE_BITS) - 1); }

// For compiled code's indirect jumps: by jitSlot of the key, the key and its block's code. Any address may be jumped to, so
// one with none has a key that belongs in another slot
struct JitEntry {
	uint32_t key;
	uint32_t unused;
	uint8_t* entry;
};
static inline uint32_t noKey(uint32_t slot) { return (slot ^ 1) << 1; }

// A loop that only reads: a block ending in a branch back to its start, with loads and register operations alone. When the
// registers it writes (and the flags) come out of a pass as they came out of the one before, so will they from every pass
// until the slice ends
struct JitIdle {
	// Registers written (bit 16 for the flags), and the values after the last pass
	uint32_t written;
	bool valid;
	uint32_t regs[17];
};

// A place where a block goes on to another, by key, to be pointed at that block's code
struct JitLink {
	uint32_t key;
	uint8_t* site;
};

struct Block {
	uint32_t key;
	int page;
	// The bytes of the page it was compiled from
	uint16_t start, end;
	uint16_t count;
	bool valid;
	bool isIdle;
	// Its code; where a branch to leave is put when the code it came from changes; and leave, which sets r15 to the block's
	// address and goes back
	uint8_t* entry;
	uint8_t* guard;
	uint8_t* leave;
	// The next block (index + 1) in the same slot of the table, 0 for none
	uint32_t next;
	// The page's bytes, for constants read from the ROM
	const uint8_t* host;
	struct JitIdle idle;
};

// Where blocks go on to a key, so the sites can be pointed at its block when it is compiled
struct LinkSites {
	uint32_t key;
	bool used;
	uint32_t count, capacity;
	uint8_t** sites;
};

// A place in compiled code that may leave to the interpreter, by the return address of its call (in order, as the code memory
// fills): the instruction there, and how many before it aren't counted yet
struct JitSite {
	uint32_t at, pc, before;
	bool idle;   // in a reading loop, whose passes may be left out
};

struct PlxMapped {
	uint32_t first, second, rights;
};

// A page of addresses that code was compiled at, and the memory it was then
struct CodeMap {
	uint32_t address;
	const uint8_t* host;
	struct PlxMapped how;
};

// How many of a core's pages of code were found where they were, with the domains as they were and at which number of mapsAt
struct JitSeen {
	uint32_t domains, at, checked;
};
enum { JIT_SEEN = 4 };

struct JitCore {
	struct Block* blocks;
	uint32_t blockCount;
	uint32_t table[1 << JIT_TABLE_BITS];
	struct LinkSites* links;
	uint32_t linksUsed;
	struct JitEntry* entries;
	// The backend's shared routines for this core: the CPU's registers, instructions left and flags out of and back into the
	// host's, the flags alone, the ways out (enum JitExit; bail takes its site from the return address), the jump to the
	// block of a key, the memory accesses by enum MemKind, an instruction of the system's, a page's host address for reading and for writing, and shifts by a
	// register
	uint8_t* spill;
	uint8_t* reload;
	uint8_t* flagsOut;
	uint8_t* flagsIn;
	uint8_t* look;
	uint8_t* rest;
	uint8_t* bail;
	uint8_t* dispatch;
	uint8_t* mem[8];
	uint8_t* system;
	uint8_t* probe[2];
	uint8_t* shift[4];
	// The program it is for, by its tables, and when it was last taken up
	uint32_t space, usedAt;
	struct CodeMap* maps;
	uint32_t mapCount, mapCapacity;
	struct JitSeen seen[JIT_SEEN];
	unsigned seenNow;
};

static inline bool jitPrivileged(int core) { return core == JIT_KERNEL; }

// Per page of RAM, the blocks compiled from it (core in bits 28 up, index below), and the bytes they span
struct PageBlocks {
	uint32_t* list;
	uint32_t count, capacity;
	uint16_t start, end;
};

struct PlxJit {
	// The host's own code, or rows of operations for C to run (ops/backend.c)
	bool native;
	uint8_t* code;
	uint8_t* codeStart;
	uint8_t* codeNext;
	uint8_t* codeEnd;
	// The way in from C: runs compiled code from entry until it leaves, and says why
	uint32_t (*enter)(struct Plx*, const uint8_t* entry);
	struct JitCore core[JIT_CORES];
	int user;   // the running program's
	uint32_t spaces;
	struct PageBlocks pages[RAM_PAGES];
	struct JitSite* sites;
	uint32_t siteCount;
	bool idleNow;   // the block being compiled is a reading loop
	const struct JitSite* siteCache[SITE_CACHE_SIZE];   // what was last found for an address (its low bits)
	// Another number whenever pages may be elsewhere
	uint32_t mapsAt;
};

// With PLX_PERFMAP set, names generated code for perf in /tmp/perf-<pid>.map, or in the file it names (one with a dot)
void jitNameCode(const void* start, const void* end, const char* name);
// Notes a site at the code address at
void jitAddSite(struct PlxJit*, const uint8_t* at, uint32_t pc, unsigned before);

// What compiled code calls when a page isn't among those last used (cpu.c). A load's value with bit 32 set, or 0 when the
// interpreter is to do it; whether a store was done; a page's host address less its own, or NULL
uint64_t plxJitLoad(struct Plx*, uint32_t address, uint32_t size, uint32_t isSigned);
uint32_t plxJitStore(struct Plx*, uint32_t address, uint32_t value, uint32_t size);
uint8_t* plxJitProbe(struct Plx*, uint32_t address, uint32_t write);
// In plxJitLoad and plxJitStore: how many instructions of this slice were left before the one that is running, or a negative number
// when that isn't known, or in a loop that may be cut short because all it reads stays the same
int32_t plxJitWhen(const struct Plx*);
bool plxJitSystemStep(struct Plx*, uint32_t address);
// Interrupts turned off or on, the mode staying as it is: all that most MSRs do, and done often enough to be worth a way of its own.
// False, and nothing done, for the rest
static inline bool jitQuickMsr(struct PlxCpu* cpu, const struct Inst* in) {
	if (in->kind != I_MSR || in->spsr || in->fieldMask != 0xFF) return false;
	uint32_t const value = in->op2.isImm ? in->op2.imm : cpu->r[in->op2.rm];
	if ((value ^ cpu->cpsr) & 0x3F) return false;
	cpu->cpsr = (cpu->cpsr & ~0xFFu) | (value & 0xFF);
	return true;
}
// Where the machine keeps the interrupts raised, and beside each word of them those turned off
#ifndef JIT_LINES
#define JIT_LINES { { offsetof(struct Plx, s.irqLines), offsetof(struct Plx, s.reg) + 0x810 }, { offsetof(struct Plx, s.irqLines) + 4, offsetof(struct Plx, s.reg) + 0x814 } }
#endif
// The same for compiled code to call, the instructions of the block up to it counted; returns the code to go on at, or NULL
// when it is left to the interpreter
const uint8_t* plxJitSystem(struct Plx*, uint32_t address, uint32_t count);
// The memory behind a page when all of it can be used alike, or NULL (cpu.c)
void plxForgetWrites(struct Plx*, const uint8_t* host);
void plxRefetch(struct Plx*);
struct PlxMapped plxMapped(struct Plx*, uint32_t address);
uint8_t* plxWholePage(struct Plx*, uint32_t address, bool write, bool privileged);

// The backend. Emits the shared routines at the start of the code memory and sets codeStart past them; false when this host
// has none
bool backendInit(struct PlxJit*);
// Compiles a block at codeNext and moves codeNext past it: fills in the block's entry, guard and leave, and its jumps on to
// other blocks (each leaving until linked). False when it didn't fit
bool backendCompile(struct PlxJit*, int core, struct Block*, const struct Inst*, struct JitLink* links, int* linkCount);
// Puts a jump at site, or points the one there somewhere else
void backendPatchJump(uint8_t* site, const void* target);

// The same for ops/backend.c, which every host has
bool opsInit(struct PlxJit*);
bool opsCompile(struct PlxJit*, int core, struct Block*, const struct Inst*, struct JitLink* links, int* linkCount);
void opsPatchJump(uint8_t* site, const void* target);

#endif
