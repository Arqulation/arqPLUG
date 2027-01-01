/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../i2cmem.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A big-endian ARM7TDMI at 81 MHz with its own start-up ROM, two layers of 16x16 tiles, 128 sprites and a bitmap, a sample
// queue and a chip that plays MIDI files (docs/notes/beena.md). The console reads picture-book cartridges with a pen

struct BeenaCpu {
	uint32_t r[16], cpsr, spsr;
	uint32_t bank[6][7];
	uint32_t bankSpsr[6];
	uint32_t prefetch[2];
	uint32_t mode;
	bool irqMasked, fiqMasked;
	bool fetchSeq;
	bool halted;
};

enum { BEENA_WIDTH = 704, BEENA_HEIGHT = 480, BEENA_IRAM = 0x4000, BEENA_RAM = 0x200000, BEENA_QUEUE = 512, BEENA_MIDI_QUEUE = 128 };

struct BeenaMidi {
	uint8_t queue[BEENA_MIDI_QUEUE];
	uint32_t at, count;
	uint8_t stage, running, meta, first;
	bool ended;
	uint32_t value, wait, length;
	uint32_t tempo;                // microseconds a quarter note
	uint64_t part;                 // microseconds times the division, towards the next tick
};

enum { BEENA_VOICES = 32 };

// A note, its places in the music ROM kept as offsets
struct BeenaVoice {
	bool on, released, held;       // held: let go, but the pedal keeps it
	uint8_t channel, key;
	uint16_t zone;                 // its zone's place, and the envelope step's it's in
	uint16_t step;
	uint32_t age;                  // in the chip's own samples
	uint32_t place, part;          // in its sample, and 16 bits of fraction
	float level, gain;
	float pitch, sway;             // the step for its key, and the vibrato's share so far
};

struct BeenaChannel {
	uint8_t program, volume, expression, pan;
	bool pedal;
	uint8_t bendRange, parameter[2];
	float bend;
};

struct BeenaState {
	struct BeenaCpu cpu;
	uint8_t iram[BEENA_IRAM];      // 0x20000000
	uint8_t video[0x100];          // 0x40000000
	uint8_t sprites[0x400];        // 0x40010000: 128 of four halfwords
	uint8_t palette[0x200];        // 0x40020000: 256 of BGR555
	uint8_t scrollY[0x300];        // 0x40030000
	uint8_t irq[0x10];             // 0x50000000
	uint8_t pcm[0x40];             // 0x50010000
	uint8_t sensors[0x80];         // 0x50020000
	uint8_t aux[0x100];            // 0x50030000
	uint8_t bus[0x40];             // 0x60020000: what the cartridge's window shows
	uint8_t midi[0x20];            // 0x70000000
	uint32_t pending;              // the interrupts waiting, as bits of 0x50000004
	struct I2cMem eeprom;          // 24C16
	int16_t queue[BEENA_QUEUE];    // samples to play
	uint32_t queueAt, queueCount;
	uint32_t samplePart;
	int32_t lastSample, nextSample;
	struct BeenaMidi music;
	struct BeenaVoice voices[BEENA_VOICES];
	struct BeenaChannel channels[16];
	bool synthOdd;                 // 44.1 kHz is two a sample of the chip's
	uint32_t line;
	uint64_t frames;
	uint32_t colours[256];         // the palette as 0RGB8888
	uint8_t page;                  // the book's open page: 0 for its cover, to 6
	bool onBook;                   // the pen is over the book, not the tablet
	int32_t pen[2];                // its place, -32768 to 32767
	uint8_t penShown;              // the frames it is still drawn over the picture
	uint32_t began;                // what its clock said when it was turned on, in seconds from 1 January 2005
	struct {
		uint8_t card;          // the one in hand
		bool shown;            // it is being looked at
		uint8_t stage;         // 0 idle, 1 the card is in, 2 its stripes go by
		uint8_t bit, left;     // the stripe, and how many more reads it lasts
		bool sync;
		uint16_t code;
	} reader;
	uint16_t held;                 // the buttons of the last frame
};

struct Inst;
struct PlugReader;

struct Beena {
	struct BeenaState s;
	const uint8_t* bios;       // 128 KB
	const uint8_t* tones;      // the music chip's ROM, 32 KB, or NULL: silent
	const uint8_t* rom[2];     // at 0x80000000 and 0xA0000000, or NULL
	uint32_t romSize[2];
	uint8_t* ram;              // 0xC0000000
	uint8_t* codeNone;
	uint32_t codePage;
	const uint8_t* code;
	struct Inst* decoded;
	bool touched;
	uint16_t buttons;
	int16_t stick[2];
	unsigned width, height;
	uint32_t* picture;
	const uint16_t* keys;          // a unit's of its own instead of a book: Plug's button for each bit, six, or NULL
	const struct PlugReader* reader; // its card reader, or NULL
	bool debug;
	uint32_t events[8];
};

bool beenaInit(struct Beena* m, const uint8_t* bios, const uint8_t* tones);
// A ROM at place 8 or 10, the address's top digit, or 0 for where its own header says
void beenaRom(struct Beena* m, const uint8_t* rom, size_t size, unsigned place);
void beenaFree(struct Beena* m);
void beenaReset(struct Beena* m);
void beenaLoaded(struct Beena* m);
// Draws a frame, its size in width and height, and returns its stereo samples at 44.1 kHz
size_t beenaRunFrame(struct Beena* m, uint32_t* picture, int16_t* sound, size_t max);

// video.c
void beenaColour(struct Beena* m, unsigned n);
void beenaLine(struct Beena* m, unsigned line);

// midi.c
void beenaMidiReset(struct Beena* m);
uint32_t beenaMidiStatus(const struct Beena* m);
void beenaMidiControl(struct Beena* m, uint32_t v);
void beenaMidiPut(struct Beena* m, uint32_t word);
void beenaMidiDirect(struct Beena* m, uint32_t word);
void beenaMidiRun(struct Beena* m, unsigned microseconds);

// synth.c
void beenaSynthReset(struct Beena* m);
void beenaNote(struct Beena* m, uint8_t status, uint8_t a, uint8_t b);
// Adds the music to count stereo samples at 44.1 kHz
void beenaSynth(struct Beena* m, int32_t* mix, unsigned count);

static inline uint32_t beenaGet16(const uint8_t* p) { return (uint32_t) (p[0] << 8 | p[1]); }
static inline uint32_t beenaGet32(const uint8_t* p) { return (uint32_t) p[0] << 24 | (uint32_t) (p[1] << 16 | p[2] << 8 | p[3]); }
