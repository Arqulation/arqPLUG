/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A camera on a Winbond ARM7 chip of the W90 kind: an ARM7TDMI with its peripherals from FFF00000 on, a NAND flash
// on three byte ports and SDRAM at 0 (docs/notes/w90.md)

enum { W90_SDRAM = 16 << 20, W90_SRAM = 64 << 10, W90_WIDTH = 160, W90_HEIGHT = 128, W90_SOUND_TWICE = 140625 };   // sound at 70312.5 a second, as the family it's listed in
enum { W90_NAND_PAGE = 2048 + 64, W90_NAND_BLOCK = 64 * W90_NAND_PAGE, W90_NAND_BLOCKS = 1024, W90_NAND_POOL = 32 };

struct W90Cpu {
	uint32_t r[16], cpsr, spsr;
	uint32_t bank[6][7];
	uint32_t bankSpsr[6];
	uint32_t prefetch[2];
	uint32_t mode;
	bool irqMasked;
	bool fetchSeq;
};

// Everything a save state keeps
struct W90State {
	struct W90Cpu cpu;
	uint8_t sdram[W90_SDRAM], sram[W90_SRAM];
	uint32_t reg[2 << 14], regOther;   // the peripherals' registers as written: FFF00000 on, then FFF80000 on
	// The interrupt controller at FFF83000
	uint32_t irqLines, irqMask;
	// The timers at FFF81000
	uint32_t timerCount[2], timerPart[2], timerDone;
	// The sound: where in its buffer, and the clocks towards its next sample and ours
	uint32_t waitAt, wait;   // where a timer was last read with no other register since, and the steps to sit out
	uint32_t soundAt, soundPart, soundOut;
	int16_t soundLast;
	// The two-wire bus on port 2 (data pin 10, clock pin 11): the camera sensor at DC and the power controller at B0
	uint8_t busData, busClock, busOut, busBits, busByte, busCount, busDevice, busReg;   // (busOut 0: we hold the data low)
	bool busOn, busSending;
	uint8_t sensor[256];
	// The NAND flash: its command, address and where in the page
	uint8_t nandCmd, nandAddr[5], nandFill;
	uint32_t nandAt;
	uint8_t nandPage[W90_NAND_PAGE];              // the page being written
	uint8_t nandMap[W90_NAND_BLOCKS], nandUsed;   // the blocks written since power-on: where in the pool, plus 1
	uint8_t nandPool[W90_NAND_POOL][W90_NAND_BLOCK];
	// The panel: its memory of 160 lines by 128, the window being written, and the command its bytes go to
	uint16_t panel[W90_WIDTH * W90_HEIGHT];
	uint16_t shown[W90_WIDTH * W90_HEIGHT];   // the display unit's last picture, 0:5:5:5
	bool composed;
	uint8_t panelCmd, panelArg[4], panelFill, panelHigh, panelTurn;
	uint16_t panelX0, panelX1, panelY0, panelY1, panelX, panelY;
	bool panelOn;
};

struct W90 {
	struct W90State s;
	uint8_t const* nand;
	size_t nandSize;
	uint32_t keys;   // the matrix: five rows of three, a set bit held down
	bool debug;
	unsigned frames;
	int16_t* sound;
	size_t soundFrames, soundMax;
};

bool w90Init(struct W90* m, uint8_t const* nand, size_t nandSize);
void w90Reset(struct W90* m);
void w90Buttons(struct W90* m, uint16_t buttons);   // of src/plug.h, for the next frame
size_t w90RunFrame(struct W90* m, uint32_t* picture, int16_t* sound, size_t max);

static inline uint32_t* w90RegAt(struct W90* m, uint32_t a) {
	return (a & 0xFFF70000) == 0xFFF00000 ? &m->s.reg[(a >> 5 & 0x4000) | (a >> 2 & 0x3FFF)] : &m->s.regOther;
}

// The display unit's picture (video.c), with what it was told to draw: FFF04000 as written
void w90Compose(struct W90* m, uint32_t on);
