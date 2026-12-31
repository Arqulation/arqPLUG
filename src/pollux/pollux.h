/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A handheld on MagicEyes' Pollux: an ARM926EJ-S running Linux from NAND flash, 32 MB of SDRAM at 0 and the chip's registers
// at C0000000 (docs/notes/pollux.md)

enum { PLX_RAM = 32 << 20, PLX_WIDTH = 320, PLX_HEIGHT = 240, PLX_SOUND_RATE = 32000, PLX_TLB = 512 };
enum { PLX_PAGE = 2048 + 64, PLX_BLOCK = 64 * PLX_PAGE, PLX_BLOCKS = 2048, PLX_CART_BLOCKS = 512, PLX_CART_PAGE = 528 };
enum { PLX_PAGES = (PLX_BLOCKS + PLX_CART_BLOCKS) * 64, PLX_POOL = 8192 };   // the console's flash then the cartridge's, and how many pages can be kept written

enum { PLX_LEFT = 1, PLX_RIGHT = 2, PLX_UP = 4, PLX_DOWN = 8, PLX_L = 0x10, PLX_R = 0x80, PLX_A = 0x100, PLX_B = 0x200, PLX_MENU = 0x400, PLX_HINT = 0x800, PLX_PAUSE = 0x1000, PLX_LIGHT = 0x2000, PLX_POWER = 0x100000 };

struct PlxCpu {
	uint32_t r[16], cpsr, spsr;
	uint32_t bank[6][7];
	uint32_t bankSpsr[6];
	uint32_t prefetch[2];
	uint32_t mode;
	bool irqMasked;
	bool fetchSeq;
	bool halted;
};

// A DMA channel: the transfer under way, and those waiting
struct PlxDma {
	uint32_t job[5][4];   // from, to, bytes left, mode
	unsigned jobs;
};

// Everything a save state keeps, besides the RAM and the flash written
struct PlxState {
	struct PlxCpu cpu;
	uint32_t control, ttb, dac, dfsr, ifsr, far, pid;   // CP15
	uint32_t reg[0x20000 / 4];                          // C0000000 on, as written
	uint32_t timerCount[5], timerPart[5];
	uint64_t irqLines;
	uint8_t nandCmd, nandAddr[5], nandFill;
	uint32_t nandAt;
	uint8_t nandPage[PLX_PAGE];
	uint8_t i2cAt, i2cReg, codec[128];
	bool i2cFrom, i2cHere, spiIn;
	struct PlxDma dma[8];
	uint32_t soundPart;
	uint32_t pins[3];                                   // as last seen
	uint16_t palette[2][256];                           // the 3D unit's
	uint32_t cartPart;   // the part of a cartridge's page that's next: 0, 256 or 512
};

// What has been written to the flash, a page at a time: names, settings and progress. A save file is this as it is
struct PlxFlash {
	uint32_t mark;
	uint16_t map[PLX_PAGES];   // 0 as dumped, 1 erased, otherwise its place in the pool plus 2
	uint8_t pool[PLX_POOL][PLX_PAGE];
};

struct PlxTlb {
	uint32_t tag;   // the 4 KB page, with bit 0 set when valid
	uint32_t phys;
	uint8_t* host;  // its bytes, NULL for registers
};

// For compiled code: a page last used, its address (another number for none), and where it is in the host's memory less that
struct PlxPage {
	uint64_t tag;
	uint8_t* host;
};

enum { PLX_JIT_PAGES = 512, PLX_TAKEN = 256, PLX_PAGE_SETS = 4 };
struct PlxPages {
	struct PlxPage page[2][2][PLX_JIT_PAGES];   // [privileged][writing]
	uint16_t taken[PLX_TAKEN];                  // which of them are, to forget them all; more than fit when all may be
	unsigned takenCount;
	uint32_t domains;                           // as they were
};

struct Plx {
	// What compiled code uses comes first, in reach of its loads and stores
	int32_t left;            // instructions of this slice
	uintptr_t jitSite;       // where compiled code left for the interpreter
	struct PlxPages* pages;  // those that go with the domains as they are
	struct PlxState s;
	uint8_t* ram;
	uint8_t const* nand;
	uint8_t const* cart;   // a game's own flash, or none
	struct PlxFlash* flash;
	bool flashSeen;
	bool powerOn;                       // reset, and nothing has run since           // looked over since it came from outside
	bool taken[PLX_POOL];     // the pool's pages in use
	unsigned nextPage;
	struct PlxTlb tlb[2][2][PLX_TLB];   // user or not, read or write
	uint32_t runPage;                   // the page the program runs in, found allowed: with its mode's bit
	uint8_t const* runHost;             // and where its bytes are
	uint32_t before[15], op;            // the registers before this instruction, to put back if it faults
	jmp_buf fault;
	struct PlxJit* jit;                 // the recompiler (jit.h), NULL without
	uint8_t* codePages;                 // and the RAM's pages it has code from
	struct PlxPages pageSets[PLX_PAGE_SETS];
	unsigned nextSet;
	int16_t sound[2 * 2048];
	size_t sounds;
	uint32_t keys;   // pressed: PLX_LEFT and the rest
	char const* typed;
	bool debug;
	unsigned frames, stepsPerFrame;
};

bool plxInit(struct Plx* m, uint8_t const* nand, size_t nandSize, uint8_t const* cart, size_t cartSize);
void plxWrote(struct Plx* m, size_t at, size_t n);   // RAM changed other than by the processor: code from it is dropped
void plxLoading(struct Plx* m, uint8_t const* ram);   // a state's RAM is about to take the place of this one's
void plxLoaded(struct Plx* m);   // after a state's s, RAM and flash are put in place
void plxFree(struct Plx* m);
void plxReset(struct Plx* m);
size_t plxRunFrame(struct Plx* m, uint32_t* picture, int16_t* sound, size_t max);
void plx3dRun(struct Plx* m);
void plx3dWritten(struct Plx* m, unsigned at);
