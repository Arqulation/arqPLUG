/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "score.h"
#include "../spg2xx/spg2xx.h"
#include "../i2cmem.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Sunplus's SPG29x chips (docs/notes/spg29x.md): an S+core 7 at 108 MHz with 16 MB of SDRAM, a
// picture unit of three tile or bitmap layers and 512 sprites, six timers, an I2C master, and on
// the CD console a CD servo. Programs come from a boot ROM, a NAND or SPI flash's boot header, or a
// bare image.

#define S29_SOUND_RATE 70312.5   // 27 MHz / 384, as the SPG2xx's
enum { S29_MAX_WIDTH = 640, S29_MAX_HEIGHT = 480, S29_RAM = 0x2000000 };   // the most RAM a board has

struct S29Timer {
	uint32_t ctrl1, ctrl2, preload, ccp, up;
	uint32_t counter;
	uint32_t rest;   // 27 MHz ticks (or 32.768 kHz fractions) not yet counted
	uint8_t run;
};

// What a save state holds, besides the RAM
struct S29State {
	struct Score cpu;
	uint8_t sram[0x4000];
	uint8_t padShift;   // the shift register of a board with shiftPad
	uint8_t ldm[0x2000];   // the CPU's local memory
	uint32_t ppu[0x40];
	uint32_t charPalette[512], spritePalette[512], hOffset[512], vOffset[512], spriteRam[1024];
	uint32_t tve, fade, fbStart[3], bufSelect, blanked;
	uint32_t lcd;            // the LCD controller's control register: bit 0 turns it on
	uint32_t otherBuffers[2]; // the PPU's and the LCD's own buffer numbers (0x08090018, 0x08090024)
	uint32_t miu[0x40];   // the memory controller's other registers, as written
	struct S29Timer timer[6];
	uint32_t timerClock;
	uint32_t i2c[8];   // config, irq, clock, id, port, write data, read data, (unused)
	int32_t i2cWait;   // 27 MHz ticks to the transfer's end, 0 for none
	uint8_t camReg[256];   // the I2C camera's registers, its register pointer and where a transfer is
	uint8_t camAt, camPhase;
	uint8_t gpio[0x150];   // the GPIO block at 0x08200000, as written
	uint32_t ppuDma[4];    // PPU+0x250-0x25C
	uint32_t sd[8];        // the SD controller's registers
	uint32_t spi[0x10];    // the SPI controller's registers
	uint32_t csi[0x40];    // the camera interface's registers
	uint32_t csiClock;     // its clock, on with bit 0
	bool csiCapture;       // a frame asked for
	uint32_t nf[0x10];     // the NAND controller's registers, by word
	uint32_t nfAt;         // the chip's read pointer, a byte in its raw image (pages with their spares)
	uint8_t nfCommand, nfIdAt;
	uint16_t padLatch[2][4];
	uint8_t codePad;       // the first code pad's bits still to go out, the next in bit 7
	uint32_t cd[0x20];   // the CD servo's registers, by word
	uint8_t dspReg[16];
	uint16_t dspResult;
	uint64_t intPending, intMask, intDelivered;   // the interrupt controller's, by vector
	uint32_t tveIrq[2];   // vblank interrupt enables and status
	uint32_t dma[0x22];   // APB DMA's registers, by word
	uint32_t bln[0x28];   // the blending DMA's registers, 0x080D0000 on, by word
	uint32_t line, frame;
	uint32_t random;
	struct SpgSound sound;   // the sound unit (sound.c)
	uint32_t soundClock;     // 27 MHz ticks toward the next sample
	uint32_t soft[0x20];     // the soft channel's registers, 0x08051080 on
	uint32_t softClock;      // 27 MHz ticks toward its next sample
	int16_t softOut[2];      // its last sample, left and right
	struct I2cMem eeprom;     // the light-gun units' records, on port I pins 0 (data) and 1 (clock)
};

struct S29 {
	struct S29State s;
	uint8_t* ram;
	uint32_t ramSize;   // 16 MB, mirrored over the SDRAM window, or 32 MB
	const uint8_t* bios;   // the CD console's boot ROM, mapped at 0x10000000
	size_t biosSize;
	const uint8_t* internal;   // the chip's boot ROM, if dumped
	size_t internalSize;
	// A program copied to RAM at reset: length bytes from image to load, then a start at entry
	uint8_t* image;   // owned: the flash with its spare areas taken out, or the set's file
	const uint8_t* program;
	uint32_t load, length, entry, stack;
	// The NAND chip behind the controller: pages of page bytes, each with spare bytes after it (none
	// in a dump without them, read as erased)
	const uint8_t* nand;
	size_t nandSize;
	uint32_t page, spare;
	uint8_t nandId[5];
	uint8_t** nandBlocks;   // owned: the blocks the program has written or erased, as they now read
	uint32_t nandBlockCount, nandBlockBytes;
	uint32_t ftlStart;   // a dump saved in logical order: the first page of its file area (0 = none)
	bool codePads;   // pads on port I: pin 1 latches, pin 0 clocks, pins 2 and 3 give each its button code
	bool i2cBytes;   // the I2C master is driven a byte at a time (start, bytes, stop)
	bool mat;   // a fitness mat's pads on ports A and G and two more input bits, pulled up, low while pressed
	bool shiftPad;   // eight buttons behind a shift register: port +0x34 pin 2 latches, pin 1 clocks, pin 0 reads
	uint16_t eepromB;   // an EEPROM on port pins +0x24 (its size), from the set's dump
	uint32_t gpioLow;   // port A pins tied low on the board
	uint8_t gpioLowG;   // and those of the port read at +0x78
	bool copies;
	bool pads;   // the CD console's two pads on the I2C bus
	uint8_t eepromKept[I2CMEM_MAX];   // the EEPROM's contents across a reset
	int16_t* sound;   // where this frame's samples go
	unsigned soundFrames, soundMax;
	unsigned buttons;
	int aim[2];   // where the gun points: -32768 left or top to 32767 right or bottom
	unsigned width, height;
	uint32_t screen[S29_MAX_WIDTH * S29_MAX_HEIGHT];
	bool debug;
};

// Loads from the set's regions; any may be NULL. A NAND dump's single wrong bits are corrected in place
// from its spare area
bool s29Init(struct S29* m, const uint8_t* bios, size_t biosSize, uint8_t* nand, size_t nandSize,
             const uint8_t* extrom, size_t extromSize, const uint8_t* internal, size_t internalSize,
             const uint8_t* eeprom, size_t eepromSize);
void s29Free(struct S29* m);
void s29Reset(struct S29* m);
uint16_t s29SoundRead(struct S29* m, unsigned a);
void s29SoundWrite(struct S29* m, unsigned a, uint16_t v);
void s29SoundSample(struct S29* m);
void s29SoundReset(struct SpgSound* s);
bool s29SoundIrq(const struct SpgSound* s);
bool s29SoundFiq(const struct SpgSound* s);
void s29Buttons(struct S29* m, unsigned buttons, const int16_t* stick);
// Runs a frame; gives the sound frames made
unsigned s29RunFrame(struct S29* m, uint32_t* picture, int16_t* sound, unsigned soundMax);
// After a state is loaded
void s29Loaded(struct S29* m);
