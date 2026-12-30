/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "typing.h"
#include "osk.h"

// What a key presses: one of the unit's keys (enum PlugKey), that one with Shift, or buttons
enum { KEY, SHIFTED, BUTTON };

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
#define L(label, row, x) { label, row, x, 2, KEY, PLUG_KEY_A + label[0] - 'A' }
#define D(label, row, x) { label, row, x, 2, KEY, PLUG_KEY_0 + label[0] - '0' }
#define TOP_LETTERS(row, x) L("Q", row, x), L("W", row, x + 2), L("E", row, x + 4), L("R", row, x + 6), L("T", row, x + 8), \
	L("Y", row, x + 10), L("U", row, x + 12), L("I", row, x + 14), L("O", row, x + 16), L("P", row, x + 18)
#define MIDDLE_LETTERS(row, x) L("A", row, x), L("S", row, x + 2), L("D", row, x + 4), L("F", row, x + 6), L("G", row, x + 8), \
	L("H", row, x + 10), L("J", row, x + 12), L("K", row, x + 14), L("L", row, x + 16)
#define BOTTOM_LETTERS(row, x) L("Z", row, x), L("X", row, x + 2), L("C", row, x + 4), L("V", row, x + 6), L("B", row, x + 8), \
	L("N", row, x + 10), L("M", row, x + 12)
#define DIGITS(row, x) D("1", row, x), D("2", row, x + 2), D("3", row, x + 4), D("4", row, x + 6), D("5", row, x + 8), \
	D("6", row, x + 10), D("7", row, x + 12), D("8", row, x + 14), D("9", row, x + 16), D("0", row, x + 18)

// The cartridge handheld's
static const struct OskKey handheld[] = {
	TOP_LETTERS(0, 0),
	MIDDLE_LETTERS(1, 1),
	{ "SHF\n\1", 2, 0, 3, KEY, PLUG_KEY_SHIFT }, BOTTOM_LETTERS(2, 3), { "DEL", 2, 17, 3, KEY, PLUG_KEY_ERASE },
	{ "HOME", 3, 0, 3, KEY, PLUG_KEY_HOME }, { "MODE", 3, 3, 3, KEY, PLUG_KEY_MODE }, { "SPACE", 3, 6, 10, KEY, PLUG_KEY_SPACE },
	{ "ENTER", 3, 16, 4, KEY, PLUG_KEY_ENTER },
};

// The keyboard toys'
static const struct OskKey toy[] = {
	DIGITS(0, 0), { "DEL", 0, 20, 3, KEY, PLUG_KEY_ERASE },
	TOP_LETTERS(1, 1), { "^", 1, 21, 2, BUTTON, PLUG_UP },
	MIDDLE_LETTERS(2, 2), { "ENTER", 2, 20, 3, KEY, PLUG_KEY_ENTER },
	{ "SHF\n\1", 3, 0, 3, KEY, PLUG_KEY_SHIFT }, BOTTOM_LETTERS(3, 3), { ",", 3, 17, 2, KEY, PLUG_KEY_COMMA },
	{ ".", 3, 19, 2, KEY, PLUG_KEY_PERIOD },
	{ "SPACE", 4, 3, 14, KEY, PLUG_KEY_SPACE }, { "{", 4, 17, 2, BUTTON, PLUG_LEFT }, { "~", 4, 19, 2, BUTTON, PLUG_DOWN },
	{ "}", 4, 21, 2, BUTTON, PLUG_RIGHT },
};

// The handheld with a second controller's
static const struct OskKey linked[] = {
	TOP_LETTERS(0, 0),
	MIDDLE_LETTERS(1, 0), { ".", 1, 18, 2, KEY, PLUG_KEY_PERIOD },
	{ "SHF\n\1", 2, 0, 3, KEY, PLUG_KEY_SHIFT }, BOTTOM_LETTERS(2, 3), { "DEL", 2, 17, 3, KEY, PLUG_KEY_ERASE },
	{ "HOME", 3, 0, 3, KEY, PLUG_KEY_HOME }, { "KANA", 3, 3, 3, KEY, PLUG_KEY_MODE }, { "SMALL", 3, 6, 3, KEY, PLUG_KEY_SMALL },
	{ "SPACE", 3, 9, 7, KEY, PLUG_KEY_SPACE }, { "ENTER", 3, 16, 4, KEY, PLUG_KEY_ENTER },
};

