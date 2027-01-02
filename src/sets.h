/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "regions.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The sets arqPLUG knows, and a set loaded from its archive (and its parent's) into the regions its
// machine reads. The table is src/sets.inc and src/regions.h, made by tools/mksets.py from MAME 0.289's
// ROM lists. Regions hold their bytes as MAME holds them on a little-endian host, so a 16-bit CPU's
// words read little-endian whatever the host.

// The chip families, by the driver MAME has them in (docs/PLAN.md)
enum PlugFamily {
	PLUG_FAMILY_SPG2XX,
	PLUG_FAMILY_SPG110,
	PLUG_FAMILY_GPL16250,
	PLUG_FAMILY_XAVIX,
	PLUG_FAMILY_ELAN,
	PLUG_FAMILY_VT1682,
	PLUG_FAMILY_SPG29X,
	PLUG_FAMILY_XAVIX2,
	PLUG_FAMILY_GPARM,
	PLUG_FAMILY_POLLUX,
	PLUG_FAMILY_BEENA,
	PLUG_FAMILY_OTHER,
	PLUG_FAMILIES
};

enum PlugStepOp {
	PLUG_STEP_REGION,   // a region of `length` bytes, filled with the low byte of `crc`
	PLUG_STEP_LOAD,     // `length` bytes of a file (of `fileSize` bytes in all) into the last region made
	PLUG_STEP_CONTINUE, // the same file's next `length` bytes, at `offset`
	PLUG_STEP_RELOAD,   // the same file's first `length` bytes again, at `offset`
	PLUG_STEP_IGNORE,   // the same file's next `length` bytes passed over
	PLUG_STEP_FILL,     // `length` bytes at `offset` set to the value in `crc`
	PLUG_STEP_COPY,     // `length` bytes from region `flags` at offset `crc`, to `offset`
};

enum {
	PLUG_ROM_SWAP = 1 << 0,    // each group's bytes reversed
	PLUG_ROM_NODUMP = 1 << 1,  // never read out of a board: nothing to load
	PLUG_ROM_BADDUMP = 1 << 2, // MAME marks the dump as known to be bad
	PLUG_REGION_BE16 = 1 << 3, // a big-endian region of 16-bit words
	PLUG_REGION_BE32 = 1 << 4, // the same of 32-bit words
};

// A step of a set's loading, as MAME lists its ROMs. A file's `length` bytes go to `offset` in the
// region, `group` bytes at a time with `skip` bytes passed over after each group.
struct PlugStep {
	uint8_t op, region;
	uint32_t name; // the CRC-32 of the file's name, in lower case
	uint32_t crc;
	uint32_t offset, length;
	uint32_t fileSize;
	uint8_t group, skip;
	uint8_t flags;
};

enum {
	PLUG_SET_NOT_WORKING = 1 << 0, // MAME 0.289 marks it not working
	PLUG_SET_DISK = 1 << 1,        // it has a CD or DVD as well, which isn't read
	PLUG_SET_CART = 1 << 2,        // a cartridge from a software list, its parent the set it plugs into
};

struct PlugSet {
	uint32_t name;   // the CRC-32 of the set's name, in lower case
	uint32_t parent; // the same of its parent's, 0 for none
	uint8_t family;  // enum PlugFamily
	// The CRC-32s of MAME's names for its machine configuration, its input ports and its init
	uint32_t machine, ports, init;
	uint16_t flags;
	uint16_t first, count; // its steps
	uint16_t input;        // its input ports in plugPorts
	uint16_t board;        // its board in plugBoards
	uint8_t scramble;      // enum PlugScramble: how its board crosses the ROM's lines
	uint8_t serialPort;    // the port its serial ID chip is on plus one, 0 for none
	uint8_t pulse;         // its square-wave device in plugPulses, 0 for none
	uint32_t portChip;     // enum PlugPortChip flags: chips on the ports
	uint8_t pen;           // its pen panel in plugPens, 0 for none
	uint8_t keys;          // its extra keys in plugKeys, 0 for none
	uint8_t pins;          // its keys in plugPins, 0 for none (GeneralPlus ARM)
};

