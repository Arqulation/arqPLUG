/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ARQPLUG_GPARM_A9_MACHINE_H
#define ARQPLUG_GPARM_A9_MACHINE_H

#include "../gparm.h"

// The ARM926's recompiler is the Pollux's (../../pollux/jit.c and its backends), compiled again for this machine: its names for
// the machine and its functions become this one's

#define Plx GpArm
#define PlxCpu GpArmCpu
#define PlxJit GpArmJit
#define PlxPage GpArmPage
#define PlxPages GpArmPages
#define PlxMapped GpArmMapped
#define PLX_RAM GPARM_SDRAM
#define PLX_JIT_PAGES GPARM_JIT_PAGES
#define JIT_SETTING "GPARM_JIT"
// Its RAM is at 0, and again with this bit of the address, over and over up to 0x10000000
#define JIT_FLAT 0x20000000u
// (with all of them held off by irqOff, one raised only makes a slower way of it)
#define JIT_LINES { { offsetof(struct GpArm, s.irqLines), offsetof(struct GpArm, s.irqMask) }, { offsetof(struct GpArm, s.fiqLines), offsetof(struct GpArm, s.fiqMask) } }

#define plxJitCreate gpArmJitCreate
#define plxJitDestroy gpArmJitDestroy
#define plxJitRun gpArmJitRun
#define plxJitFlush gpArmJitFlush
#define plxJitRemap gpArmJitRemap
#define plxJitRemapPage gpArmJitRemapPage
#define plxJitSpace gpArmJitSpace
#define plxJitWrote gpArmJitWrote
#define plxJitLoading gpArmJitLoading
#define plxJitHolds gpArmJitHolds
#define plxJitLoad gpArmJitLoad
#define plxJitStore gpArmJitStore
#define plxJitProbe gpArmJitProbe
#define plxJitWhen gpArmJitWhen
#define plxJitSystem gpArmJitSystem
#define plxJitSystemStep gpArmJitSystemStep
#define plxForgetWrites gpArmForgetWrites
#define plxRefetch gpArmRefetch
#define plxMapped gpArmMapped
#define plxWholePage gpArmWholePage
#define plxDecode gpArmDecode
#define plx_instEndsBlock gparm_instEndsBlock
#define jitNameCode gpArmJitNameCode
#define jitAddSite gpArmJitAddSite
#define backendInit gpArmBackendInit
#define backendCompile gpArmBackendCompile
#define backendPatchJump gpArmBackendPatchJump
#define opsInit gpArmOpsInit
#define opsCompile gpArmOpsCompile
#define opsPatchJump gpArmOpsPatchJump

#endif
