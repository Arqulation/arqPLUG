/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../sets.h"

#include "../../arqulators/cpu/m6502/m6502.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Elan's TV-game chips (docs/notes/elan.md): a 6502 with 16 KB of RAM, a 32 KB window onto a 24-bit
// ROM bus, six ADPCM sound channels, and one of two picture chips: the EU3A05's (one tilemap and a
// sprite list, also in the EU3A13 and EP3A19A) or the EU3A14's (ROM and RAM tile layers, bigger
// sprites, 512 colours).

enum { ELAN_WIDTH = 256, ELAN_HEIGHT = 224, ELAN_LINES = 256, ELAN_SOUND_RATE = 8000 };

enum ElanChip { ELAN_EU3A05, ELAN_EU3A13, ELAN_EU3A14, ELAN_EP3A19A };

// How a unit's buttons reach it: on the ports, or as messages
enum ElanController { ELAN_PAD, ELAN_GLOVES, ELAN_HANDSET, ELAN_LOCK };

struct ElanChannel {
	uint32_t pos;     // in nibbles
	int16_t signal;   // the ADPCM decoder's
	uint8_t step;
};

// What a save state holds
struct ElanState {
	struct M6502 cpu;
	uint8_t ram[0x4000];
	uint8_t palette[0x400];   // big-endian entries
	uint8_t sys[0x20];        // 0x5000-0x501F, as written
	uint8_t video[0x80];      // 0x5020-0x503F on the EU3A05's chip, 0x5100-0x517F on the EU3A14's
	uint8_t gpioDir[4], gpioOut[4];
	uint8_t adcRam[0x10];     // 0x5060-0x506F
	uint8_t sound[0x40];      // 0x5080-0x50BF
	uint8_t soundStopped;     // a bit for each channel
	struct ElanChannel channel[6];
	uint16_t bank;            // as latched
	uint16_t vector;          // what the NMI vector reads: the last interrupt's slot, 0 before any
	uint8_t extRam[2][0x10000]; // the boards' RAM at 0x400000 and 0x800000
	uint64_t cycles;          // since power on
	uint64_t nextTimer;       // the 2048 Hz interrupt's next tick, in cycles
	uint32_t soundSub;        // the cycles towards the next 8 kHz sample, times the sample rate
	uint32_t random;
	int32_t dcIn, dcOut;        // the output's coupling capacitor: last input, and output times 65536
};

struct Elan {
	struct ElanState s;
	const uint8_t* rom;
	uint32_t romSize, romMask;
	uint8_t* romCopy;         // the ROM as the board's lines or a set's patches change it
	const struct PlugPorts* ports;
	// The board
	enum ElanChip chip;
	bool pal;
	bool altTimer, timerOff, trackball;
	uint8_t extRamAt;         // bit 0 RAM at 0x400000, bit 1 at 0x800000
	uint16_t tileRamBase;     // the EU3A14's tilemap RAM past 0x200
	uint8_t spriteListDefault;
	bool lockPad;             // the lock chip has the first player's buttons
	enum ElanController controller;
	bool bothTimers;          // a program that uses timer levels 0 and 1
	double clock, fps;
	uint16_t buttons;
	bool gun;                 // a light gun, aimed by the stick
	int16_t stick[2];
	// The picture
	uint32_t colour[512];
	uint8_t prio[ELAN_WIDTH * ELAN_HEIGHT];
	uint32_t* picture;
	int16_t* sound;
	size_t soundFrames, soundMax;
};

bool elanInit(struct Elan* m, const uint8_t* rom, uint32_t size, uint32_t machine, uint32_t init,
              uint32_t portsName, const struct PlugPorts* ports);
void elanFree(struct Elan* m);
void elanReset(struct Elan* m);
void elanButtons(struct Elan* m, uint16_t buttons, const int16_t* stick);
size_t elanRunFrame(struct Elan* m, uint32_t* picture, int16_t* sound, size_t most);
void elanLoaded(struct Elan* m);

// video.c
void elanPaletteEntry(struct Elan* m, unsigned n);
void elanDrawFrame(struct Elan* m);
uint8_t elanExtRead(const struct Elan* m, uint32_t address);
