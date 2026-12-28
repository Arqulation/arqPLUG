/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

// The XaviX 2: SSD's 32-bit chip, a RISC-like CPU with no 6502 in it, a draw-list picture painted into a
// large canvas, DMA, an interrupt controller, 32 PIO pins and an EEPROM on two of them

#include "../i2cmem.h"
#include "../i2cmem64.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	X2_WIDTH = 640, X2_HEIGHT = 480,           // the usual picture
	X2_MAX_WIDTH = 640, X2_MAX_HEIGHT = 576,
	X2_CLOCK = 98437488, // what the sets' sound code works its rates out from, on an NTSC board
	X2_SOUND_RATE = 48000,
	X2_ROM_SIZE = 0x1000000,
	X2_RAM_SIZE = 0x10000,
	X2_CRAM_SIZE = 0x20000, // 0xC0000000 up: the palette's 2 KB, then RAM nothing is known about
};

struct X2Cpu {
	uint32_t r[8];   // r6 is the stack pointer, r7 the link register
	uint32_t hr[64]; // 0 and 1 the product, 2 the quotient, 3 the remainder, 4 the flags
	uint32_t pc;
	uint32_t ilr;    // the return address an interrupt saves
	uint8_t iflags;  // the flags an interrupt saves
	uint8_t eiDelay; // instructions to go after ei before an interrupt can be taken, plus one
	bool wait;       // in wait, until an interrupt
};

// What a voice keeps to itself; the rest is in its 64 bytes at 0xC0010000
struct X2Voice {
	uint32_t at;     // the sample's address
	uint32_t env;    // the envelope's next pair
	uint16_t part;   // the address's fraction
	uint16_t level;  // the envelope's
	uint16_t left;   // steps left of this pair, 0 to stay as it is
	int16_t change;  // the level's change each step
	bool on;
};

struct X2State {
	struct X2Cpu cpu;
	uint8_t ram[X2_RAM_SIZE];
	uint8_t cram[X2_CRAM_SIZE];
	uint8_t io[0x2000];          // 0xFFFFE000 up, as last written
	uint64_t clock;              // CPU cycles since power-on
	uint64_t dmaAt;              // when the DMA's interrupt is due, 0 for none
	uint64_t sensorAt;           // when the sensor's capture ends, 0 for none
	int16_t handX, handY;        // the pad's hand, in 256ths of the sensor's dots
	uint8_t handShown, swing, swingWay, push; // pictures left in view; how far a swing or a push has gone
	uint16_t handKeys;           // the buttons at the last picture
	uint64_t gripAt;             // when the grip's signal changes next, 0 while it says nothing
	uint16_t gripCells;          // what it is sending, first level lowest
	uint8_t gripStep, gripLine;  // how far it has got; the receiver's line, 1 at rest
	uint8_t padAt, padLines;     // the fitness base's button register: the bit it gives, and its lines as last driven
	uint64_t drawAt;             // when the lists started are drawn, 0 for none
	uint64_t bikeAt;             // when the bike's receiver is ready, 0 for not waiting
	uint8_t bikePhase;           // what it does while selected (enum in xavix2.c)
	uint8_t bikeLines, bikeOut;  // its lines as last driven; the bit it gives
	uint8_t bikeBits, bikeLength; // the bits passed in this message, and the answer's bytes
	uint8_t bikeData[8];
	uint16_t crank;              // the pedals' place in a turn
	uint64_t timerAt[2];         // when each timer is due, 0 while stopped
	uint32_t frameRest;          // the part-cycles carried between frames, in parts of a second's frames
	uint16_t active, enable, nmi; // the interrupt controller's levels
	struct X2Voice voice[32];
	uint32_t soundRest;          // the part-ticks carried between dots of sound
	uint8_t envRest;             // samples since the envelopes' last step
	uint32_t romAt[16];          // where the last bytes written to the ROM went, 0 for none
	uint8_t romByte[16], romNext;
	struct I2cMem eeprom;        // the Bandai boards' 24C08, and the Epoch sports sets'
	struct I2cMem64 eeprom64;    // the fitness cartridges' 24C64
};

struct X2 {
	struct X2State s;
	uint8_t* rom;    // 16 MB, the set's ROM from offset 0, zeros after it
	uint8_t board;   // 0 plain, 1 the Bandai boards, 2 the fitness cartridges, 3 the Epoch sports sets
	uint8_t sdaPin, sclPin;
	bool mat; // the fitness base has the step mat plugged in
	const struct X2Keys* keys; // the set's own buttons, NULL for the board's list
	uint16_t buttons;
	uint64_t typed;              // the letter pad's keys (enum PlugKey)
	uint8_t letter;              // the letter pad's key held, counted from 1 through the pairs of its lines, 0 for none
	int16_t stick[2];
	uint8_t hand[2][3];                  // where the sensor sees each hand, 0 to 63, and how large: 0 for none
	unsigned width, height;              // the picture's size, as last shown
	uint32_t screen[X2_MAX_WIDTH * X2_MAX_HEIGHT]; // the visible part, cleared each vblank, so not kept
	uint32_t order[0x20000];             // the draw lists' sort keys
	int16_t* sound;                      // this frame's, while it runs
	uint32_t soundDone, soundFrames;     // how much of it is made, and its length
	uint64_t soundFrom;                  // the clock at its start
	uint8_t lists;                       // which lists wait to be drawn, none between frames
	bool debug;                          // print the debug port's text to stderr (XAVIX2_DEBUG set)
};

// Takes the set's ROM, its name's CRC, which tells its buttons, and its input ports', which tells the board
bool x2Init(struct X2* m, const uint8_t* rom, uint32_t size, uint32_t name, uint32_t portsName);
void x2Free(struct X2* m);
void x2Reset(struct X2* m);
bool x2Letters(const struct X2* m); // the set has a letter pad
void x2Buttons(struct X2* m, uint16_t buttons, const int16_t stick[2]);
// Whether the set watches the player's hands, so the stick moves them
bool x2Hands(const struct X2* m);
unsigned x2Rate(const struct X2* m); // frames a second
size_t x2RunFrame(struct X2* m, uint32_t* picture, int16_t* sound, size_t max);
void x2Loaded(struct X2* m);
// Its EEPROM's bytes, NULL for none
uint8_t* x2Eeprom(struct X2* m, size_t* size);