// The laptop's
static const struct OskKey laptop[] = {
	DIGITS(0, 0), { "-", 0, 20, 2, KEY, PLUG_KEY_MINUS }, { "\3", 0, 22, 2, KEY, PLUG_KEY_CARET },
	{ "DEL", 0, 24, 3, KEY, PLUG_KEY_ERASE },
	TOP_LETTERS(1, 1), { "@", 1, 21, 2, KEY, PLUG_KEY_AT }, { "HOME", 1, 23, 4, KEY, PLUG_KEY_HOME },
	MIDDLE_LETTERS(2, 2), { ";", 2, 20, 2, KEY, PLUG_KEY_SEMICOLON }, { ":", 2, 22, 2, KEY, PLUG_KEY_COLON },
	{ "]", 2, 24, 3, KEY, PLUG_KEY_BRACKET },
	{ "SHF\n\1", 3, 0, 3, KEY, PLUG_KEY_SHIFT }, BOTTOM_LETTERS(3, 3), { ",", 3, 17, 2, KEY, PLUG_KEY_COMMA },
	{ ".", 3, 19, 2, KEY, PLUG_KEY_PERIOD }, { "/", 3, 21, 2, KEY, PLUG_KEY_SLASH }, { "\\", 3, 23, 2, KEY, PLUG_KEY_RO },
	{ "^", 3, 25, 2, BUTTON, PLUG_UP },
	{ "KANA", 4, 0, 4, KEY, PLUG_KEY_MODE }, { "SMALL", 4, 4, 4, KEY, PLUG_KEY_SMALL }, { "SPACE", 4, 8, 8, KEY, PLUG_KEY_SPACE },
	{ "ENTER", 4, 16, 5, KEY, PLUG_KEY_ENTER }, { "{", 4, 21, 2, BUTTON, PLUG_LEFT }, { "~", 4, 23, 2, BUTTON, PLUG_DOWN }, { "}", 4, 25, 2, BUTTON, PLUG_RIGHT },
};

