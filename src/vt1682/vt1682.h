/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../i2cmem.h"
#include "../i2cmem64.h"
#include "../sets.h"

#include "../../arqulators/cpu/m6502/m6502.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// V.R. Technology's VT1682 (docs/notes/vt1682.md): a 6502 with its own picture chip, and a second 6502
// at four or five times its clock that makes the sound in software, sharing 4 KB of RAM with it.

enum { VT_WIDTH = 256, VT_HEIGHT = 240 };

// One of the chip's three 16-bit timers
struct VtTimer {
	uint16_t preload, count;
	uint8_t control; // bit 0 run, bit 1 IRQ
	uint32_t sub;    // the clock's cycles towards the next count (the main timer's slow clock)
};

// What a save state holds
enum { VT_FLASH_AT = 0x380000, VT_FLASH = 0x80000 };

struct VtState {
	struct M6502 cpu, scpu;
	uint8_t ram[0x1000], shared[0x1000];
	uint8_t vram[0x2000];   // maps, then reserved RAM, then the palettes at 0x1C00
	uint8_t spram[0x800];
	uint8_t video[0x34];    // 0x2000-0x2033
	uint8_t sys[0x50];      // 0x2100-0x214F, as written
	uint16_t vramAddress, spramAddress;
	uint8_t pb[12];         // PB0r0-PB0r5, then PB1r0-PB1r5
	struct VtTimer timer, timerA, timerB;
	// The IRQ sources: main timer, sound CPU to main; sound timer A, B
	bool timerIrq, soundToMainIrq, timerAIrq, timerBIrq;
	bool scpuReset;
	uint8_t alu[2][8];      // each CPU's ALU registers
	uint8_t uioA, uioADir, uioB, uioBDir;
	uint8_t ioOut[4], iofOut, ioeOut;
	uint8_t extBank;        // a board's latch above the chip's 32 MB
	// The wireless pads: the multiplexed one's position and its last change (in main CPU cycles); the
	// serial ones' latches and bit position
	uint8_t padPos;
	uint64_t padChange;
	uint8_t serialLatch[2], serialPos;
	uint8_t vectorSource; // the vector an IRQ entry reads, latched at its low byte
	uint16_t dac[2];
	unsigned line;
	uint64_t cycles, scycles; // each CPU's cycles since power on
	struct I2cMem eeprom;
	struct I2cMem64 eeprom64;   // the keyboard toys' 24C64, in place of the one above
	uint8_t boardRam[0x20000];
	uint32_t random;
	uint8_t linkOut, linkLines, linkByte, linkCount, linkAt; // the second controller's lines, its byte on the bus, and its packet
	uint8_t linkPacket[16];
	uint8_t flashByte, flashStep, flashCommand; // the program flash: a word's first byte, how far a command is in, the one set up
	uint8_t linkClock[8]; // century, year, month, day, weekday, hour, minute, second
	uint8_t keyRegister, keyAnswer; // the key chip's register being written, 0 for none, and the byte it last sent
	double soundTick; // the sound CPU's cycle the next sample is taken at
};

struct Vt1682 {
	struct VtState s;
	const uint8_t* rom;
	uint32_t romSize;
	uint8_t* flash;   // the program flash's end from VT_FLASH_AT, which the organiser saves in; NULL elsewhere
	uint8_t* romCopy; // the ROM changed as the board's lines or its patches change it
	const uint16_t* layout; // a direct port's buttons, bit by bit
	// The board
	bool pal, mono;
	uint8_t swap;     // 0 none, 1 opcode bits 7 and 2, 2 bits 5 and 6
	uint8_t inputs;   // enum in vt1682.c: how its buttons are wired
	uint8_t bankBoard; // 0 none, 1 UIO A sets bank bits, 2 UIO B bit 4 picks a half
	bool boardRamOn;
	bool ignorePalDepth;
	uint16_t eeprom;  // bytes, 0 for none
	uint8_t eepromSda, eepromScl;
	int scpuStack;    // the stack the sound CPU leaves reset with, -1 to leave it be
	int scpuP;
	double mainClock, soundClock;
	unsigned lines;
	// Set before a step: its first read is an opcode fetch, or an IRQ's entry is under way
	bool opFetch, irqEntry, sirqEntry;
	uint16_t buttons;
	bool link;            // a second controller on the sound CPU's ports (docs/notes/vt1682.md)
	uint64_t typed;       // the keyboard toys' keys
	int16_t aim[2];       // the left stick, which moves the keyboard toys' mouse
	uint64_t mouseStart;  // the sound CPU's clock as the frame began
	// Sound, sampled from the DACs at 48 kHz
	int16_t* soundOut;
	size_t soundMax, soundPos;
	double soundStep;
	uint32_t* picture;
};

bool vtInit(struct Vt1682* m, const uint8_t* rom, uint32_t size, uint32_t machine, uint32_t init,
            uint32_t portsName, const uint8_t* eeprom, uint32_t eepromSize);
void vtFree(struct Vt1682* m);
void vtReset(struct Vt1682* m);
void vtButtons(struct Vt1682* m, uint16_t buttons, const int16_t stick[2]);
// Runs a frame into picture (VT_WIDTH x VT_HEIGHT), its sound into sound (stereo), giving the frames made
size_t vtRunFrame(struct Vt1682* m, uint32_t* picture, int16_t* sound, size_t max);
void vtLoaded(struct Vt1682* m);
// Draws the line into row (video.c)
void vtDrawLine(struct Vt1682* m, unsigned line, uint32_t* row);
// The external bus as the picture chip reads it
uint8_t vtExtRead(struct Vt1682* m, uint32_t address);