enum {
	PLUG_BOARD_PAL = 1 << 0,       // a 50 Hz board
	PLUG_BOARD_RAM_SAVED = 1 << 1, // its RAM is kept by a battery
	PLUG_BOARD_CUSTOM = 1 << 2,    // its map does more than a ROM window and RAM
	PLUG_BOARD_FLASH = 1 << 3,     // its program is in AMD-style flash, which the game writes
	PLUG_BOARD_MICROWIRE = 1 << 4, // its EEPROM is a 93C66 on four lines, not I2C
	PLUG_BOARD_SPRITES_LOW = 1 << 5, // GPL16250: sprites ignore the palette control's upper-bank bit
	PLUG_BOARD_CS1_RAM = 1 << 6,     // GPL16250: RAM of ramWords on chip select 1
	PLUG_BOARD_NAND = 1 << 7,        // GPL16250: the program is in NAND flash, RAM of ramWords on chip select 1
	PLUG_BOARD_NAND_2048 = 1 << 8,   // the NAND's pages are 2048 bytes and 64 spare, not 512 and 16
	PLUG_BOARD_NAND_128 = 1 << 15,    // and those have 128 spare
	PLUG_BOARD_GPL_B = 1 << 9,       // a GPL16258VB, whose boot ROM nobody has read out
	PLUG_BOARD_PORTD_BANK = 1 << 10, // GPL16250: port D's top six bits bank the ROM in 256K words, in a 1M window
	PLUG_BOARD_LCD_160 = 1 << 11,    // GPL16250: a 160x128 screen, the picture's top left
	PLUG_BOARD_PORTA_BANK = 1 << 14, // GPL16250: port A's top three bits bank the ROM in 8M words
	PLUG_BOARD_PORTBD_BANK = 1 << 16, // GPL16250: port D's top two bits and B's 5 and 7 bank the ROM in 4M words
	PLUG_BOARD_FRAME_END = 1 << 13,  // GPL16250: its vblank handler waits for the frame-end interrupt, or clears it
	PLUG_BOARD_SPI = 1 << 12,        // GPL16250: the program is in SPI flash, RAM as on a NAND board
};

// A set's board, from its machine configuration: the ROM's window from address 0 (words), whether the
// ROM repeats through the whole map, RAM over the map's top, its I2C EEPROM's size (bytes, 0 for
// none) and the port and bits its SDA and SCL are on (for a 93C66, DI and CLK, then CS and DO), the ADC channels something is wired to, those
// reading a stick's X, its Y, or either turned around, and those on a pedal or plunger (reading 0 at rest;
// a bit each) with what they read pressed all the way, the sprites the chip draws, and the port pins
// moving the ROM through its window
enum {
	PLUG_LINE_UPPER = 1 << 0,  // it banks only the window's upper half
	PLUG_LINE_TURNED = 1 << 1, // it reads the pin turned around
	PLUG_LINE_HIGH = 1 << 2,   // it rests high where the port doesn't drive it
	PLUG_LINE_FLIP = 1 << 3,   // it flips at each rising edge of its pin (starting high with PLUG_LINE_HIGH)
	PLUG_LINE_LATCHED = 1 << 4, // it follows its pin only while the port's pins 0-7 are driven low
	PLUG_LINE_RAM = 1 << 5,     // it follows its pin only while the CPU runs from internal RAM
	PLUG_LINE_KEPT = 1 << 6,    // it keeps its last driven level once the port stops driving it
};

// A bank line: its port (0-2), pin (16 for one held high), the words it moves the ROM by as a power
// of two, and PLUG_LINE_ flags
struct PlugBankLine {
	uint8_t port, pin, shift, flags;
};

struct PlugBoard {
	uint32_t rom;
	bool mirrored;
	uint32_t ram, ramWords;
	uint16_t eeprom;
	uint8_t eepromPort, eepromSda, eepromScl, eepromCs, eepromDo;
	uint8_t adc, stickX, stickY, stickTurned;
	uint8_t pedals;
	uint16_t pedalMost;
	uint16_t sprites;
	uint8_t bankLines;
	struct PlugBankLine bank[12];
	uint32_t flags;
};

// A set's input ports, as MAME describes them: what P1, P2 and P3 read with nothing pressed, the bits
// the board drives (the chip's pulls decide the rest), and the port (0-2, 0xFF for none) and bit each
// of Plug's buttons flips
enum { PLUG_PORT_UNIT = 3 }; // the "port" of a button that comes in through the receiver or by radio

