/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../i2cmem.h"
#include "../sets.h"
#include "../spg2xx/spg2xx.h"
#include "../unsp/jit.h"
#include "../unsp/unsp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// GeneralPlus's GPL16250: the µ'nSP 2.0 with a picture unit like the SPG2xx's (four layers, wider
// addresses), the system registers GeneralPlus's GPL162002A/003A guide documents, and the ROM on its chip
// selects. docs/notes/gpl16250.md has the registers.

// The picture: 320 by 240 of 262 lines, or with VGA_EN set in P_PPU_Ctrl 640 by 480 of 525
enum { GPL_MAX_WIDTH = 640, GPL_MAX_HEIGHT = 480 };

// The NAND flash's rewritten blocks: how many it can have and how many can be kept
enum { GPL_NAND_BLOCKS = 1024, GPL_NAND_POOL = 64, GPL_NAND_MAP = 16 + GPL_NAND_BLOCKS };

// Fixed-point times of the periodic sources, in CPU cycles times 65536
struct GplTick {
	uint64_t next, period; // period 0: stopped
};

enum { GPL_TICK_TB_A, GPL_TICK_TB_B, GPL_TICK_TB_C, GPL_TICK_SOUND, GPL_TICK_RTC, GPL_TICK_TIMER_A, GPL_TICK_DRAW = GPL_TICK_TIMER_A + 4, GPL_TICK_DAC, GPL_TICK_PULSE, GPL_TICKS };

// One of the two DAC channels software plays its own samples through
struct GplDac {
	uint16_t fifo[16];
	uint8_t at, count;
	int16_t level; // the sample it's putting out
};

