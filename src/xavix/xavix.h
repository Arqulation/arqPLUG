/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../i2cmem.h"
#include "../i2cmem64.h"
#include "../sets.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// SSD Company's XaviX: a 6502 with a code bank and a data bank over a 24-bit bus, a far call and
// return, two tile layers and 256 sprites drawn from bitstreams, a hue-saturation-lightness palette,
// two DMA engines, a multiplier and a 16-voice sample player. docs/notes/xavix.md has the registers.

// The picture as MAME's model has it: 256 lines of 256 pixels, lines 16-239 shown
enum { XAV_WIDTH = 256, XAV_HEIGHT = 224, XAV_FIRST_LINE = 16, XAV_LINES = 256 };

// The CPU's registers: the 6502's, the two banks, and the hidden stack the far call and interrupts
// keep the code bank on
enum { XAV_FLASH = 0x200000 };

struct XavCpu {
	uint16_t pc;
	uint8_t a, x, y, s, p;
	uint8_t codeBank, dataBank;
	uint8_t j, k, l, m;   // the XaviX 2000's extra registers
	uint32_t pa, pb;      // and its 24-bit pointers
	uint8_t bankSp;
	uint8_t bankStack[256];
	bool nmi;               // an NMI edge not yet taken
	bool intNow, intPrev;   // an interrupt wanted at the end of the last cycle and of the one before
	bool jammed;            // stopped by a jam opcode until reset
};

// One sound voice's running state (its registers are in RAM)
struct XavVoice {
	uint32_t pos;   // sample address, 14 fraction bits
	uint16_t rate;  // the running rate, stepping toward the register's
	uint16_t lfsr;  // the noise mode's shift register
	uint16_t envAddr[2];
	uint8_t level[2];
	uint8_t mode, gain, envMode, bank, envBank;
	uint16_t loop, target;
	bool on;
};

// Everything a save state keeps
struct XavState {
	struct XavCpu cpu;
	uint8_t ram[0x4000];
	uint8_t sprites[0x800];
	uint8_t palette[0x200]; // 0x6800-0x69FF: low bytes, then high bytes
	uint8_t segments[0x20];
	uint8_t layer[2][8];
	uint8_t spriteMode;
	uint8_t spriteDma[7];
	uint8_t arena[3];
	uint8_t mix[3];
	uint8_t display;        // 0x6FF8
	uint8_t rasterX, rasterY;
	uint8_t text[3];        // the text array's three latches
	uint8_t soundRam[0x180];
	uint8_t sound[16];      // 0x75F0-0x75FF
	uint8_t busControl[3];  // 0x7900-0x7902
	uint8_t slot;           // 0x7810
	uint8_t dma[8];         // 0x7980-0x7987
	uint8_t portData[2], portDir[2];
	uint8_t eventEnable, eventStatus;
	uint8_t adc, adcControl;
	uint8_t timer[4];       // 0x7C00-0x7C03
	uint8_t shiftControl, shiftValue;
	uint8_t mulControl, mulA, mulB;
	uint16_t result;
	uint8_t vectors[7];     // 0x7FF9-0x7FFF: enable, NMI vector, 0x7FFC (unused), 0x7FFD, IRQ vector
	uint8_t irqSources;     // 0x7FFC
	uint8_t arenaToggle;
	bool highXUsed;         // a program has written the sprites' ninth X bits
	bool timerRunning;
	uint32_t timerCount;    // CPU cycles toward the timer's next step
	uint16_t line;
	uint32_t lineCycle;     // cycles into the line
	uint64_t clock;
	struct I2cMem eeprom;
	struct I2cMem cartEeprom; // a cartridge's own, on the cartridge bus
	uint8_t xioDir[3], xioOut[3]; // SuperXaviX's extra ports
	// SuperXaviX's other additions: the extended segments, the bitmap layer's palette, the two palette
	// ports' indexes, the plotter's registers, the CRTC block, the bitmap layer and the bus registers
	uint8_t extSegments[64];
	uint8_t bitPal[0x200];
	uint8_t palIndex[2];
	uint8_t plot[8];
	uint8_t crtc[0x28];
	uint8_t bitmap[0x18];
	uint8_t extBus[3];
	struct I2cMem clock35;    // a clock chip on extra port 1 (S-35390A)
	uint32_t clockFrames;   // towards its next second
	uint8_t flashStep, flashCommand; // the drawing board's flash: how far a command is in, and the one set up
	int8_t penMoved[2];               // the drawing board's pen: how far it moved since the program last cleared the axes
	uint8_t matBit;                   // the mat's register: the bit on its data line
	uint8_t footBit;        // the foot sensors' bit under way
	uint64_t footAt;        // and when it started
	uint16_t footKeys[2];   // what is held for each foot
	uint8_t footLift[2];    // and the pictures it stays in the air
	bool leftAimed;         // the stick moves the left one
	uint8_t handAt[2], handWay[2];    // before the camera: the pictures each hand has been moving for, and which way it goes
	bool cameraLit;                   // the camera's picture was taken with its lamp on
	uint32_t cameraClock;             // cycles into its picture
	uint8_t radioLeft;                // the motion controllers' receiver: the bits still to come of what it is putting on its line
	uint8_t swingLeft, swing;         // the frames a swing still has to go, and which it is
	uint8_t secondLeft : 4, second : 4;   // and the second player's
	uint16_t swingKeys, secondKeys;   // last frame's buttons
	uint32_t radioClock;              // cycles into the bit on the line
	uint64_t radioBits;               // those bits, lowest first; the line rests high
	uint8_t rodStep, rodCount;        // the fishing rod's talk with the program: where it is, and the bits so far
	// The music console's third outside chip: 16 registers of 11 bits, in words of 16
	uint16_t wordRegs[16];
	uint16_t word;                    // the bits so far
	uint8_t wordBits, wordLines;      // how many, and its lines as last seen: 1 the clock, 2 not selected
	bool wordOut;                     // what it puts on the data line
	uint8_t rodLines;                 // its two lines, high at rest: 1 the clock, 2 the data
	uint8_t rodTilt;                  // how the rod is held: 8 is level
	int8_t rodReel;                   // how fast the reel turns, and which way
	uint8_t romBank;        // the PC-style boards: extra port 2 bit 2 turns 5-6 MB onto the ROM's 7-8 MB
	uint8_t pltMode, pltHas, pltByte; // the plotter: pixels per write less one, and the byte it is filling
	uint32_t pltAddress;    // the plotter's bit address
	struct I2cMem64 eeprom64;     // a 24C64 on extra port 1
	struct XavVoice voice[16];
	uint32_t tempoCount[4];
	uint8_t soundLatch[2];
	uint32_t soundCarry;    // mixer ticks owed, in CPU cycles times 128
};