// The letter pads', a kana a key, in the kana's own order with a column for each consonant. GA and PA are the two voicing
// marks, TT the small tsu
#define K(label, row, column, c) { label, row, 2 * (column), 2, KEY, PLUG_KEY_A + (c) - 'A' }
#define N(label, row, column, d) { label, row, 2 * (column), 2, KEY, PLUG_KEY_0 + (d) }
#define S(label, row, column, key) { label, row, 2 * (column), 2, KEY, key }
#define SHIFT(label, row, column, key) { label, row, 2 * (column), 2, SHIFTED, key }
static const struct OskKey kana[] = {
	N("A", 0, 0, 3), K("KA", 0, 1, 'T'), K("SA", 0, 2, 'X'), K("TA", 0, 3, 'Q'), K("NA", 0, 4, 'U'), K("HA", 0, 5, 'F'),
	K("MA", 0, 6, 'J'), N("YA", 0, 7, 7), K("RA", 0, 8, 'O'), N("WA", 0, 9, 0), { "DEL", 0, 20, 4, KEY, PLUG_KEY_ERASE },
	K("I", 1, 0, 'E'), K("KI", 1, 1, 'G'), K("SHI", 1, 2, 'D'), K("CHI", 1, 3, 'A'), K("NI", 1, 4, 'I'), K("HI", 1, 5, 'V'),
	K("MI", 1, 6, 'N'), S("GA", 1, 7, PLUG_KEY_AT), K("RI", 1, 8, 'L'), SHIFT("WO", 1, 9, PLUG_KEY_0),
	{ "LETTERS", 1, 20, 4, KEY, PLUG_KEY_MODE },
	N("U", 2, 0, 4), K("KU", 2, 1, 'H'), K("SU", 2, 2, 'R'), K("TSU", 2, 3, 'Z'), N("NU", 2, 4, 1), N("FU", 2, 5, 2),
	SHIFT("MU", 2, 6, PLUG_KEY_BRACKET), N("YU", 2, 7, 8), S("RU", 2, 8, PLUG_KEY_PERIOD), K("N", 2, 9, 'Y'),
	{ "MENU", 2, 20, 4, KEY, PLUG_KEY_HOME },
	N("E", 3, 0, 5), S("KE", 3, 1, PLUG_KEY_COLON), K("SE", 3, 2, 'P'), K("TE", 3, 3, 'W'), S("NE", 3, 4, PLUG_KEY_COMMA),
	S("HE", 3, 5, PLUG_KEY_CARET), S("ME", 3, 6, PLUG_KEY_SLASH), S("PA", 3, 7, PLUG_KEY_BRACKET),
	S("RE", 3, 8, PLUG_KEY_SEMICOLON), SHIFT("-", 3, 9, PLUG_KEY_MINUS), { "SPACE", 3, 20, 4, KEY, PLUG_KEY_SPACE },
	N("O", 4, 0, 6), K("KO", 4, 1, 'B'), K("SO", 4, 2, 'C'), K("TO", 4, 3, 'S'), K("NO", 4, 4, 'K'),
	S("HO", 4, 5, PLUG_KEY_MINUS), K("MO", 4, 6, 'M'), N("YO", 4, 7, 9), S("RO", 4, 8, PLUG_KEY_RO), SHIFT("TT", 4, 9, PLUG_KEY_A + 25),
	{ "ENTER", 4, 20, 4, KEY, PLUG_KEY_ENTER },
};

// The first pad's keypad on the plug-in console
static const struct OskKey keypad[] = {
	D("1", 0, 0), D("2", 0, 2), D("3", 0, 4), D("4", 1, 0), D("5", 1, 2), D("6", 1, 4), D("7", 2, 0), D("8", 2, 2), D("9", 2, 4),
	{ "*", 3, 0, 2, KEY, PLUG_KEY_MINUS }, D("0", 3, 2), { "#", 3, 4, 2, KEY, PLUG_KEY_CARET },
};

void typingUse(enum PlugKeyboard kind) {
	static const struct OskPage pages[] = {
		[PLUG_KEYBOARD_HANDHELD] = { "KEYBOARD", handheld, COUNT(handheld), "DEL", "ENTER" },
		[PLUG_KEYBOARD_TOY] = { "KEYBOARD", toy, COUNT(toy), "DEL", "ENTER" },
		[PLUG_KEYBOARD_LINKED] = { "KEYBOARD", linked, COUNT(linked), "DEL", "ENTER" },
		[PLUG_KEYBOARD_LAPTOP] = { "KEYBOARD", laptop, COUNT(laptop), "DEL", "ENTER" },
		[PLUG_KEYBOARD_KANA] = { "LETTER PAD", kana, COUNT(kana), "DEL", "ENTER" },
		[PLUG_KEYBOARD_KEYPAD] = { "KEYPAD", keypad, COUNT(keypad), NULL, NULL },
	};
	static const struct OskPage* page;
	page = &pages[kind];
	oskUse(&page, kind != PLUG_KEYBOARD_NONE);
}

static struct Plug* typedOn;

static void press(const struct OskKey* key) {
	if (key->target == BUTTON) {
		typedOn->buttons |= (uint16_t) key->code;
		return;
	}
	typedOn->typed |= 1ull << key->code;
	if (key->target == SHIFTED) typedOn->typed |= 1ull << PLUG_KEY_SHIFT;
}

void typingAdd(struct Plug* p) {
	typedOn = p;
	oskForEachDown(press);
}
