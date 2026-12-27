/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A chip of two ARM7s made to run emulators, under a small operating system of its own (docs/notes/titan.md): flash
// at 0, RAM on the chip at 0x03E00000, SDRAM at 0x04000000, and registers from 0x01800000 and 0x03000000. Each ARM7
// has its own RAM and interrupt controller; the second finds SDRAM at 0, runs when the first says so, and they talk
// through a mailbox at 0x03200000

struct TitanCpu {
	uint32_t r[16], cpsr, spsr;
	uint32_t bank[6][7];
	uint32_t bankSpsr[6];
	uint32_t prefetch[2];
	uint32_t mode;
	bool irqMasked;
	bool fetchSeq;
	bool halted;
};

enum { TITAN_WIDTH = 320, TITAN_HEIGHT = 240, TITAN_IRAM = 0x8000 , TITAN_SRAM = 0x10000};

struct TitanCore {
	struct TitanCpu cpu;
	uint8_t iram[TITAN_IRAM];   // 0x03E00000
	uint8_t sys[0x100];         // 0x03000000: what is masked and what waits of the 20 interrupts
	uint32_t pending;
	bool running;
};

struct TitanState {
	struct TitanCore core[2];
	uint8_t io[0x20000];        // 0x01800000
	uint8_t clock[0x100];       // 0x03400000
	uint8_t mail[0x2000];       // 0x03200000: a word each way with its flag, a lock, and memory from 0x1000
	uint16_t analog[0x400];     // the picture and USB block's own registers, behind an address and a data register
	uint32_t serialAt;          // the serial flash: where it reads next, its command, and the bytes of it seen
	uint8_t serialCommand, serialCount;
	uint8_t nandCommand, nandCount;   // the NAND flash: its command, the address bytes had since, them, and the next byte
	uint8_t nandAddress[5];
	uint32_t nandAt;
	uint32_t padTurned;         // the six-button pad: when its select line last went up, and how often in a row
	uint32_t padStep;
	uint32_t shown;             // where this frame's picture is, taken when it starts
	uint32_t line;
	uint32_t played, playedPart;   // the sound ring's place, in bytes
	uint32_t ticks;             // the chip's 102 MHz clock, counted
	uint8_t sram[TITAN_SRAM];   // the RAM at 0x01000000 both CPUs share, which starts out with the serial flash's first bytes
	uint32_t alarm;             // counts to the timer's next turn, 0 when it stands, and the clocks towards the next count
	uint32_t alarmPart;
};

struct Inst;
struct Titan {
	struct TitanState s;
	const uint8_t* rom;
	uint32_t romSize;
	const uint8_t* nand;      // 2,048-byte pages, or NULL
	uint32_t nandSize;
	bool nandWhole;           // the dump has the spare bytes after each page
	uint8_t* sdram;
	uint32_t sdramSize;
	unsigned at;              // the ARM7 now running
	uint32_t codePage[2];     // the 4 KB page instructions are being fetched from (its address + 1), and its bytes
	const uint8_t* code[2];
	bool touched;             // the CPU changed something outside its registers
	struct Inst* decoded[2];  // instructions as last decoded, by address
	uint16_t buttons;
	uint64_t typed;           // the keypad, as the digits, minus for * and caret for # (enum PlugKey)
	int16_t mixed[2048];
	unsigned mixedCount;
	bool debug;
};

bool titanInit(struct Titan* m, const uint8_t* rom, uint32_t romSize, uint32_t sdramSize);
void titanNand(struct Titan* m, const uint8_t* data, uint32_t size);
void titanFree(struct Titan* m);
void titanReset(struct Titan* m);
void titanLoaded(struct Titan* m);   // after a save state is put back
size_t titanRunFrame(struct Titan* m, uint32_t* picture, int16_t* sound, size_t max);