// Everything a save state keeps
struct GplState {
	struct Unsp cpu;
	uint16_t ram[0x7000];
	uint16_t video[0x100], rowScroll[0x100], rowZoom[0x100];
	uint16_t turns[0x200]; // the second bank of those two: layer 2's cosine and sine, for each line or the first for all
	uint16_t palette[0x400]; // four banks of 256, the CPU's picked by P_Palette_Control
	uint16_t sprites[0x800]; // two banks of 0x400, the CPU's picked by P_PPU_RAM_Bank
	uint16_t sys[0x800];     // 0x7800-0x7FFF as written
	uint16_t videoIrq;       // P_PPU_IRQ_STS
	struct SpgSound sound;   // the SPG2xx's sound block (spg2xx/sound.inc)
	struct GplTick tick[GPL_TICKS];
	struct GplDac dac[2];
	struct I2cMem eeprom;
	uint64_t guardAt;  // when the guard chip's lines fell, 0 for not yet
	bool guardHigh;
	struct I2cMem unit; // a remote's receiver with the clock in it, and when that was set
	uint64_t unitSet;
	uint8_t radio[128]; // a wireless chip's registers, and its serial port: the bits so far, the byte, the address
	uint8_t serialAt, serialSent, serialBeat; // the wired gun's packet: the next byte, how many it has, and frames since its last greeting
	uint8_t radioBits, radioByte, radioAt, radioCount, radioAsked; // and the packet's bytes so far, and the last sent's kind
	bool radioClock, radioOut;
	uint8_t replyByte, replyBits, replyPhase; // the reply chip beside it (REPLY_IN and on)
	bool replyClock;
	// A remote's radio, an nRF24L01: its registers, the address it sends to, the packet to send, the command being
	// done and the bytes since its select fell, a packet to send and one received, and when the remote answers
	uint8_t airReg[32], airAddress[5], airPaired[5], airSent[32], airCmd, airN; // and the address the remote was given
	bool airOut, airIn, airEnabled;
	uint64_t airAt;
	// The other kind of radio, which has the packets, the command and the times above too: its registers, how much
	// of the answer is read, and its packet line
	uint16_t waveReg[64];
	uint8_t waveAt;
	bool waveLine;
	uint64_t codeAt;   // when a receiver's code began, and the code and frames since
	uint16_t code;
	uint8_t codeFrames;
	struct I2cMem camera; // the registers of a camera on the sensor port
	struct I2cMem dayClock, motion; // and of the clock chip and motion sensor that share one handheld's camera bus
	uint8_t dayFrames;    // frames into its clock's second
	uint8_t panelCommand, panelReads; // its LCD panel's last command and how much of the answer was read
	uint8_t tiltCount, tiltCmd, tiltOut; // the accelerometer: clocks since its chip select fell, the command, its answer
	uint16_t pulses;   // the pulse sender's packet, how much of it is out in edges, and what was last said
	uint8_t pulseAt, pulseIdle;
	uint16_t pulseSaid;
	uint8_t pulseMode; // what's on its grip: a sport's bat, 0 to 2, or nothing
	bool pulseHeld;    // the button that turns the selector was down
	uint8_t figure, figureFrames; // the toy on the console's stand, 0 for none, and frames since it was put there
	bool figureHeld;   // a button that changes it was down
	uint8_t reel; // how far the reel beside the accelerometer has turned, in quarter steps
	int16_t tiltAim[2], tiltJerk[2]; // where the stick was last frame, and what its moves add, in 256ths of a g.
	// With the other sensor: which way the handle flicks and the button held for it, and the frames the flick has left
	// Each DMA channel's other transfer, from its registers 1 to 6: written while one waits or runs, it follows
	// it. dmaSets counts the ones given before the channel starts; dmaQueued and dmaEvery are a bit a channel.
	uint16_t dmaNext[4][8];
	uint8_t dmaSets[4], dmaQueued, dmaEvery;
	uint16_t line;
	uint16_t rtcCount; // the RTC's 2048 Hz steps into the second
	uint8_t spiRx[8], spiRxAt, spiRxCount; // the SPI controller's receive FIFO
	// The NAND flash: the command it's doing, the address cycles sent and the byte it gives next
	uint8_t nandCmd, nandAddr[5], nandAddrN, nandOut;
	uint32_t nandAt;
	uint8_t nandSlot[GPL_NAND_BLOCKS]; // each block's place in the pool of rewritten ones, from 1; 0 as in the dump, 255 erased
	bool nandUsed[GPL_NAND_POOL];
	uint8_t nandBuffer[2176]; // a page on its way in
	// The SPI flash: the bytes since its chip select fell, the command and address they gave, whether it
	// takes four address bytes and whether writes are enabled
	uint8_t flashCmd, flashWide, flashWel;
	uint32_t flashN, flashAt;
	uint64_t clock;      // CPU cycles since power on
	uint64_t watchdog;   // when the watchdog resets the chip, 0 while it's off
	uint64_t frameStart; // the clock when the frame began
	uint16_t cycleScale; // machine cycles to each of the CPU's
	bool tickArmed;
};

