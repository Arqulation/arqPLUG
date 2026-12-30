/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "cmjit.h"

// For hosts without a backend: the interpreter runs everything

bool cmJitCreate(struct GpArm* m) { (void) m; return false; }
void cmJitDestroy(struct GpArm* m) { (void) m; }
bool cmJitRun(struct GpArm* m) { (void) m; return true; }
void cmJitFlush(struct GpArm* m) { (void) m; }
void cmJitWrote(struct GpArm* m, uint32_t offset, uint32_t size) { (void) m; (void) offset; (void) size; }
