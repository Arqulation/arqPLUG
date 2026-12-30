/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../jit-compile.h"

#include <stddef.h>
#include <string.h>

// For hosts where no code can be made: blocks become rows of small operations that C runs, Arqulators' for every ARM recompiler

typedef const struct PlxPage (*PageRows)[PLX_JIT_PAGES];

static inline int coreNow(const struct Plx* m) { return (m->s.cpu.cpsr & 0x1f) != MODE_USER ? JIT_KERNEL : m->jit->user; }
static inline PageRows rowsNow(const struct Plx* m) { return m->pages->page[(m->s.cpu.cpsr & 0x1f) != MODE_USER]; }

#define OPS_NAME(x) ops##x
#define OPS_MACHINE struct Plx
#define OPS_JIT struct PlxJit
#define OPS_CPU_TYPE struct PlxCpu
#define OPS_CPU(m) (&(m)->s.cpu)
#define OPS_CORES JIT_CORES
#define OPS_CORE(m) coreNow(m)
#define OPS_PAGE struct PlxPage
#define OPS_ROW PageRows
#define OPS_ROWS(m) rowsNow(m)
#define OPS_PLACE(rows, at, write) (&(rows)[write][(at) >> 12 & (PLX_JIT_PAGES - 1)])
#define OPS_LOAD plxJitLoad
#define OPS_STORE plxJitStore
#define OPS_PROBE plxJitProbe
#define OPS_SYSTEM plxJitSystem
#include "ops-backend.inc"