struct Gpl {
	struct GplState s;
	const struct PlugBoard* board;
	const struct PlugPorts* ports;
	const uint16_t* rom;
	uint32_t romWords;
	uint32_t romBank; // where the bank the board's pins pick starts
	uint32_t romMask; // the ROM's words (to a power of two) less one
	uint16_t const* cart;       // a cartridge's words, on chip select 2; NULL without one
	uint32_t cartMask;
	bool motionUnit;  // the handheld with those two, which is held upright (docs/notes/gpl16250.md)
	uint32_t turned[320 * 240];   // its picture before it's turned
	bool figureStand; // toys stand on it and it reads which (docs/notes/gpl16250.md)
	bool wiredGun;    // a light gun on the serial port (docs/notes/gpl16250.md)
	uint8_t handheld; // the cartridge handheld's touch screen and keyboard, by its wiring: 1 to 3, 0 for the other boards (docs/notes/gpl16250.md)
	uint64_t typed;   // the keyboard's keys, bits by enum PlugKey
	uint16_t pins[3]; // what the board puts on ports A, B and C
	uint16_t buttons; // Plug's buttons, for the ones on a key matrix
	int16_t aim[2];   // where a light gun points: the left stick, -32768 to 32767 across the screen
	uint16_t* csRam;  // the board's RAM: on chip select 1, then on a NAND board 64K words on chip select 0
	uint32_t csRamWords;
	const uint16_t* bootRom; // the chip's 64K words of boot ROM, on a NAND board
	uint16_t* ownBootRom;    // a GPL16258VB's, which has only the vectors (gplNand)
	uint8_t* nandPool; // the rewritten blocks, for the boards that need what they write; NULL for the others
	uint32_t nandPoolSize; // (GPL_NAND_MAP more bytes follow: which block is where, for the unit's save)
	bool nandRecalled;
	const uint8_t* nand;     // the NAND flash's pages, each with its spare bytes after
	uint32_t nandSize;
	struct NandEcc* ecc;     // the code of its pages' check bytes, NULL if they have none that's known
	uint8_t eccPage[2176];   // the last page read, put right
	uint32_t eccRow;
	const uint8_t* flash; // the SPI flash
	uint32_t flashSize;
	uint16_t lineBuffer[GPL_MAX_WIDTH];
	struct Team* team;  // the threads that help with a picture for the frame buffer, once there has been one
	bool teamTried;
	uint8_t alone;      // the pictures to draw without them, after one they couldn't do
	uint16_t* apart;    // where they draw it
	// Colours as shown with the saturation and fade registers at shownFor, 0 for one not worked out yet
	uint32_t shown[0x8000];
	uint32_t shownFor;
	bool shownClear;
	uint32_t* picture; // width by height
	unsigned width, height;
	int16_t* sound;
	size_t soundFrames, soundMax;
	// Where the CPU's 32K-word pages are in memory, NULL for one that's decoded each time, and what the pages
	// depend on (gplMapCheck)
	const uint16_t* readPage[128];
	uint16_t* writePage[128];
	const uint8_t* flagPage[128]; // which of writePage's words have been compiled (unsp/jit.h)
	bool pageTried[128];
	uint64_t mapKey;
	// The interrupt lines as last worked out: only the registers and the ticks change them
	bool linesKnown, quiet, fiqLine; // quiet: known, and none are up
	uint8_t irqLines;
	struct UnspJit* jit; // NULL to interpret
	const uint8_t* codeFlags;
};

// For tests: machines made while it's set only interpret
extern bool gplInterpret;
// How many threads may help with a picture for the frame buffer, 0 for none. The picture is the same either way
extern unsigned gplHelpers;

bool gplInit(struct Gpl* m, const uint16_t* rom, uint32_t words, const struct PlugBoard* board,
             const struct PlugPorts* ports);
// A cartridge's words, which stay the caller's
void gplCart(struct Gpl* m, const uint16_t* rom, uint32_t words);
// A NAND board's flash and boot ROM (64K words; NULL where it hasn't been read out), before the reset
void gplNand(struct Gpl* m, const uint8_t* nand, uint32_t size, const uint16_t* bootRom);
// An SPI flash board's flash and boot ROM, before the reset
void gplSpi(struct Gpl* m, const uint8_t* flash, uint32_t size, const uint16_t* bootRom);
void gplFree(struct Gpl* m);
void gplReset(struct Gpl* m);
void gplButtons(struct Gpl* m, uint16_t buttons, const int16_t stick[2]);
// Whether anything follows the stick: a tilt, a touch panel, a camera, a remote or a gun, whose sensor the
// program turns on itself (in the state, so a loaded one tells the same)
bool gplStickUsed(const struct Gpl* m);
// Runs a frame into picture (width by height, as the frame left them) and gives the stereo frames of sound made
size_t gplRunFrame(struct Gpl* m, uint32_t* picture, int16_t* sound, size_t soundMax);
void gplLoaded(struct Gpl* m);

// video.c
uint16_t gplBusRead(struct Gpl* m, uint32_t a);
uint16_t gplCsRead(const struct Gpl* m, uint32_t a);
const uint16_t* gplRamRun(const struct Gpl* m, uint32_t a, unsigned n);
const uint16_t* gplRun(const struct Gpl* m, uint32_t a, unsigned n);
void gplGraphicsLine(struct Gpl* m, uint32_t a, const uint16_t* from, unsigned n);
void gplDrawLine(struct Gpl* m, unsigned line);
void gplDrawFrameBuffer(struct Gpl* m, unsigned width, unsigned height);
void gplGraphicsWrite(struct Gpl* m, uint32_t a, uint16_t v);
