/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "jit.h"

// For hosts no backend is written for: the interpreter runs everything

bool plxJitCreate(struct Plx* m) { return false; }
void plxJitDestroy(struct Plx* m) {}
int32_t plxJitRun(struct Plx* m) { return m->left; }
void plxJitFlush(struct Plx* m) {}
void plxJitRemap(struct Plx* m) {}
void plxJitWrote(struct Plx* m, uint32_t offset, uint32_t size) {}
bool plxJitHolds(const struct Plx* m, uint32_t offset, uint32_t size) { return false; }
void plxJitRemapPage(struct Plx* m, uint32_t address) {}
void plxJitSpace(struct Plx* m, uint32_t tables) {}