struct PlugPorts {
	uint16_t idle[3], driven[3];
	uint8_t port[12];
	uint16_t mask[12];
	// A key matrix, its pins as 1 + port * 16 + pin and 0 for none: the one a button joins its own to, and for a
	// touch panel, the pins of its columns left to right and of its rows top to bottom, as the picture has them
	uint8_t row[12];
	uint8_t across[8], down[8];
	bool tilt; // an accelerometer on port B, tilted by the stick
	uint8_t camera[2]; // the data and clock pins of a camera on the sensor port, numbered the same way
	uint8_t guard; // which of gpl.c's guard chips it has, 0 for none
	uint8_t unit[2]; // the data and clock pins, on port A, of a remote's receiver with the console's clock in it
	bool radio; // a gun's wireless chip on port A's pins 8 to 11, and a reply chip on its pins 3 to 5 and 7
	// A remote's radio on the SPI controller. 1: port A's pin 2 selects it, 1 enables it, D12 is its interrupt.
	// 2: port B's pin 11 selects it and pin 8 is up once a packet is sent or received.
	// 3: no radio on the controller but a receiver on port B's pin 8, which passes on a code for what's held
	// 4: a motion sensor, with port B's pin 3 to select it, in a handle whose buttons are on the ports. Up on the stick leans it back
	// 5: the same, but up leans it forward, for a game that rolls something away from the player
	uint8_t remote;
	uint8_t formatted[8]; // how a new save EEPROM starts, the rest of it 0; all 0 for a blank one, which is all 0xFF
	bool dial; // a dial on L and R that closes contacts on port B's pins 12, 10 and 11 in turn as it goes forwards
};

struct PlugRegionData {
	uint8_t* data;
	uint32_t size;
};

struct PlugGame {
	const struct PlugSet* set;
	struct PlugRegionData region[PLUG_REGIONS];
	int badDumps;      // files loaded that MAME marks as bad dumps
	char problem[512]; // why it didn't load
};

// Loads the set in the archive (.zip or .7z) at path: the set its name names, or else the one whose files
// it holds, every file found by its CRC in it or in its parent's archive beside it. False with the reason
// in g->problem.
bool plugGameLoad(struct PlugGame* g, const char* path);
void plugGameFree(struct PlugGame* g);
// The set whose archive has this name (a path; the folders and .zip or .7z are dropped), NULL for none.
const struct PlugSet* plugSetByName(const char* path);
// A file by its CRC and size from the archive of the named set or device beside path (as a set's parent is
// found), allocated; NULL if it isn't there.
uint8_t* plugBesideFile(const char* path, const char* name, uint32_t crc, uint32_t size);
// The CRC-32 of a name in lower case, as tools/mksets.py keeps names.
uint32_t plugNameCrc(const char* name, size_t n);
extern const char* const plugRegionNames[PLUG_REGIONS];
extern const struct PlugPorts plugPorts[];
extern const struct PlugBoard plugBoards[];

// Chips on the ports (docs/notes/key-chip.md, docs/notes/sequence-chip.md, docs/notes/reply-chip.md,
// docs/notes/keyboard.md, docs/notes/poker-controllers.md, docs/notes/touch-panel.md), as flags
enum PlugPortChip {
	PLUG_CHIP_KEY = 1 << 0,
	PLUG_CHIP_SEQUENCE = 1 << 1,
	PLUG_CHIP_REPLY = 1 << 2,
	PLUG_CHIP_KEYBOARD = 1 << 3,
	PLUG_CHIP_CONTROLLERS = 1 << 4,
	PLUG_CHIP_TOUCH = 1 << 5, // a touch panel on the SPI port
	PLUG_CHIP_MOUSE = 1 << 6, // a mouse's phases on port A pins 8 to 11
	PLUG_CHIP_CHECK = 1 << 7, // a chip on port A that has to answer before the buttons count
	PLUG_CHIP_CAMERA = 1 << 8, // a camera, whose moving parts the video chip marks
	PLUG_CHIP_VOICE = 1 << 9, // a chip on the UART that hears spoken words: buttons A, B, X, Y, L, R say them
	PLUG_CHIP_CLOCK = 1 << 10, // GeneralPlus ARM: a clock chip of its own, and no crystal for the one inside
	PLUG_CHIP_BUS_TURNED = 1 << 11, // and its bus has the clock on port C pin 1, the data on 2
	PLUG_CHIP_CARD = 1 << 12, // GeneralPlus ARM: a blank SD card for the one inside that wasn't dumped
	PLUG_CHIP_ON_ITS_SIDE = 1 << 13, // GeneralPlus ARM: held upright, the picture turned a quarter to the right
	PLUG_CHIP_LOCK = 1 << 14, // GeneralPlus ARM: a lock chip the program wants four numbers from at its start
	PLUG_CHIP_CELL = 1 << 15, // GeneralPlus ARM: a rechargeable cell, half its voltage on ADC channel 4 and 1.8 V on 5
	PLUG_CHIP_OTHER_SIDE = 1 << 16, // GeneralPlus ARM: and to the left
	PLUG_CHIP_FRAME_PULSE = 1 << 17, // GeneralPlus ARM: the panel tells of each frame on an interrupt pin
	PLUG_CHIP_LENS = 1 << 18, // GeneralPlus ARM: a camera on the settings chip's bus
	PLUG_CHIP_LENS_BESIDE = 1 << 19, // GeneralPlus ARM: a camera on two lines of its own
	PLUG_CHIP_SPEECH = 1 << 20, // a speech decoder on the serial interface and port C
	PLUG_CHIP_REMOTE = 1 << 21, // a remote whose buttons and tilt come over the UART
	PLUG_CHIP_STRUMMED = 1 << 22, // a guitar's buttons, one at a time on the same pins
	PLUG_CHIP_SHIFTED = 1 << 23, // two pads behind a receiver that gives their buttons one at a time on port A
	PLUG_CHIP_BIKE = 1 << 24, // an exercise bike's handlebar and pedals on ports A and C
	PLUG_CHIP_DESK = 1 << 25, // a cordless keyboard and its mouse, on the UART
};