struct Xavix {
	struct XavState s;
	const uint8_t* rom;
	const uint8_t* cart; // a cartridge's ROM, on the bus below 6 MB; NULL for none
	uint32_t cartMask;
	// A cartridge's EEPROM on the cartridge bus (0 for none): its bytes, and which bus-control bit lets a
	// write to 0x3FFFFF reach it (bit 8 + n for 0x7901 bit n, else a 0x7900 bit)
	unsigned cartEeprom;
	uint16_t cartWriteBit;
	bool cartPort; // the console wires a cartridge's EEPROM to its own port, as its EEPROM
	const struct PlugPorts* ports; // what ports 0 and 1 read at rest, and the bits the buttons press
	uint32_t romMask;
	unsigned eeprom;          // its EEPROM's bytes, 0 for none
	uint8_t extraEeprom;      // its EEPROM on extra port 1, not port 1: 1 the one above, 2 a 24C64
	bool clockChip;           // a clock chip on extra port 1's bits 7 (SDA) and 6 (SCL)
	uint8_t region;           // what 0x6FF9 reads: its port list's PAL flag
	uint8_t sensorBits, sensorExtraBits; // port 1's and extra port 1's bits a sensor nobody models drives
	uint8_t sdaBit, sclBit;   // the port-1 pins it is on
	bool openDrain;
	bool pal, nvram, doubleClock;
	uint8_t generation; // 0 the original chip, 1 the XaviX 2000, 2 the 2002 (SuperXaviX)
	bool nvramZero; // its battery-kept RAM leaves the factory cleared, not filled
	uint16_t buttons;
	int16_t stick[2];
	uint16_t buttons2;       // the second player's
	int16_t stick2[2];
	uint32_t palette[256];    // the palette's colours as 0RGB8888, kept up to date
	uint8_t prio[2 * XAV_WIDTH];
	bool drawn[2 * XAV_WIDTH];      // a layer or sprite drew the pixel, over the back colour
	uint32_t line[2 * XAV_WIDTH]; // SuperXaviX: the tiles' and sprites' line, under the bitmap
	uint32_t bitPalette[256];   // SuperXaviX: the bitmap layer's colours
	unsigned width;             // the picture's width: 256, or SuperXaviX's 512
	const uint8_t* extra;       // a board's second ROM, which only pixel fetches reach
	uint32_t extraMask;
	// The PC-style and drawing boards' RAM on the external bus (set from the board, kept beside the state):
	// each window's bus address, length and offset into it
	uint8_t* extRam;
	uint32_t extRamSize;
	uint8_t* flash;             // the drawing board's flash, the last XAV_FLASH bytes of extRam; NULL elsewhere
	struct { uint32_t at, length, offset; } ramWindow[2];
	bool drawing;               // the drawing board, whose flash the plotter reaches
	bool fourKeys;   // four buttons on extra port 0's bits 0 to 3
	bool mat;        // a mat's 40-bit register on extra port 2: bit 4 selects it, 3 is its clock, 5 its data
	bool console0;   // the console cartridges that read those buttons on port 0 instead: bit 1 selects, 2 is the clock, 0 the data
	bool robotHead;    // the toy robot on the line is a cartridge's own
	uint8_t keyGrid;   // the buttons behind lines port 0 puts out: 1 the karaoke consoles', 2 the music console's
	uint8_t keyboard;        // a keyboard on the external bus (1 or 2, its layout), its held keys in typed (plug.h)
	uint64_t typed;
	bool bat;                // a bat with a tilt sensor and a swing sensor
	bool panels;             // a mat of six panels on extra port 0
	bool mouse;              // a mouse on the second pair of axes, its button on port 0's pin 7
	bool swapped;            // A and Y change places: the list has a gun's trigger on Y
	bool downEnters;         // A is its down too, which is what chooses in its menus
	uint8_t gun;             // a light gun, and the event that says it has seen the beam, as its bit
	uint8_t gunTop;          // what its line count reads at the picture's first line, less that line
	bool rackets;            // the table tennis unit's, whose bits are shorter
	bool swords;             // swings coded as the rackets' are, by a board that says so on port 1's pin 5
	bool ball;         // a ball that raises I/O event 0 again and again while it moves
	bool drums;        // two drum pads on the converter's channels 0 and 1
	bool plainKeys;    // no port list has its buttons: they're port 0's pins in order
	bool feet;              // the dance game's two foot sensors
	uint8_t cameraMiddle;   // the column the program draws in the middle
	uint8_t hands;     // the hands it follows, 1 or 2
	uint8_t camera;    // a 32x32 camera with a lamp of its own and the converter: 1 on port 1, 2 on extra port 1, 0 none
	uint8_t radio;     // whose controllers its receiver on port 1 bit 0 hears: 1 rackets, 2 bat and ball, 3 the golf sensor, 4 the fishing rod
	uint8_t stepBoard; // the number of the step sensor plugged into it, 1 (four pads) or 2 (six), whose pads follow the keys
	bool romWindow;             // 5-6 MB is a window extra port 2 can move
	uint8_t mouseRest[4];       // what 0x7B00, 0x7B01, 0x7B10 and 0x7B11 read with the mouse still
	uint32_t* picture;
	int16_t* sound;
	size_t soundFrames, soundMax;
};

