/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ARQPLUG_POLLUX_JIT_H
#define ARQPLUG_POLLUX_JIT_H

#ifndef JIT_SETTING   // (another machine's, compiled again for it: ../gparm/a9/machine.h)
#include "pollux.h"
#define JIT_SETTING "PLX_JIT"   // the environment's say
#endif

// The recompiler, arqPALM's (laid out as arqGBA's): blocks of instructions compiled once, linked to one another, and dropped when
// the memory they came from is written. It does what the interpreter does, instruction for instruction: whatever isn't plain memory
// and registers (the chip, faults, changes of mode, writes to code) it leaves to that, one instruction at a time. Linux gives each
// program an address space of its own, so code is kept apart for each of the last few and for the kernel

// False without one: no memory, or PLX_JIT=step in the environment, for the interpreter alone. With PLX_JIT=0, and on hosts no
// backend is written for, blocks become operations that C runs instead of the host's own code
bool plxJitCreate(struct Plx*);
void plxJitDestroy(struct Plx*);
// Runs compiled code from r15 on for up to m->left instructions, counting them; returns how many the interpreter is to run
// before it is worth asking again
int32_t plxJitRun(struct Plx*);
// Drops everything compiled
void plxJitFlush(struct Plx*);
// The memory map may have changed: what was compiled stays if its code is still where it was
void plxJitRemap(struct Plx*);
// The same of one page
void plxJitRemapPage(struct Plx*, uint32_t address);
// Another program's address space is in use, by where its tables are
void plxJitSpace(struct Plx*, uint32_t tables);
// Bytes of RAM in a page with compiled code (m->codePages) changed
void plxJitWrote(struct Plx*, uint32_t offset, uint32_t size);
// Other bytes are about to take the RAM's place, all of them: code stays where they are the same
void plxJitLoading(struct Plx*, const uint8_t* ram);
// Whether any of them were compiled
bool plxJitHolds(const struct Plx*, uint32_t offset, uint32_t size);

#endif
