/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_PLUG_UNSP_JIT_H
#define ARQ_PLUG_UNSP_JIT_H

#include "unsp.h"

#include <stdbool.h>
#include <stdint.h>

// A recompiler for the µ'nSP 2.0, for AArch64 and, through Arqulators' x64a64.h, x86-64. It runs beside unsp.inc's
// interpreter and gives the same results to the cycle: compiled code reads and writes plain memory only, and leaves
// just before an instruction that would do anything else (a register, an interrupt enable, code being overwritten) for
// the interpreter to run that one.

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#if (defined(__aarch64__) || defined(__x86_64__)) && !defined(_WIN32) && (!defined(__APPLE__) || TARGET_OS_OSX)
#define UNSP_JIT 1
#else
#define UNSP_JIT 0
#endif

enum { UNSP_JIT_RAM = 0x7000, UNSP_JIT_PAGE = 0x8000 }; // the words of RAM at 0; the page tables' pages
enum { UNSP_JIT_GRAIN = 64 };                           // the words a flag for code stands for

// The memory it's given. The CPU's addresses below UNSP_JIT_RAM are ram; a page of the rest is at readPage and
// writePage, NULL for one that isn't plain memory or isn't known yet. The code it compiles may be anywhere in
// readPage; what's within big, the memory that can be written, is watched: flagPage has each writable page's flags
struct UnspJitMemory {
	uint16_t* ram;
	uint16_t* big;
	uint32_t bigWords;
	const uint16_t* const* readPage;
	uint16_t* const* writePage;
	const uint8_t** flagPage;
};

struct UnspJit;

// NULL if there's no recompiler for this machine or no memory for its code
struct UnspJit* unspJitNew(const struct UnspJitMemory* memory);
void unspJitFree(struct UnspJit* j);
// Everything compiled is dropped: big may have changed all over
void unspJitFlush(struct UnspJit* j);
// readPage has changed
void unspJitMoved(struct UnspJit* j);
// The flags for big, a byte to each UNSP_JIT_GRAIN words
const uint8_t* unspJitFlags(const struct UnspJit* j);
// Before a word of big whose flag is set is written
void unspJitWritten(struct UnspJit* j, const uint16_t* at, uint16_t v);

// Runs c while instructions may start: left is the cycles until none may. No interrupt may be due. Gives the cycles
// used. The interpreter runs the next instruction, if there's still time for one, or with *tail all that are left
uint32_t unspJitRun(struct UnspJit* j, struct Unsp* c, uint32_t left, bool* tail);

#endif
