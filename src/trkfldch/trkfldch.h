/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The Winbond TV game chip of the 2006-2008 Konami plug-ins and others (MAME's trkfldch.cpp): a 65816
// at 20 MHz, 16 KB of RAM, a 320 by 240 picture of two tile layers over 41 by 30 tiles and 256 sprites,
// 256 colours given as Y, U and V, a DMA unit, and every interrupt through NMI with its handler from a
// table at the start of the ROM. The ROM fills the address space from 0x008000 on.

union TrkReg16 {
	uint16_t w;
	struct {
		uint8_t l, h;
	};
};
union TrkReg24 {
	uint32_t d;
	uint16_t w;
	struct {
		uint8_t l, h, b, unused;
	};
};
struct TrkCpu {   // arqSNES's struct W65816
	union TrkReg24 pc;
	union TrkReg16 a, x, y, z, s, d;
	uint8_t b;
	bool c, zf, i, df, xf, m, vf, n;
	bool e;
	bool irq;
	bool wai;
	bool stp;
	uint16_t vector;
	uint32_t mar;
	uint8_t mdr;
	union TrkReg24 u, v, w;
	uint32_t ad;
	uint8_t dr, dw;
	uint8_t op;
};

struct TrkState {
	struct TrkCpu cpu;
	uint8_t ram[0x4000];
	uint8_t sprites[0x500];
	uint8_t palette[0x300];
	uint8_t regs[0x100];   // 0x7800-0x78FF as written
	uint16_t pending;      // interrupt sources waiting, bit n for the handler at 2n in the table
	uint8_t source;        // the source whose handler the next NMI takes
	bool nmiLine, nmiPending;
	int32_t clock;         // CPU clocks into the line
	uint16_t line;
	uint8_t serialAt;      // the Lexibook pad's next bit
	uint8_t pad[3];
};

struct Trk {
	struct TrkState s;
	const uint8_t* rom;
	uint32_t romSize;
	uint32_t ports;        // the CRC of MAME's name for the set's input ports
	uint16_t buttons;
	uint32_t colours[256];
	bool debug;
};

bool trkInit(struct Trk* m, const uint8_t* rom, uint32_t size, uint32_t ports);
void trkReset(struct Trk* m);
void trkButtons(struct Trk* m, uint16_t buttons);
size_t trkRunFrame(struct Trk* m, uint32_t* picture, int16_t* sound, size_t max);
void trkLoaded(struct Trk* m);
