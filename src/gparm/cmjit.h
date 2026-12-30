/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ARQPLUG_GPARM_CMJIT_H
#define ARQPLUG_GPARM_CMJIT_H

#include "gparm.h"

// The Cortex-M4's recompiler, laid out as the Pollux's: blocks of instructions compiled once, linked to one another, and dropped
// when the memory they came from is written. It does what cortexm.inc does, instruction for instruction. Whatever isn't plain
// memory and registers (the chip's own registers, exceptions, writes to code, the rarer instructions) it leaves to that, one
// instruction at a time

// False without one: a host none is written for, no memory, or GPARM_JIT=0 in the environment
bool cmJitCreate(struct GpArm*);
void cmJitDestroy(struct GpArm*);
// Runs compiled code from r15 on while there are instructions left (m->left, counted down). The interpreter is to run the next one
// when it comes back; true when it may as well run all that are left
bool cmJitRun(struct GpArm*);
// Drops everything compiled
void cmJitFlush(struct GpArm*);
// Bytes changed in a line of memory with compiled code (m->codeLines), by their place there
void cmJitWrote(struct GpArm*, uint32_t offset, uint32_t size);

#endif