// Takes the set's ROM and board (from its machine configuration's name CRC)
bool xavInit(struct Xavix* m, const uint8_t* rom, uint32_t size, uint32_t set, uint32_t machine, uint32_t portsName,
             const struct PlugPorts* ports);
// A cartridge, before the reset, with the EEPROM it carries (bytes, 0 for none)
// A board's second ROM (its "extra" region)
void xavExtra(struct Xavix* m, const uint8_t* rom, uint32_t size);
// A bitmap-palette entry's colour, after it changes
void xavBitmapPaletteEntry(struct Xavix* m, unsigned n);
// What a pixel fetch reads at a full address: SuperXaviX's can pass 24 bits
uint8_t xavPixelRead(const struct Xavix* m, uint32_t address);
bool xavCart(struct Xavix* m, const uint8_t* rom, uint32_t size, unsigned eeprom);
void xavFree(struct Xavix* m);
void xavReset(struct Xavix* m, bool power);
void xavButtons(struct Xavix* m, uint16_t buttons, const int16_t stick[2]);
void xavSecond(struct Xavix* m, uint16_t buttons, const int16_t stick[2]);
// Whether its receiver hears a second racket or sword
bool xavSecondHears(const struct Xavix* m);
// Runs a frame into picture (XAV_WIDTH by XAV_HEIGHT) and gives the stereo frames of sound made
size_t xavRunFrame(struct Xavix* m, uint32_t* picture, int16_t* sound, size_t most);
// After a save state is put back into m->s
void xavLoaded(struct Xavix* m);

// video.c
void xavPaletteEntry(struct Xavix* m, unsigned n);
void xavDrawLine(struct Xavix* m, unsigned line);
uint8_t xavVideoRead(const struct Xavix* m, uint32_t address);
