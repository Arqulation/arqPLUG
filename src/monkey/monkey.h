/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// An ARM9 chip made to run emulators, with a Game Boy Advance's memory map and registers and more of its own
// (docs/notes/monkey.md): NOR flash at 0x08000000, SDRAM at 0x18000000, the picture's memory at 0x06000000

struct MonkeyCpu {
	uint32_t r[16], cpsr, spsr;
	uint32_t bank[6][7];
	uint32_t bankSpsr[6];
	uint32_t prefetch[2];
	uint32_t mode;
	bool irqMasked;
	bool fetchSeq;
	bool halted;
};

enum { MONKEY_VRAM = 1 << 20, MONKEY_WIDTH = 1280, MONKEY_HEIGHT = 720 };

struct MonkeyState {
	struct MonkeyCpu cpu;
	uint32_t control;                // CP15 register 1
	uint32_t ttb;                    // CP15 register 2: the MMU's first table
	uint8_t iram[0x10000], wram[0x10000];
	uint8_t io[0x1000];              // 0x04000000
	uint8_t palette[0x1000];         // 0x05000000, with registers from 0x800
	uint8_t oam[0x10000];            // 0x07000000
	uint8_t sys[0x1000], mem[0x1000], mem2[0x1000];   // 0x10000000, 0x11000000 and 0x11001000 (the card slot)
	uint32_t line;
	uint32_t timerCount[4], timerPart[4];   // the counts, and the clocks into the next one
	bool hblank, adcBusy;
	uint32_t padStep, padIdle;       // the pads' scan: the clock line's edges, and the clocks since the last
	uint8_t megaStep, serialStep;    // the same for the units with a Mega Drive's pads and a NES's
	uint32_t megaIdle;
	uint32_t serialBusy;             // the clocks the serial port still takes to send its byte
	int16_t dac[4];                  // the samples last written: left, left, right, right
	uint32_t feed[2];                // the two byte channels: where each reads next, and the byte it holds
	int8_t channel[2];
	int16_t heard[2];
	bool clockSet;                   // a new clock asked for: the next sleep only waits for it to be steady
};

// What reads the buttons, by unit: two pads of 16 buttons scanned four at a time, a Mega Drive's pads, a NES's,
// a handheld's own buttons in a Game Boy Advance's order, or one port line a button
enum MonkeyPads { MONKEY_PADS_SCANNED, MONKEY_PADS_MEGA, MONKEY_PADS_SERIAL, MONKEY_PADS_OWN,
                  MONKEY_PADS_WIRED };

struct Inst;
struct Monkey {
	struct MonkeyState s;
	const uint8_t* rom;
	uint32_t romSize;
	enum MonkeyPads pads;
	bool halves;              // a 64 MB flash in two halves, a port line choosing
	uint8_t* sdram;
	uint32_t sdramSize;
	uint32_t codePage;        // the 4 KB page instructions are being fetched from (its address + 1), and its bytes
	const uint8_t* code;
	uint32_t page[256][2];    // the MMU's last translations: address + 1, and where it leads
	int waits;                // instructions' time the memory has taken since the last
	bool touched;             // the CPU changed something outside its registers
	struct Inst* decoded;     // instructions as last decoded, by address
	uint8_t* vram;
	uint16_t buttons;
	int16_t mixed[4096][2];   // the frame's samples at the program's own rate
	unsigned mixedCount;
	uint64_t steps;
	unsigned width, height;
	bool debug;
};

bool monkeyInit(struct Monkey* m, const uint8_t* rom, uint32_t romSize, enum MonkeyPads pads);
void monkeyFree(struct Monkey* m);
void monkeyReset(struct Monkey* m);
void monkeyLoaded(struct Monkey* m);   // after a save state is put back
size_t monkeyRunFrame(struct Monkey* m, uint32_t* picture, int16_t* sound, size_t max);
