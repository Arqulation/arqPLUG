/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../i2cmem.h"
#include "../mwmem.h"
#include "../sets.h"
#include "../unsp/unsp.h"
#include "speech.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Sunplus's SPG2xx: the µ'nSP with its video, timers, ports and DMA, and the board around it (the ROM
// and an EEPROM on port C). docs/notes/spg2xx.md has the registers.

// A frame's lines: an NTSC television's 262 at 60 Hz, or a PAL one's 312 at 50 Hz
enum { SPG_WIDTH = 320, SPG_HEIGHT = 240, SPG_LINES = 262, SPG_LINES_PAL = 312 };

// Fixed-point times of the periodic sources, in CPU cycles times 65536
struct SpgTick {
	uint64_t next, period; // period 0: stopped
};

enum {
	SPG_TICK_4096, SPG_TICK_TMB1, SPG_TICK_TMB2, SPG_TICK_TIMER_A, SPG_TICK_TIMER_B, SPG_TICK_SOUND, SPG_TICK_ADC,
	SPG_TICK_KEYBOARD, SPG_TICK_VIDEO_DMA, SPG_TICKS
};

// The sound block: 16 channels (32 on the GPL16250) playing 8-bit, 16-bit or ADPCM samples from memory, each through an
// envelope and a pan, mixed at 70312.5 Hz (a sample every 384 CPU cycles)
enum { SPG_SOUND_CYCLES = 384, SPG_SOUND_RATE = 27000000 / SPG_SOUND_CYCLES };

struct SpgVoice {
	uint32_t accum;             // the step toward the next sample, in 1/131072ths
	uint32_t envelopeAddr;      // the next envelope pair in memory
	uint32_t rampFrames, envelopeFrames; // samples to the next ramp-down and envelope steps
	int16_t imaSignal;
	uint8_t imaIndex;
	uint8_t shift;              // the bit of the current word the next sample starts at
	uint16_t header;            // 3.6-bit ADPCM's block header
	uint8_t remaining;          // and its words left in the block
	int16_t previous;
	bool fiq;                   // the channel interrupts as it plays
};

struct SpgSound {
	uint16_t channel[0x200], phase[0x200], control[0x400];
	struct SpgVoice voice[32];  // the GPL16250 has 32 channels, the SPG2xx 16
	uint16_t beatBase;          // samples left to the beat counter's next step
	bool spg110;                // an SPG110's block (sound.c)
};

// Everything a save state keeps
struct SpgState {
	struct Unsp cpu;
	uint16_t ram[0x2800];
	uint16_t video[0x100], scroll[0x100], hcomp[0x100], palette[0x100], sprites[0x400];
	uint16_t vram[0x1800]; // the SPG110's video memory
	uint64_t frameStart;   // the clock when the frame began
	struct SpgSound sound;
	uint16_t io[0x100], dma[4];
	struct SpgTick tick[SPG_TICKS];
	// Timer A's and B's preloads, and timer A's count of source ticks toward its next step
	uint16_t preloadA, preloadB, divider;
	// The 4096 Hz tick's dividers toward 2048 Hz, 1024 Hz and 4 Hz
	uint16_t div2k, div1k, div4;
	// The video interrupt's routing, 0 for FIQ (0xFF until the program picks)
	uint8_t fiqSelect;
	uint16_t line;
	uint64_t clock; // CPU cycles since power on
	struct I2cMem eeprom;
	struct MwMem microwire;
	// Where the bank lines move the ROM (words; the upper half's own move), each line's last level, and
	// the flipping lines' states
	uint32_t bankWhole, bankUpper;
	uint16_t bankLevels, bankFlips;
	// A serial ID chip's contents, its select and clock as last seen, the clock edges since it was
	// selected, and the bit it puts out
	uint8_t serial[32];
	bool serialSelect, serialClock, serialOut;
	uint16_t serialEdges;
	// A key chip's clock as last seen, whether it's taking a query, its clock edges since it was last
	// ready, the query, and when it's ready again (0 while it is)
	bool keyClock, keyAsked;
	uint8_t keyEdges, keyQuery;
	uint64_t keyBusy;
	bool sequenceStrobe;
	uint8_t sequenceStep;
	uint64_t sequenceRose;
	// A reply chip's clock and select as last seen, bits taken, the word coming in and the reply
	bool replyClock, replySelect;
	uint8_t replyBits;
	uint16_t replyIn, replyOut;
	// A speech chip, its status going out and how many bits went, its clock line and whether the program drives
	// its data line, as last seen
	struct SpeechChip speech;
	uint16_t speechOut;
	uint8_t speechBit;
	bool speechClock, speechDriven;
	// The same unit's wheel: its place, a quarter of a click each, and frames until it turns again
	uint8_t wheel, wheelWait;
	// And its slide switch, and whether the button for it was held
	bool slidOver, slideHeld;
	uint8_t crank; // the exercise bike's: frames into the pedals' turn
	uint8_t power; // and whether its program holds its power on, or has let go
	// A keyboard (docs/notes/keyboard.md): what it's doing, its clock and data lines, half clocks into
	// a byte, the byte coming in or going out, and the bytes waiting to go out
	uint8_t keyboardMode, keyboardHalf, keyboardWaiting;
	bool keyboardClock, keyboardData;
	uint16_t keyboardByte;
	uint8_t keyboardQueue[4];
	// A periodic source armed while the CPU runs, so the run stops to fit it in
	bool tickArmed;
	uint8_t uartIn;
	uint8_t controllerMode, controllerReply, controllerLatch;
	bool controllerSelected;
	uint64_t controllerReady;
	// A square-wave device's starting pin as last seen, whether it runs, its level and its next change
	bool pulseStart, pulseRunning, pulseLevel[2];
	uint64_t pulseNext[2];
	// A flash board's command: unlock cycles seen, and the mode (enum in spg2xx.c)
	uint8_t flashCycle, flashMode;
};

