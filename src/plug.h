/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "sets.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// arqPLUG's machines: the plug-and-play TV games, one set at a time, its family and board picked by the
// set (src/sets.h). Each family is written from its chip's documents in src/<family>; until a family's
// machine lands, its sets load and show a black screen.

struct PlugFamilyInfo {
	const char* name;       // the chip family, as a message names it
	unsigned width, height; // its screen
	double fps;
	double soundRate;       // its sound's samples a second
};

const struct PlugFamilyInfo* plugFamilyInfo(enum PlugFamily family);

#define PLUG_MAX_WIDTH 1280
#define PLUG_MAX_HEIGHT 720
#define PLUG_SOUND_FRAMES 2048 // the most one frame makes (SPG2xx's 70312.5 Hz / 60 is 1172)

// The buttons, as bits of Plug.buttons: a pad as the RetroPad has it, which each board maps to its own
// controller (its stick, its buttons, its Menu or Pause).
enum {
	PLUG_UP = 1 << 0, PLUG_DOWN = 1 << 1, PLUG_LEFT = 1 << 2, PLUG_RIGHT = 1 << 3,
	PLUG_A = 1 << 4, PLUG_B = 1 << 5, PLUG_X = 1 << 6, PLUG_Y = 1 << 7,
	PLUG_L = 1 << 8, PLUG_R = 1 << 9, PLUG_START = 1 << 10, PLUG_SELECT = 1 << 11,
	PLUG_POINT = 1 << 12,  // the stick is a touch's place on the picture
	PLUG_L2 = 1 << 13, PLUG_R2 = 1 << 14, // held, the twelve above are a unit's extra keys
};

// The keys of a unit's own keyboard, as bits of Plug.typed: the letters from bit 0, the digits from 26, then these, named
// by what a Japanese computer's keyboard has there
enum PlugKey {
	PLUG_KEY_A = 0, PLUG_KEY_0 = 26,
	PLUG_KEY_MINUS = 36, PLUG_KEY_CARET, PLUG_KEY_AT, PLUG_KEY_BRACKET, PLUG_KEY_SEMICOLON, PLUG_KEY_COLON, PLUG_KEY_COMMA,
	PLUG_KEY_PERIOD, PLUG_KEY_SLASH, PLUG_KEY_RO, PLUG_KEY_SPACE, PLUG_KEY_SHIFT, PLUG_KEY_ERASE, PLUG_KEY_ENTER, PLUG_KEY_HOME,
	PLUG_KEY_MODE, PLUG_KEY_SMALL,   // its kana or romaji switch, and its small letters
	PLUG_KEYS
};

// The kinds of keyboard, by the keys they have
enum PlugKeyboard {
	PLUG_KEYBOARD_NONE,
	PLUG_KEYBOARD_HANDHELD, // the cartridge handhelds' letters
	PLUG_KEYBOARD_TOY,      // the keyboard toys' letters and digits
	PLUG_KEYBOARD_LINKED,   // the handheld with a second controller's letters
	PLUG_KEYBOARD_LAPTOP,   // a laptop's, every key
	PLUG_KEYBOARD_KANA,     // a letter pad, a kana a key
	PLUG_KEYBOARD_KEYPAD,   // a pad's digits, * and # (as - and ^)
};

// The memories a frontend keeps or looks into
enum PlugMemory {
	PLUG_MEMORY_SAVE, // the board's EEPROM or its flash, where it keeps scores and progress
	PLUG_MEMORY_RAM,  // the chip's RAM
};

struct Spg2xx;
struct Gpl;
struct Xavix;
struct Vt1682;
struct Z80tv;
struct Trk;
struct GpArm;
struct Monkey;
struct Titan;
struct Beena;
struct BeenaBook;
struct W90;
struct Plx;

struct Plug {
	struct PlugGame game;
	enum PlugFamily family;
	double fps; // the family's, or 50 on a PAL board
	// The family's machine, NULL until the family is written
	struct Spg2xx* spg;
	struct Gpl* gpl;
	struct Xavix* xav;
	struct Vt1682* vt;
	struct Elan* elan;
	struct X2* x2;
	struct S29* s29;
	struct Z80tv* ztv;
	struct Trk* trk;
	struct GpArm* gparm;
	struct Monkey* monkey;
	struct Titan* titan;
	struct Beena* beena;
	struct BeenaBook* book; // its cartridge's pages, or NULL
	struct BeenaBook* cards; // its reader's cards, or NULL
	struct W90* w90;
	struct Plx* plx;
	uint8_t* bootRom; // a GPL16250 NAND board's boot ROM, from its own archive
	// The buttons held, for the next frame (the bits above), and the left stick: -32768 to 32767,
	// right and down positive
	uint16_t buttons;
	int16_t stick[2];
	uint16_t buttons2; // the second player's, where a unit has two of what they hold
	int16_t stick2[2];
	enum PlugKeyboard keyboard; // the unit's own, whose held keys are the bits above in typed
	uint64_t typed;
	bool touch; // the board has a touch panel: the stick points at it and A presses there
	bool plainSpeech; // a player's choice: a speech chip's voice as it's coded, without the smoothing filter
	// The last frame: width by height, 0RGB8888, a row each width pixels
	uint32_t picture[PLUG_MAX_WIDTH * PLUG_MAX_HEIGHT];
	unsigned width, height;
	// Its sound, 16-bit stereo at the family's soundRate
	int16_t sound[2 * PLUG_SOUND_FRAMES];
	size_t soundFrames;
	// Frames since power on, and the sound's fraction of a sample carried between frames
	uint64_t frame;
	double soundCarry;
};

// Loads the set in the archive at path (src/sets.h). False with the reason in p->game.problem.
bool plugLoad(struct Plug* p, const char* path);
void plugUnload(struct Plug* p);
void plugReset(struct Plug* p);
void plugRunFrame(struct Plug* p);
// What time it is, for a unit with a clock of its own, in local seconds from 1 January 2005. Without it, always the same
void plugClock(struct Plug* p, uint32_t seconds);
// Whether anything on the board follows the stick: a stick, wheel, pedal, gun, mouse, touch panel, camera or tilt.
// Otherwise the stick does nothing and is free to press the D-pad.
bool plugStickUsed(const struct Plug* p);
// Whether the unit has a second of what its player holds, which buttons2 and stick2 work.
bool plugSecondPlayer(const struct Plug* p);
// One of the memories above, or NULL (and size 0) where the set has none
void* plugMemory(struct Plug* p, enum PlugMemory which, size_t* size);

size_t plugStateSize(const struct Plug* p);
void plugSave(const struct Plug* p, uint8_t* data);
// False, and nothing changed, if the state isn't one of this set's.
bool plugLoadState(struct Plug* p, const uint8_t* data, size_t size);
