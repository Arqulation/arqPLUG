/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "z80.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Two small Z80 machines with a one-bit picture and a one-bit speaker:
//   the homebrew TV game: 32 KB of ROM, 16 KB of RAM and 8 KB of picture RAM, an 8255 whose port A reads
//     the stick and two buttons and whose port C's bit 0 drives the speaker; 216 by 213 pixels at 50 Hz,
//     each line 27 bytes of the picture RAM from 241 on, 30 apart, bit 0 leftmost. No interrupts.
//   the mahjong console: 16 KB of ROM, 1 KB of RAM, a 32 by 24 map of 8x8 tiles from a 2 KB tile ROM, a
//     keypad of three rows, and a speaker; 256 by 192 at 60 Hz. No interrupts either.

enum { Z80TV_GAME, Z80TV_MAHJONG };

struct Z80tvState {
	struct Z80 cpu;
	uint8_t ram[0x4000];
	uint8_t vram[0x2000];
	uint8_t ppi[4];     // the 8255's ports A-C as written, and its control
	uint8_t rows;       // the keypad rows chosen (low is chosen)
	uint8_t speaker;
	uint8_t pad[2];
	int32_t clock;      // CPU clocks into the frame
	uint32_t sampleAt;  // into the sample being made, in CPU clocks times 48000 (a sample is cpuHz of them)
	uint32_t sampleHigh;
	float hpIn, hpOut;  // the speaker's level through a high-pass, so silence sits at 0
};

struct Z80tv {
	struct Z80tvState s;
	int kind;
	const uint8_t* rom;
	uint32_t romSize;
	const uint8_t* tiles;
	uint32_t tilesSize;
	uint32_t cpuHz, frameClocks;
	unsigned width, height;
	double fps;
	uint16_t buttons;
	int16_t* sound;
	size_t soundCount, soundMax;
};

bool z80tvInit(struct Z80tv* m, int kind, const uint8_t* rom, uint32_t romSize, const uint8_t* tiles, uint32_t tilesSize);
void z80tvReset(struct Z80tv* m);
void z80tvButtons(struct Z80tv* m, uint16_t buttons);
size_t z80tvRunFrame(struct Z80tv* m, uint32_t* picture, int16_t* sound, size_t max);
void z80tvLoaded(struct Z80tv* m);