struct Spg2xx {
	struct SpgState s;
	bool spg110;        // an SPG110: the same CPU, ports and timers, with its own video and a smaller map
	const struct PlugBoard* board;
	const struct PlugPorts* ports;
	const uint16_t* rom;
	uint16_t* flash;    // the same words on a flash board, which the game writes; NULL otherwise
	uint32_t romWords;
	uint32_t romMask;   // the ROM's words (to a power of two) less one
	bool bankUpper;     // some bank lines move only the window's upper half
	uint8_t serialPort; // the port a serial ID chip is on plus one, 0 for none
	uint32_t portChip;  // enum PlugPortChip flags
	bool plainSpeech;   // the speech chip's voice without its smoothing filter
	uint64_t typed;     // the keys typed, as Plug has them
	uint8_t deskLayout; // the cordless keyboard's: 0 French, 1 German, 2 Spanish
	uint16_t keyPressed; // the buttons it reports, as its two bytes
	uint16_t held;       // the buttons held last frame
	const struct PlugPulse* pulse; // a square-wave device, NULL for none
	const struct PlugPen* pen;     // a pen panel, NULL for none
	const struct PlugKeys* keys;   // a key grid's extra keys, NULL for none
	uint32_t extra;                // the ones held, by their places in it
	uint16_t* ram;      // the board's RAM (board->ramWords), NULL for none
	uint16_t pins[3];   // what the board puts on ports A, B and C
	uint16_t adc[4];    // what each ADC channel reads, 12 bits
	uint16_t lineBuffer[SPG_WIDTH];
	uint32_t* picture;  // SPG_WIDTH by SPG_HEIGHT
	unsigned sprites;   // how many the chip draws
	// Where the frame's sound goes, 16-bit stereo, and how much of it there is
	int16_t* sound;
	size_t soundFrames, soundMax;
};

// The machine on a set's board with its ROM; false when the board's RAM can't be had
bool spgInit(struct Spg2xx* m, uint16_t* rom, uint32_t words, const struct PlugBoard* board,
             const struct PlugPorts* ports, uint8_t serialPort, const struct PlugPulse* pulse, uint32_t portChip,
             const struct PlugPen* pen, const struct PlugKeys* keys, bool spg110);
void spgFree(struct Spg2xx* m);
void spgReset(struct Spg2xx* m);
// The buttons (Plug's bits) onto the board's ports, and the stick (Plug's) onto its ADC channels
void spgButtons(struct Spg2xx* m, uint16_t buttons, const int16_t stick[2]);
// Runs a frame, drawing the picture and making at most soundMax stereo samples; returns how many
size_t spgRunFrame(struct Spg2xx* m, uint32_t* picture, int16_t* sound, size_t soundMax);
// After a save state is put into m->s
void spgLoaded(struct Spg2xx* m);

// For the chip's parts: the bus as the CPU sees it, and the sound block (sound.c) at 0x3000-0x37FF
uint16_t spgBusRead(struct Spg2xx* m, uint32_t a);
void spgSoundReset(struct SpgSound* s);
uint16_t spgSoundRead(struct Spg2xx* m, unsigned a);
void spgSoundWrite(struct Spg2xx* m, unsigned a, uint16_t v);
void spgSoundSample(struct Spg2xx* m);
bool spgSoundIrq(const struct SpgSound* s);
bool spgSoundFiq(const struct SpgSound* s);
void spgSoundLoaded(struct SpgSound* s);
// The video DMA's done report, hz times a second from now
void spgDmaTimer(struct Spg2xx* m, uint32_t hz);

// The SPG110's video block (spg110.c): its registers at 0x2000-0x20FF (dot: where the beam is across the
// line, 0-319), its interrupt, and its picture
uint16_t spg110Read(struct Spg2xx* m, unsigned r, unsigned dot);
void spg110Write(struct Spg2xx* m, unsigned r, uint16_t v);
bool spg110Irq(const struct SpgState* s);
void spg110Blank(struct SpgState* s, bool on);
void spg110Position(struct SpgState* s);
void spg110DmaDone(struct SpgState* s);
void spg110DrawLine(struct Spg2xx* m, unsigned line);