// A device that puts square waves on pins once another pin changes: the port (0-2), the starting pin,
// whether it starts on a falling edge (else a rising one), and each wave's pin and half period in
// milliseconds (0 for no second wave)
struct PlugPulse {
	uint8_t port, start, falling, out[2];
	uint16_t halfMs[2];
};
extern const struct PlugPulse plugPulses[];

// A resistive touch panel with a pen, X on ADC channel 1 and Y on 0: what they read at the picture's edges, and
// whether port B pin 2 high makes channel 0 tell if the pen is down (docs/notes/pen-panel.md). On the GeneralPlus
// ARM boards X is on channel 0 and Y on 1, in the top bits, and sensed is port F pin 6 high while the pen is down
struct PlugPen {
	uint16_t left, right, top, bottom;
	bool sensed, swapped;   // (swapped: X on channel 1 and Y on 0)
};
extern const struct PlugPen plugPens[];

// A key grid's keys that have no button of their own: the twelve buttons' while L2 is held, then while R2 is. The pin
// a key reads on and the pin across it, numbered as in PlugPorts, 0 for none
struct PlugKeys {
	uint8_t pin[24], across[24];
};
extern const struct PlugKeys plugKeys[];

// The barcode cards of a set with a reader
struct PlugCard {
	uint16_t code;
	uint32_t picture; // the CRC-32 of its picture's file, 0 for none
};
extern const struct PlugCard plugCards[];

struct PlugReader {
	uint32_t set; // the CRC-32 of the set's name, 0 after the last
	uint16_t first, count; // its cards
	uint8_t bits, hold;    // a code's bits, and how many reads a stripe lasts
	uint8_t apart;         // the stripes have gaps between them
};
extern const struct PlugReader plugReaders[];

// The pins of a GeneralPlus ARM board's keys, in the order of the buttons: sixteen a port, plus one; 0 for none.
// A press turns the pin round from its rest, or in a key grid joins it to the pin across, numbered the same way
struct PlugPins {
	uint8_t pin[12], across[12];
	uint8_t mouse;   // a mouse sensor, moved with the stick, and which of the wirings in gparm/mouse.c it has
	uint8_t chip;    // a pin expander for the keys, its pins numbered on from the ports' 128 (gparm/keypins.c): 1 on the
	                 // SPI port, picked by pin B8, 2 by pin C10, 3 to 5 by hand, on that file's wirings; 6 is a touch panel in
	                 // a key grid (gparm.c), and 7 on the SPI port, picked by pin F5
	uint8_t typing;  // its keyboard in plugTyping, 0 for none
};
extern const struct PlugPins plugPins[];

// Where a keyboard's keys are in the key grid, in the order of enum PlugKey (plug.h), numbered as in PlugPins
struct PlugTyping {
	uint8_t pin[53], across[53];
};
extern const struct PlugTyping plugTyping[];
extern const size_t plugSetCount;

// The nth of a book's page pictures (.png) in an archive, malloc'd; NULL when it has none. The pages are the pictures named
// "0 - ", in order. With size NULL, only whether there is one, as a pointer not to be used or freed
void* plugPicture(const char* path, unsigned n, size_t* size);
// A file in an archive by its CRC-32, malloc'd; NULL when it isn't there
void* plugFile(const char* path, uint32_t crc, size_t* size);
