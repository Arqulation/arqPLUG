/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "xavix.h"
#include "../plug.h"

#include <stdlib.h>
#include <string.h>

// docs/notes/xavix.md has what each register does and where each choice below comes from.

enum { FLAG_C = 1, FLAG_Z = 2, FLAG_I = 4, FLAG_D = 8, FLAG_B = 16, FLAG_U = 32, FLAG_V = 64, FLAG_N = 128 };

// The CPU's clock: the NTSC colour crystal's 21.477272 MHz (twice that on the 2x boards); the mixer
// runs at that over 128 whatever the CPU's clock, and the sound is given at a quarter of the mixer's
#define XAV_CLOCK 21477272.0
enum { MIX_DIVIDER = 128, OUT_DIVIDER = 4 };

// The boards, by MAME's machine configuration names: what each name says about the board
static const char* const boardNames[] = {
	"xavix", "xavix_1mb", "xavix_2mb", "xavix_4mb", "xavixp", "xavixp_1mb", "xavixp_2mb", "xavixp_4mb",
	"xavix_nv", "xavix_1mb_nv", "xavix_2mb_nv", "xavix_4mb_nv", "xavixp_1mb_nv", "xavixp_2mb_nv", "xavixp_4mb_nv",
	"xavix_guru", "xavix_madfb", "xavix_mtrk", "xavix_mtrkp", "xavix_tom_tvho", "xavix_43mhz",
	"xavix_i2c_24c02_4mb", "xavix_i2c_24c02_2mb", "xavix_i2c_24c02_43mhz", "xavix_i2c_24lc02_mj",
	"xavix_i2c_24lc04_1mb", "xavix_i2c_24lc04_2mb", "xavix_i2c_24lc04_4mb", "xavix_i2c_24lc04_tam",
	"xavix_i2c_24c08_4mb", "xavix_i2c_24c16_4mb", "xavix_i2c_taiko", "xavix_i2c_jpopira",
	"xavix_cart_ekara", "xavix_cart_popira", "xavix_cart_popira2", "xavix_cart_popirak", "xavix_cart_ddrfammt",
	"xavix_cart_daig", "xavix_cart_evio", "xavix_cart_gcslottv", "xavix_cart_hikara", "xavix_cart_isinger",
	"duelmast", "xavix2000_4mb", "xavix2000_4mb_nv", "xavix2000_i2c_24c02", "xavix2000_i2c_24c04",
	"xavix2000_i2c_24c04_2mb", "xavix2000_i2c_24c04_4mb", "xavix2000_i2c_24c08", "xavix2000_i2c_24c08_4mb",
	"xavix2000_nv_sdb",
	"superxavix_doradraw", "superxavix_i2c_24c02", "superxavix_i2c_24c02_4mb", "superxavix_i2c_24c04",
	"superxavix_i2c_24c04_4mb", "superxavix_i2c_24c08", "superxavix_i2c_24c16", "superxavix_i2c_jmat",
	"superxavix_i2c_jmat_24c64", "superxavix_i2c_mrangbat", "superxavix_i2c_ndpmj", "superxavix_piano_pc",
	"superxavix_super_tv_pc", "xavix2002", "xavix2002_4mb",
};

static void board(struct Xavix* m, uint32_t machine) {
	m->width = XAV_WIDTH;
	m->sdaBit = 3;
	m->sclBit = 4;
	for (size_t n = 0; n < sizeof boardNames / sizeof *boardNames; n++) {
		const char* const name = boardNames[n];
		if (plugNameCrc(name, strlen(name)) != machine) {
			continue;
		}
		m->pal = !strncmp(name, "xavixp", 6);
		m->generation = !strncmp(name, "superxavix", 10) || !strncmp(name, "xavix2002", 9) ? 2
		              : !strncmp(name, "xavix2000", 9) || !strcmp(name, "duelmast")      ? 1
		                                                                                  : 0;
		// Battery-kept RAM: the _nv boards and these cartridge consoles
		static const char* const kept[] = { "xavix_i2c_jpopira", "xavix_cart_evio", "xavix_cart_daig", "xavix_cart_gcslottv",
			"xavix_cart_popira", "xavix_cart_popira2", "xavix_cart_popirak" };
		m->nvram = strstr(name, "_nv") != NULL;
		for (size_t k = 0; k < sizeof kept / sizeof *kept; k++) {
			m->nvram |= !strcmp(name, kept[k]);
		}
		m->nvramZero = !strcmp(name, "xavix_i2c_jpopira");
		m->doubleClock = strstr(name, "43mhz") != NULL || !strcmp(name, "xavix_cart_popira2") || m->generation == 2;
		m->eeprom = !strcmp(name, "duelmast") ? 512
		          : strstr(name, "24c02") || strstr(name, "24lc02") || strstr(name, "taiko") || strstr(name, "jpopira") ? 256
		          : !strcmp(name, "superxavix_i2c_mrangbat") ? 256
		          : strstr(name, "24lc04") || strstr(name, "24c04") ? 512
		          : strstr(name, "24c08") ? 1024
		          : strstr(name, "24c16") ? 2048
		                                  : 0;
		if (!strcmp(name, "xavix_cart_evio") || !strcmp(name, "xavix_cart_gcslottv")) {
			m->cartPort = true;
		}
		if (!strcmp(name, "xavix_cart_evio")) {
			m->sdaBit = 4;
			m->sclBit = 5;
		}
		if (!strcmp(name, "xavix_cart_popira2")) {
			m->cartPort = true;
		}
		if (strstr(name, "_mj")) {
			m->sdaBit = 1;
			m->sclBit = 0;
			m->openDrain = true;
		} else if (strstr(name, "_tam")) {
			m->sclBit = 2;
		}
		// The two-chip cartridges' and the boxing cartridges' EEPROM is on extra port 1
		if (!strcmp(name, "superxavix_i2c_jmat")) {
			m->extraEeprom = 1;
			m->eeprom = 1024;
		} else if (!strcmp(name, "superxavix_i2c_jmat_24c64")) {   // a clock chip beside the EEPROM
			m->clockChip = true;
			m->extraEeprom = 2;
			m->eeprom = 0;
		} else if (!strcmp(name, "superxavix_i2c_ndpmj")) {   // a 24C16 on port 1, a clock chip on extra port 1
			m->eeprom = 2048;
			m->clockChip = true;
			m->fourKeys = true;
		}
		m->width = m->generation == 2 ? 512 : XAV_WIDTH;
		// External RAM: the PC-style boards' 512 KB at 6 MB, with the movable ROM window; the drawing
		// board's two 1 MB banks at 4 and 6 MB
		if (!strcmp(name, "superxavix_super_tv_pc")) {
			m->extRamSize = 0x80000;
			m->ramWindow[0].at = 0x600000;
			m->ramWindow[0].length = 0x80000;
			m->romWindow = true;
		} else if (!strcmp(name, "superxavix_doradraw")) {
			m->extRamSize = 0x200000 + XAV_FLASH;
			m->drawing = true;
			m->ramWindow[0].at = 0x400000;
			m->ramWindow[0].length = 0x100000;
			m->ramWindow[1].at = 0x600000;
			m->ramWindow[1].length = 0x100000;
			m->ramWindow[1].offset = 0x100000;
		}
		// The mouse boards' axes read centred at rest; the others' unwired ones read 0xFF
		memset(m->mouseRest, 0xFF, sizeof m->mouseRest);
		if (!strcmp(name, "superxavix_super_tv_pc") || !strcmp(name, "superxavix_piano_pc")) {
			m->mouseRest[0] = m->mouseRest[1] = 0x80;
		} else if (!strcmp(name, "xavix_tom_tvho")) {
			memset(m->mouseRest, 0x80, sizeof m->mouseRest);
		} else if (strstr(name, "_tam")) {
			memset(m->mouseRest, 0x7F, sizeof m->mouseRest);
		}
		// SuperXaviX drives port 1's EEPROM lines open-drain
		if (m->generation == 2) {
			m->openDrain = true;
		}
		return;
	}
}

// The external bus: the ROM, mirrored through the 8 MB window; with a cartridge in, the cartridge below
// 6 MB and the console's ROM above it, at the same offsets
static inline uint8_t* extRamAt(const struct Xavix* m, uint32_t a) {
	for (unsigned k = 0; k < 2; k++) {
		if (a - m->ramWindow[k].at < m->ramWindow[k].length) {
			return m->extRam + m->ramWindow[k].offset + (a - m->ramWindow[k].at);
		}
	}
	return NULL;
}


// A keyboard on the external bus at 0xE00000, a key a bit. The address's low lines pick from eight rows, or on the mail
// console port 0's and port 1's first from nine. A number is a typed key's bit and one more, or from 128 a button's
enum { KEYS_BANK = 0xE0 };
#define BUTTON_KEY(n) (128 + (n))
static const uint8_t keyRows[8][8] = {
#define K(name) (PLUG_KEY_##name + 1)
#define D(n) (PLUG_KEY_0 + (n) + 1)
#define L(c) ((c) - 'A' + 1)
	{ D(6), D(5), D(4), D(3), D(2), D(1), K(HOME), D(7) },
	{ BUTTON_KEY(6), BUTTON_KEY(7), BUTTON_KEY(8), BUTTON_KEY(9), BUTTON_KEY(0), BUTTON_KEY(1), BUTTON_KEY(2), BUTTON_KEY(3) },
	{ K(SMALL), K(MODE), K(ERASE), K(CARET), K(MINUS), D(0), D(9), D(8) },
	{ L('I'), L('U'), L('Y'), L('T'), L('R'), L('E'), L('W'), L('Q') },
	{ K(BRACKET), K(AT), L('P'), L('O'), L('F'), L('D'), L('S'), L('A') },
	{ 0, K(COLON), K(SEMICOLON), L('L'), L('K'), L('J'), L('H'), L('G') },
	{ L('M'), L('N'), L('B'), L('V'), L('C'), L('X'), L('Z'), 0 },
	{ K(ENTER), K(SHIFT), K(RO), K(SLASH), K(PERIOD), K(COMMA), K(SPACE), 0 },
};
static const uint8_t mailRows[9][8] = {
	{ D(1), D(2), D(3), D(4), BUTTON_KEY(0), BUTTON_KEY(2), BUTTON_KEY(1), BUTTON_KEY(3) },
	{ D(5), D(6), D(7), D(8), D(9), D(0), K(MINUS), K(CARET) },
	{ L('Q'), L('W'), L('E'), L('R'), L('T'), L('Y'), L('U'), L('I') },
	{ BUTTON_KEY(4), BUTTON_KEY(5), K(ERASE), L('O'), L('P'), K(AT), K(ENTER), 0 },
	{ L('A'), L('S'), L('D'), L('F'), L('G'), L('H'), L('J'), L('K') },
	{ L('L'), K(SEMICOLON), K(COLON), K(COMMA), K(PERIOD), K(SLASH), BUTTON_KEY(8), K(SHIFT) },
	{ 0, L('Z'), L('X'), L('C'), L('V'), L('B'), L('N'), L('M') },
	{ K(HOME), BUTTON_KEY(11), 0, 0, 0, K(SPACE), 0, 0 },
	{ 0, 0, BUTTON_KEY(7), BUTTON_KEY(9), BUTTON_KEY(6), 0, 0, 0 },
#undef K
#undef D
#undef L
};

static uint8_t keyboardRead(const struct Xavix* m, uint32_t a) {
	bool const mail = m->keyboard == 2;
	unsigned const rows = mail ? (unsigned) (m->s.portData[0] & m->s.portDir[0]) | (m->s.portData[1] & m->s.portDir[1] & 1u) << 8 : a & 255;
	uint8_t v = 0;
	for (unsigned row = 0; row < 9; row++) {
		for (unsigned i = 0; i < 8 && (rows >> row & 1); i++) {
			unsigned const key = mail ? mailRows[row][i] : keyRows[row][i];
			bool const down = key >= 128 ? m->buttons >> (key - 128) & 1 : key && (m->typed >> (key - 1) & 1);
			v |= (uint8_t) (down << i);
		}
	}
	return v;
}

static inline uint8_t extRead(const struct Xavix* m, uint32_t a) {
	if (m->extRam) {
		const uint8_t* const r = extRamAt(m, a);
		if (r) {
			return *r;
		}
		if (m->romWindow && m->s.romBank && a >= 0x500000 && a < 0x600000) {
			a += 0x200000;
		}
	}
	if (m->cart && a < 0x600000) {
		return m->cart[a & m->cartMask];
	}
	return m->rom[a & m->romMask];
}

// Only the external RAM takes writes on the external bus
static inline void extWrite(struct Xavix* m, uint32_t a, uint8_t v) {
	if (m->extRam) {
		uint8_t* const r = extRamAt(m, a);
		if (r) {
			*r = v;
		}
	}
}

// The whole 16 MB: banks from 0x80 are the same bus without the chip's own registers over it. The drawing board
// has its flash at 12 MB
static inline uint8_t busRead(const struct Xavix* m, uint32_t a) {
	if (m->flash && (a & 0xE00000) == 0xC00000) {
		return m->flash[a & (XAV_FLASH - 1)];
	}
	return extRead(m, a & 0x7FFFFF);
}

static uint8_t lowRead(struct Xavix* m, uint16_t a);
static void lowWrite(struct Xavix* m, uint16_t a, uint8_t v);

// The three ways the CPU reaches memory: fetches through the code bank, zero page and the stack on
// the low bus, and data through the data bank
static inline uint8_t fetch(struct Xavix* m, uint16_t a) {
	uint8_t const b = m->s.cpu.codeBank;
	if (b < 0x80 && a < 0x8000) {
		return lowRead(m, a);
	}
	return busRead(m, (uint32_t) b << 16 | a);
}

static inline uint8_t bankRead(struct Xavix* m, uint8_t b, uint16_t a) {
	if (b < 0x80 && a < 0x8000) {
		return lowRead(m, a);
	}
	if (m->flash && b >= 0xC0 && b < 0xE0) {
		return busRead(m, (uint32_t) b << 16 | a);
	}
	if (m->keyboard && b == KEYS_BANK && a < 256) {
		return keyboardRead(m, a);
	}
	uint32_t const at = ((uint32_t) b << 16 | a) & 0x7FFFFF;
	// A cartridge's EEPROM answers at the top of the cartridge's space while 0x7901 bit 3 is set
	if (m->cartEeprom && at == 0x5FFFFF && (m->s.busControl[1] & 8)) {
		return m->s.cartEeprom.out ? 0xFF : 0x00;
	}
	return extRead(m, at);
}

static inline void bankWrite(struct Xavix* m, uint8_t b, uint16_t a, uint8_t v) {
	if (b < 0x80 && a < 0x8000) {
		lowWrite(m, a, v);
		return;
	}
	// The cartridge sees writes: its EEPROM's lines at 0x3FFFFF (bit 0 SDA, bit 1 SCL) while its bus-control
	// bit is set
	uint32_t const at = ((uint32_t) b << 16 | a) & 0x7FFFFF;
	extWrite(m, at, v);
	uint16_t const control = (uint16_t) (m->s.busControl[0] | m->s.busControl[1] << 8);
	if (m->cartEeprom && at == 0x3FFFFF && (control & m->cartWriteBit)) {
		i2cMemLines(&m->s.cartEeprom, v >> 1 & 1, v & 1);
	}
}

static inline uint8_t dataRead(struct Xavix* m, uint16_t a) {
	return bankRead(m, m->s.cpu.dataBank, a);
}

static inline void dataWrite(struct Xavix* m, uint16_t a, uint8_t v) {
	bankWrite(m, m->s.cpu.dataBank, a, v);
}

// What video, sound and DMA read: the CPU's data rules with the bank given, the low bus limited to
// RAM and the video memories
uint8_t xavVideoRead(const struct Xavix* m, uint32_t address) {
	uint32_t const b = address >> 16 & 0xFF;
	uint16_t const a = (uint16_t) address;
	if (b >= 0x80 || a >= 0x8000) {
		return busRead(m, address & 0xFFFFFF);
	}
	const struct XavState* const s = &m->s;
	if (a < 0x4000) {
		return s->ram[a];
	}
	if (a < 0x5000) {
		unsigned const o = a & 0xFFF, lo = o & 15, hi = o >> 4 & 15;
		switch (o >> 8) {
		case 0: return (uint8_t) (lo << 4 | hi);
		case 1: return (uint8_t) ((lo ^ 15) << 4 | (o >> 4 & 15));
		case 2: return (uint8_t) (lo << 4 | (hi ^ 15));
		case 3: return (uint8_t) ((lo ^ 15) << 4 | (hi ^ 15));
		default: return s->text[(o >> 10) - 1];
		}
	}
	if (a >= 0x6000 && a < 0x6800) {
		return s->sprites[a & 0x7FF];
	}
	if (a >= 0x6800 && a < 0x6A00) {
		return s->palette[a & 0x1FF];
	}
	if (a >= 0x6A00 && a < 0x6A20) {
		return s->segments[a & 0x1F];
	}
	return 0;
}

static void updateIrq(struct Xavix* m) {
	struct XavState* const s = &m->s;
	uint8_t const pending = s->sound[0xE] >> 4 & s->sound[0xE] & 15;
	s->irqSources = (uint8_t) ((s->irqSources & 0x74) | (pending ? 0x80 : 0) |
	                           (s->eventStatus & s->eventEnable & 15 ? 0x08 : 0));
}

// ---- Sound ----

static uint8_t voiceReg(const struct Xavix* m, unsigned v, unsigned r) {
	return m->s.ram[(unsigned) (m->s.sound[7] & 0x3F) << 8 | v << 4 | r];
}

static uint8_t envelopeRead(struct Xavix* m, struct XavVoice* vo, unsigned side) {
	return xavVideoRead(m, (uint32_t) vo->envBank << 16 | vo->envAddr[side]);
}

static void voiceParams(struct Xavix* m, unsigned v, bool start) {
	struct XavVoice* const vo = &m->s.voice[v];
	uint16_t const control = (uint16_t) (voiceReg(m, v, 0) | voiceReg(m, v, 1) << 8);
	vo->mode = control & 3;
	vo->target = control >> 2;
	vo->bank = voiceReg(m, v, 6);
	vo->loop = (uint16_t) (voiceReg(m, v, 4) | voiceReg(m, v, 5) << 8);
	uint8_t const env = voiceReg(m, v, 8);
	vo->gain = env & 15;
	vo->envMode = env >> 4 & 3;
	vo->envBank = voiceReg(m, v, 0xE);
	for (unsigned side = 0; side < 2; side++) {
		uint16_t const at = (uint16_t) (voiceReg(m, v, 0xA + 2 * side) | voiceReg(m, v, 0xB + 2 * side) << 8);
		vo->envAddr[side] = at;
		if (start) {
			vo->level[side] = vo->envMode == 1 || vo->envMode == 2 ? envelopeRead(m, vo, side) : (uint8_t) at;
		}
	}
	if (start) {
		uint16_t const begin = (uint16_t) (voiceReg(m, v, 2) | voiceReg(m, v, 3) << 8);
		vo->pos = (uint32_t) begin << 14;
		vo->rate = vo->target;
		vo->lfsr = begin ? begin : 0xACE1;
		vo->on = true;
	}
}

static void envelopeStep(struct Xavix* m, unsigned v) {
	struct XavVoice* const vo = &m->s.voice[v];
	unsigned const base = (unsigned) (m->s.sound[7] & 0x3F) << 8 | v << 4;
	for (unsigned side = 0; side < 2; side++) {
		uint8_t* const reg = &m->s.ram[(base | (0xA + 2 * side)) & 0x3FFF];
		switch (vo->envMode) {
		case 0: vo->level[side] = *reg; break;
		case 1:
			vo->level[side] = envelopeRead(m, vo, side);
			*reg = (uint8_t) vo->envAddr[side];
			vo->envAddr[side] = (uint16_t) ((vo->envAddr[side] & ~15u) | ((vo->envAddr[side] + 1) & 15));
			break;
		case 2:
			vo->level[side] = envelopeRead(m, vo, side);
			*reg = (uint8_t) vo->envAddr[side];
			vo->envAddr[side]++;
			break;
		default: {
			uint8_t const l = vo->level[side];
			unsigned const down = (l >> 4) + ((l & 15) != 0);
			vo->level[side] = (uint8_t) (l > down ? l - down : 0);
			break;
		}
		}
	}
	if (!vo->level[0] && !vo->level[1]) {
		vo->on = false;
	}
}

static const uint8_t scanOrder[2][16] = {
	{ 0x0, 0xA, 0x7, 0xD, 0xC, 0x6, 0xB, 0x1, 0x4, 0xE, 0x3, 0x9, 0x8, 0x2, 0xF, 0x5 },
	{ 0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE, 0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF },
};
static const uint8_t ampTable[8] = { 2, 4, 8, 12, 16, 20, 20, 20 };

// One mixer tick: every voice a sample, and the tempo timers a step
static void mixTick(struct Xavix* m, int32_t out[2]) {
	struct XavState* const s = &m->s;
	for (unsigned t = 0; t < 4; t++) {
		uint8_t const tempo = s->sound[0xA + t];
		if (!tempo) {
			continue;
		}
		uint32_t const period = ((uint32_t) (s->sound[8] + 1) * 1024 + tempo / 2) / tempo;
		if (++s->tempoCount[t] % (period ? period : 1)) {
			continue;
		}
		if (s->sound[0xE] & 1 << t) {
			s->sound[0xE] |= (uint8_t) (0x10 << t);
			updateIrq(m);
		}
		if (s->tempoCount[t] >= 16 * period) {
			s->tempoCount[t] = 0;
			for (unsigned v = t; v < 16; v += 4) {
				if (s->voice[v].on) {
					envelopeStep(m, v);
				}
			}
		}
	}
	unsigned const capacity = s->sound[9] & 0x20 ? 4 : s->sound[9] & 0x10 ? 8 : 16;
	int32_t sum[2] = { 0, 0 };
	for (unsigned n = 0; n < capacity; n++) {
		unsigned const v = scanOrder[s->sound[0xF] >> 7][n];
		struct XavVoice* const vo = &s->voice[v];
		if (!vo->on) {
			continue;
		}
		int sample = 0;
		if (vo->mode == 1) {
			unsigned const bit = (vo->lfsr ^ vo->lfsr >> 2 ^ vo->lfsr >> 3 ^ vo->lfsr >> 5) & 1;
			vo->lfsr = (uint16_t) (vo->lfsr >> 1 | bit << 15);
			sample = (int8_t) (vo->lfsr >> 8);
		} else if (vo->mode >= 2) {
			uint8_t const b = xavVideoRead(m, ((uint32_t) vo->bank << 16 | (vo->pos >> 14 & 0xFFFF)));
			if (b == 0x80) {
				if (vo->mode == 3) {
					vo->on = false;
					continue;
				}
				vo->pos = (uint32_t) (uint16_t) (vo->loop - 1) << 14;
			} else {
				sample = (int8_t) b;
			}
			vo->pos += vo->rate;
		}
		if (vo->rate != vo->target) {
			vo->rate += vo->rate < vo->target ? 1 : -1;
		}
		for (unsigned side = 0; side < 2; side++) {
			sum[side] += sample * vo->gain * s->sound[6] / 255 * vo->level[side] / 255;
		}
	}
	unsigned const amp = ampTable[s->sound[9] & 7];
	for (unsigned side = 0; side < 2; side++) {
		out[side] += sum[side] * (int32_t) (amp * capacity * 3) / 128;
	}
}

static void soundUntil(struct Xavix* m, uint32_t cycles) {
	struct XavState* const s = &m->s;
	unsigned const divider = MIX_DIVIDER * (m->doubleClock ? 2 : 1);
	s->soundCarry += cycles;
	while (s->soundCarry >= divider * OUT_DIVIDER) {
		s->soundCarry -= divider * OUT_DIVIDER;
		int32_t out[2] = { 0, 0 };
		for (unsigned n = 0; n < OUT_DIVIDER; n++) {
			mixTick(m, out);
		}
		if (m->soundFrames < m->soundMax) {
			for (unsigned side = 0; side < 2; side++) {
				int32_t v = out[side] / OUT_DIVIDER;
				if (s->sound[9] & 0x80) {
					v = (out[0] + out[1]) / (2 * OUT_DIVIDER);
				}
				m->sound[2 * m->soundFrames + side] = (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
			}
			m->soundFrames++;
		}
	}
}

static void soundWrite(struct Xavix* m, unsigned r, uint8_t v) {
	struct XavState* const s = &m->s;
	if (r < 2) {
		uint8_t const was = s->sound[r];
		s->sound[r] = v;
		for (unsigned b = 0; b < 8; b++) {
			unsigned const n = r * 8 + b;
			if ((v & ~was) >> b & 1) {
				voiceParams(m, n, true);
			} else if ((was & ~v) >> b & 1) {
				s->voice[n].on = false;
			}
		}
		return;
	}
	if (r < 4) {
		for (unsigned b = 0; b < 8; b++) {
			if (v >> b & 1) {
				voiceParams(m, (r - 2) * 8 + b, false);
			}
		}
		return;
	}
	if (r == 0xE) {
		uint8_t const changed = (s->sound[0xE] ^ v) & 15;
		for (unsigned t = 0; t < 4; t++) {
			if (changed >> t & 1) {
				s->tempoCount[t] = 0;
			}
		}
		s->sound[0xE] = (uint8_t) ((s->sound[0xE] & 0xF0 & ~(v & 0xF0)) | (v & 15));
		updateIrq(m);
		return;
	}
	if (r >= 4 && r != 5) {
		s->sound[r] = v;
	}
}

// ---- The I/O ports, with the EEPROM on port 1 and the buttons on the pins ----

// Whose motion controllers the console's receiver hears
enum { RADIO_RACKET = 1, RADIO_BAT, RADIO_GOLF, RADIO_ROD, RADIO_ROBOT, RADIO_BATON, RADIO_PAD };
enum { ROBOTS = 11 };   // the toy robots one console knows by number

// The console's buttons, a bit of their register at a time, in the order they come: enter and back (A, B), then
// down, up, left and right
static bool consoleKey(const struct Xavix* m) {
	static const uint16_t keys[6] = { 0x10, 0x20, 0x02, 0x01, 0x04, 0x08 };
	// The fishing rod has the same six, and a press on both would count twice
	return m->s.matBit < 6 && m->radio != RADIO_ROD && (m->buttons & keys[m->s.matBit]);
}

// What the board puts on a port's pins: the set's resting levels, with each held button's bit flipped
// The camera and motion boards' sensor lines, which MAME reads as noise: a hash of the clock, mixed well
// enough that a program waiting for several highs in a row sees them, and a run repeats
static uint8_t sensorNoise(const struct Xavix* m) {
	uint64_t h = m->s.clock;
	h ^= h >> 33;
	h *= 0xFF51AFD7ED558CCDull;
	h ^= h >> 33;
	h *= 0xC4CEB9FE1A85EC53ull;
	h ^= h >> 33;
	return (uint8_t) h;
}

// ---- The console's motion controllers, heard by a receiver on port 1 bit 0 ----

// Each swing or throw is a short serial frame, sent again on every picture while it lasts. The line rests high; its
// fall raises event 0, and the program then times the bits itself. X and Y are the usual swings and L and R the hard
// ones; which each is comes from radioFrame.

// The pictures the club takes past the sensor on each swing: usual, soft, hard and a left-hander's
static const uint8_t golfSwing[4] = { 6, 12, 4, 6 };

// The cycles a bit lasts: what each program waits between two looks at the line, its interrupt's own time included
static uint32_t radioBit(const struct Xavix* m) {
	return m->radio == RADIO_ROBOT ? 5180 : m->radio == RADIO_BATON ? 6400 : m->radio == RADIO_PAD ? 2940 : m->radio == RADIO_RACKET ? (m->rackets ? 4600 : 7434) : m->radio == RADIO_BAT ? 5650 : 8455;
}

// Put bits at the end of the line's, first bit first
static void radioPut(struct Xavix* m, uint32_t bits, unsigned count) {
	m->s.radioBits |= (uint64_t) bits << m->s.radioLeft;
	m->s.radioLeft = (uint8_t) (m->s.radioLeft + count);
}

// The golf sensor's frame: where the club head is, six bits each way. Two groups of ten bits, each starting low; a
// one is a low line. Each group's middle has a third bit that is one when the two before it are both zero, and its
// parity is odd without those.
static void golfFrame(struct Xavix* m, unsigned a, unsigned b) {
#define A(n) (a >> (n) & 1)
#define B(n) (b >> (n) & 1)
	unsigned const odd1 = 1 ^ A(1) ^ B(1) ^ A(4) ^ B(4) ^ A(0) ^ B(0) ^ A(3) ^ B(3);
	unsigned const odd2 = 1 ^ A(2) ^ B(2) ^ A(5) ^ B(5);
	uint32_t const first = 1 | A(1) << 1 | B(1) << 2 | A(4) << 3 | B(4) << 4 | !(A(4) | B(4)) << 5 | A(0) << 6 | B(0) << 7 |
	                       A(3) << 8 | B(3) << 9 | !(A(3) | B(3)) << 10 | odd1 << 11;
	uint32_t const second = 1 | A(2) << 1 | B(2) << 2 | A(5) << 3 | B(5) << 4 | !(A(5) | B(5)) << 5 | odd2 << 6;
#undef A
#undef B
	radioPut(m, ~first & 0xFFF, 12);
	radioPut(m, 1, 1);
	radioPut(m, ~second & 0x3FF, 10);
	radioPut(m, 3, 2);
}

// A racket's code as it goes out: a low start bit, six bits highest first, a high stop bit
static uint32_t racketBits(unsigned code) {
	uint32_t bits = 1u << 7;
	for (unsigned n = 0; n < 6; n++) {
		bits |= (uint32_t) (code >> (5 - n) & 1) << (n + 1);
	}
	return bits;
}

// Each player's: a forehand and a backhand, the button, which tosses the ball, and both swings harder, with R held
static const uint8_t racketCodes[2][5] = { { 0x25, 0x1B, 0x34, 0x16, 0x0A }, { 0x22, 0x18, 0x32, 0x15, 0x09 } };

// What this picture's part of a swing sends
static void radioFrame(struct Xavix* m) {
	struct XavState* const s = &m->s;
	if (m->radio == RADIO_RACKET) {
		radioPut(m, racketBits(racketCodes[0][s->swing]), 8);
	} else if (m->radio == RADIO_BAT) {
		if (s->swing >= 2) {
			radioPut(m, (s->swing == 2 ? 0x51u : 0x4Au) << 2 | 2, 9);   // the ball: its two pitches
		} else {
			// The bat: its speed and the same upside down, with three bits of each changed over
			unsigned const speed = s->swing ? 1 : 3, other = speed ^ 0x7F;
			radioPut(m, ((other & 0x47) | (speed & 7) << 3) << 2 | ((speed & 0x78) | (other >> 3 & 7)) << 9, 16);
		}
	} else {
		unsigned const all = golfSwing[s->swing & 3], at = all - s->swingLeft;
		unsigned const way = 4 + at * 56 / (all - 1);
		golfFrame(m, 32, s->swing == 3 ? way : 64 - way);
	}
	radioPut(m, 1, 1);
}

// ---- The baton ----

// Each move sends a number and then its complement, five bits each and lowest first. A bit is how long it is from one
// fall of the line to the next: short for a one. The first gap is longer
static void batonTalk(struct Xavix* m) {
	static const struct { uint16_t key; uint8_t code; } moves[] = {
		{ 0x10, 1 }, { 0x20, 13 }, { 0x01, 1 }, { 0x02, 7 }, { 0x04, 11 }, { 0x08, 3 }, { 0x40, 5 }, { 0x80, 9 },
	};
	unsigned code = 0;
	for (unsigned i = 0; i < sizeof moves / sizeof *moves && !code; i++) {
		code = m->buttons & moves[i].key ? moves[i].code : 0;
	}
	if (!code || m->s.radioLeft) {
		return;
	}
	radioPut(m, 1, 1);
	unsigned const bits = code | (~code & 31) << 5;
	for (unsigned i = 0; i < 10; i++) {
		unsigned const gap = (bits >> i & 1 ? 2 : 4) + (i ? 0 : 2);
		radioPut(m, (1u << gap) - 2, gap);
	}
	radioPut(m, 2, 2);
}

// A pad that sends six buttons: a long low start, a high, then twelve bits of three parts each, a one being a low line.
// Two of them only keep the line changing and the last four are parities of some of the rest
static void padTalk(struct Xavix* m) {
	// The program's bits 0, 1, 4, 5, 6 and 7: a movement of the arm, cancel, the button, and three more movements, of which
	// the second is a slash and the third steps through the menus for as long as it's held
	static const uint16_t keys[6] = { PLUG_Y, PLUG_X, PLUG_A, PLUG_LEFT, PLUG_B, PLUG_RIGHT };
	static const uint8_t at[6] = { 5, 7, 0, 1, 3, 4 };
	bool b[12] = { false };
	bool any = false;
	for (unsigned i = 0; i < 6; i++) {
		b[at[i]] = m->buttons & keys[i];
		any |= b[at[i]];
	}
	if (m->s.radioLeft || (!any && !m->s.swing)) {
		return;
	}
	m->s.swing = any ? 4 : m->s.swing - 1;   // and a few times more when all are let go
	b[2] = !(b[0] && b[1]);
	b[6] = !(b[4] && b[5]);
	b[8] = !(b[0] ^ b[3] ^ b[7]);
	b[9] = b[5] ^ b[4] ^ b[0];
	b[10] = !(b[7] ^ b[5] ^ b[3] ^ b[1]);
	b[11] = b[7] ^ b[5] ^ b[4] ^ b[1];
	radioPut(m, 1, 1);
	radioPut(m, 7u << 7, 10);
	for (unsigned i = 0; i < 12; i++) {
		radioPut(m, b[i] ? 0 : 7, 3);
	}
	radioPut(m, 1, 1);
}

// The swords send the rackets' codes for as long as a button is down: A is a full swing and X a lighter one. With the
// trigger on the hilt they send the other family, which steps through the menus: B is the trigger and hardly a swing, L a
// lighter and Y a full one. (The codes at 0x08 and 0x3D only ask for a test, both together as the program starts.)
static void swordTalk(struct Xavix* m) {
	static const struct { uint16_t key; uint8_t code[2]; } moves[] = {
		{ 0x10, { 0x16, 0x15 } }, { 0x20, { 0x34, 0x32 } }, { 0x40, { 0x25, 0x22 } }, { 0x80, { 0x0A, 0x09 } },
		{ 0x100, { 0x1B, 0x18 } }, { 0x200, { 0x34, 0x32 } },
	};
	if (m->s.radioLeft) {
		return;
	}
	for (unsigned player = 0; player < 2; player++) {
		uint16_t const held = player ? m->buttons2 : m->buttons;
		for (unsigned i = 0; i < sizeof moves / sizeof *moves; i++) {
			if (held & moves[i].key) {
				radioPut(m, 1, 1);
				radioPut(m, racketBits(moves[i].code[player]), 8);
				radioPut(m, 1, 1);
				break;
			}
		}
	}
}

// ---- The baseball bat ----

// Two axes of tilt on channels 0 and 1, signed, and a sensor in the handle that pulses while it is swung: the program
// counts the pulses in a frame for how hard. The d-pad or the stick tilts it, X is a swing and Y a soft one
static uint8_t batTilt(const struct Xavix* m, unsigned axis) {
	int v = m->stick[axis] / 258;
	if (m->buttons & (axis ? 0x02 : 0x08)) {
		v = 127;
	} else if (m->buttons & (axis ? 0x01 : 0x04)) {
		v = -127;
	}
	return (uint8_t) v;
}

static bool batPulse(const struct Xavix* m, unsigned line) {
	return ((m->buttons & 0x40) && line % 24 == 0) || ((m->buttons & 0x80) && line % 64 == 0);
}

// ---- The light gun ----

// A light sensor: on each line the beam passes it, the chip keeps the beam's place and raises an event. The program
// takes the middle of them all. The stick is where it points.
// Lines either way, and the counts at the picture's left edge and the first line: one program's own calibration takes a
// shot at the middle of the picture, and these give what it has before anyone calibrates it
enum { GUN_SPOT = 6, GUN_LEFT = 17, GUN_TOP = 20, GUN_TOP_HUNT = 28 };   // (the hunting units' by shooting at a target)

static bool gunSees(const int16_t stick[2], unsigned line) {
	unsigned const at = (unsigned) (XAV_FIRST_LINE + XAV_HEIGHT / 2 + stick[1] * (XAV_HEIGHT / 2 - 1) / 32768);
	return line + GUN_SPOT >= at && line <= at + GUN_SPOT;
}

// The second gun points away from the screen until someone holds it
static bool gunHeld(const struct Xavix* m) {
	return m->buttons2 || m->stick2[0] || m->stick2[1];
}

static uint8_t gunRead(const struct Xavix* m, const int16_t stick[2], unsigned n) {
	unsigned const x = (unsigned) (GUN_LEFT + 128 + stick[0] * 127 / 32768);
	unsigned const v = n < 2 ? x : m->s.line + m->gunTop;
	return (uint8_t) (n & 1 ? v >> 8 : v);
}

// ---- The fishing rod, by way of a radio chip in the cartridge ----

// The chip shares two lines with the program: data on port 0 bit 7, both ways, and a clock each: the program's is port
// 0 bit 5, the chip's port 1 bit 2. All rest high. The one that wants to speak pulls its clock low, the other answers
// by pulling both of its lines low, and both let go again. Then each change of the speaker's clock is a bit, highest
// first, which the listener's clock follows; two changes more end it. A first byte with bit 7 set has a length after
// it and that many bytes more. The program sends 81 01 and whether to shake the rod, and the rod's state comes back:
// 81 02, its buttons, and how it is held with how fast the reel turns.

enum { ROD_IDLE, ROD_ANSWER, ROD_HEAR, ROD_WAIT, ROD_ASK, ROD_ASKED, ROD_SPEAK };
enum { ROD_REPLY = 2048, ROD_PATIENCE = 200000 };   // cycles before a reply, and before a word cut short is given up

static uint8_t rodButtons(const struct Xavix* m) {
	static const uint16_t keys[8] = { 0, 0, 0x10, 0x20, 0x01, 0x04, 0x08, 0x02 };
	uint8_t v = 0;
	for (unsigned i = 0; i < 8; i++) {
		v |= (uint8_t) ((m->buttons & keys[i] ? 1u : 0u) << i);
	}
	return v;
}

// The rod moves two steps a picture while X or Y is held and comes back to level; the reel takes a moment to spin up
static void rodMove(struct Xavix* m) {
	struct XavState* const s = &m->s;
	int const tilt = m->buttons & 0x40 ? 15 : m->buttons & 0x80 ? 0 : 8;
	int const reel = m->buttons & 0x200 ? -7 : m->buttons & 0x100 ? 7 : 0;   // R winds the line in
	int const by = tilt - s->rodTilt;
	s->rodTilt = (uint8_t) (s->rodTilt + (by > 2 ? 2 : by < -2 ? -2 : by));
	s->rodReel = (int8_t) (s->rodReel + (reel > s->rodReel) - (reel < s->rodReel));
}

static void rodRun(struct Xavix* m, unsigned cycles) {
	struct XavState* const s = &m->s;
	bool const clock = !(s->portDir[0] & 0x20) || (s->portData[0] & 0x20);
	bool const driven = s->portDir[0] & 0x80, data = !driven || (s->portData[0] & 0x80);
	if (s->rodStep == ROD_IDLE && clock) {
		return;
	}
	s->radioClock += cycles;
	unsigned const was = s->rodStep;
	switch (s->rodStep) {
	case ROD_IDLE:
		s->rodLines = 0;
		s->rodStep = ROD_ANSWER;
		break;
	case ROD_ANSWER:
		if (clock) {
			s->rodLines = 3;
			s->rodCount = 0;
			s->radioBits = 0;
			s->rodStep = ROD_HEAR;
		}
		break;
	case ROD_HEAR:
		if (clock != (s->rodLines & 1)) {
			s->rodLines ^= 1;
			s->rodCount++;
			s->radioClock = 0;
			if (s->rodCount <= 16) {
				s->radioBits = s->radioBits << 1 | data;
			}
			unsigned const all = s->rodCount < 16 || !(s->radioBits & 0x8000) ? 16 : 16 + 8 * (s->radioBits & 31);
			if (s->rodCount >= all + 2) {
				s->rodStep = ROD_WAIT;
			}
		}
		break;
	case ROD_WAIT:
		if (!clock) {
			s->rodLines = 0;
			s->rodStep = ROD_ANSWER;
		} else if (s->radioClock >= ROD_REPLY && (s->eventEnable & 4)) {
			unsigned const reel = s->rodReel < 0 ? 8u - (unsigned) s->rodReel : (unsigned) s->rodReel;
			s->radioBits = 0x81020000u | (uint32_t) rodButtons(m) << 8 | (uint32_t) s->rodTilt << 4 | (reel & 15);
			s->rodLines = 2;
			s->rodStep = ROD_ASK;
			s->eventStatus |= 4;
			updateIrq(m);
		}
		break;
	case ROD_ASK:
		if (!clock && !data) {
			s->rodLines = 3;
			s->rodStep = ROD_ASKED;
		}
		break;
	case ROD_ASKED:
		if (clock && !driven) {
			s->rodCount = 0;
			s->rodStep = ROD_SPEAK;
		}
		break;
	default:
		if (clock == (s->rodLines & 1)) {
			s->radioClock = 0;
			if (s->rodCount == 34) {
				s->rodLines = 3;
				s->rodStep = ROD_IDLE;
				break;
			}
			bool const bit = s->rodCount >= 32 || (s->radioBits >> (31 - s->rodCount) & 1);
			s->rodLines = (uint8_t) ((s->rodLines & 1 ? 0 : 1) | (bit ? 2 : 0));
			s->rodCount++;
		}
		break;
	}
	if (s->rodStep != was) {
		s->radioClock = 0;
	} else if (s->radioClock > ROD_PATIENCE) {
		s->radioClock = 0;
		s->rodLines = 3;
		s->rodStep = ROD_IDLE;
	}
}

static void radioSwing(struct Xavix* m) {
	struct XavState* const s = &m->s;
	static const uint16_t keys[4] = { 0x40, 0x80, 0x100, 0x200 };
	bool const racket = m->radio == RADIO_RACKET;
	for (unsigned n = 0; n < (racket ? 3 : 4); n++) {
		uint8_t const hard = racket && n < 2 ? 3 : 0;
		if (!s->swingLeft && (m->buttons & ~s->swingKeys & keys[n])) {
			s->swing = (uint8_t) (n + (m->buttons & 0x200 ? hard : 0));
			s->swingLeft = m->radio == RADIO_GOLF ? golfSwing[n] : 8;
		}
		if (racket && !s->secondLeft && (m->buttons2 & ~s->secondKeys & keys[n])) {
			s->second = (uint8_t) (n + (m->buttons2 & 0x200 ? hard : 0)) & 15;
			s->secondLeft = 8;
		}
	}
	s->swingKeys = m->buttons;
	s->secondKeys = m->buttons2;
	if ((s->swingLeft || s->secondLeft) && !s->radioLeft) {
		s->radioBits = 0;
		s->radioClock = 0;
		if (s->swingLeft) {
			radioPut(m, 1, 1);
			radioFrame(m);
			s->swingLeft--;
		}
		if (s->secondLeft) {
			radioPut(m, 1, 1);
			radioPut(m, racketBits(racketCodes[1][s->second]), 8);
			s->secondLeft--;
		}
	}
}

// ---- The motion games' camera ----

// 32 by 32 dots, one after another through the converter, lit by a lamp the program switches (bit 5 of port 1,
// or of extra port 1). Each picture starts with a pause in which bit 1 is low, which raises I/O event 1, and bit 2, the
// dots' clock, stays high; what the lamp lights in it shows in the picture. Then bit 1 is high, and every line is 33 falls of bit 2, the first of them
// before the line's dots. The programs take one picture without the lamp and one with it, so only what throws the
// lamp's light back is left: the sticker on a sword, a glove or a ball.
//
// With one hand X, Y, L and R swing it across, down, back across and up. With two, Y and X swing the left and the right
// one inwards and L and R raise them. A button kept down after its swing holds the hand still, before its side or up, and
// the stick moves it from there; it also shows a single hand by itself.

enum { CAMERA_PAUSE = 16384, CAMERA_DOT = 96, CAMERA_HIGH = 68, CAMERA_ALL = CAMERA_PAUSE + 32 * 33 * CAMERA_DOT, CAMERA_SWING = 12 };

// The dot last clocked out, -1 for none
static int cameraDot(const struct Xavix* m) {
	int const at = (int) m->s.cameraClock - CAMERA_PAUSE, n = at / CAMERA_DOT, column = n % 33 - 1;
	return at < 0 || column < 0 ? -1 : n / 33 * 32 + column;
}

// Port 1's bits 1 and 2: every dot starts with the clock's fall
static uint8_t cameraLines(const struct Xavix* m) {
	int const at = (int) m->s.cameraClock - CAMERA_PAUSE;
	return at < 0 ? 4 : (uint8_t) (2 | (at % CAMERA_DOT >= CAMERA_HIGH ? 4 : 0));
}

// Start, carry on and end the hands' swings, once a picture
static void cameraHands(struct Xavix* m) {
	struct XavState* const s = &m->s;
	static const uint16_t keys[4] = { 0x40, 0x80, 0x100, 0x200 };
	static const uint8_t hand[4] = { 1, 0, 0, 1 };
	for (unsigned n = 0; n < 4; n++) {
		unsigned const h = m->hands == 2 ? hand[n] : 0;
		if (m->buttons & ~s->swingKeys & keys[n]) {
			s->handAt[h] = 1;
			s->handWay[h] = (uint8_t) n;
		}
	}
	s->swingKeys = (uint16_t) m->buttons;
	for (unsigned h = 0; h < 2; h++) {
		if (s->handAt[h] > CAMERA_SWING) {
			s->handAt[h] = m->buttons & keys[s->handWay[h]] ? CAMERA_SWING + 1 : 0;
		} else if (s->handAt[h]) {
			s->handAt[h]++;
		}
	}
}

// Whether a hand is before the camera, and where
static bool cameraHand(const struct Xavix* m, unsigned h, int* x, int* y) {
	const struct XavState* const s = &m->s;
	int const sx = m->stick[0] * 13 / 32767, sy = m->stick[1] * 13 / 32767;
	unsigned const at = s->handAt[h], way = s->handWay[h];
	if (!at) {
		*x = 16 + sx;
		*y = 16 + sy;
		return !h && (sx > 2 || sx < -2 || sy > 2 || sy < -2);
	}
	bool const still = at > CAMERA_SWING;
	int const go = still ? 0 : (int) (at - 1) * 26 / (CAMERA_SWING - 1) - 13;
	if (m->hands == 1) {
		*x = way & 1 ? 16 : way ? 16 - go : 16 + go;
		*y = way & 1 ? (way == 1 ? 16 + go : 16 - go) : 16;
	} else {
		int const side = h ? 1 : -1;
		*x = way >= 2 ? 16 + side * 8 : 16 + side * (still ? 6 : 8 - go / 2);
		*y = way >= 2 ? (still ? 6 : 16 - go * 10 / 13) : 16;
	}
	if (still) {
		*x += sx;
		*y += sy;
	}
	return true;
}

// The camera faces the player, so their right is its left
static uint8_t cameraLight(const struct Xavix* m) {
	int const dot = cameraDot(m);
	for (unsigned h = 0; h < m->hands && dot >= 0 && m->s.cameraLit; h++) {
		int x, y;
		if (cameraHand(m, h, &x, &y)) {
			int const dx = m->cameraMiddle + 16 - dot % 32 - x, dy = dot / 32 - y;
			if (dx * dx + dy * dy <= 3) {
				return 0x90;
			}
		}
	}
	return 0x10;
}

static void cameraRun(struct Xavix* m, unsigned cycles) {
	struct XavState* const s = &m->s;
	if (s->cameraClock < CAMERA_PAUSE) {
		s->cameraLit |= (m->camera == 2 ? s->xioOut[1] & s->xioDir[1] : s->portData[1] & s->portDir[1]) >> 5 & 1;
	}
	if ((s->cameraClock += cycles) >= CAMERA_ALL) {
		s->cameraClock -= CAMERA_ALL;
		s->cameraLit = false;
		if (s->eventEnable & 2) {   // the frame signal's fall
			s->eventStatus |= 2;
			updateIrq(m);
		}
	}
}

// The karaoke and music consoles' buttons: a row for each line port 0 puts out, read back on two pins of port 1 or on
// port 0's low four. A selects, B cancels, up and down move the key, left and right the backing's level, L and R the
// tempo, X the echo and Y the effects; the music console's Start and Select are its brightness.
static uint8_t gridKeys(const struct Xavix* m) {
	static const uint16_t two[7][2] = { { 0x40, 0x80 }, { 0x02, 0x01 }, { 0x04, 0x08 }, { 0x100, 0x200 }, { 0x10, 0x20 } };
	static const uint16_t four[7][4] = { { 0 }, { 0x10 }, { 0x02, 0x800 }, { 0x01, 0x08, 0x20 }, { 0x400, 0x04, 0x200, 0x100 } };
	uint8_t const out = m->s.portData[0] & m->s.portDir[0];
	uint8_t v = 0;
	for (unsigned line = 0; line < 7; line++) {
		for (unsigned i = 0; (out >> line & 1) && i < (m->keyGrid == 1 ? 2u : 4u); i++) {
			v |= (uint8_t) ((m->buttons & (m->keyGrid == 1 ? two[line][i] : four[line][i]) ? 1u : 0u) << i);
		}
	}
	return v;
}

// udance: two foot sensors, 40 bits a reading: 1, 0, 1, then six numbers of six bits, lowest first (how far
// along, how near and how firmly, the left foot's and then the right's), and a 1. The player stands on
// both feet: the d-pad puts the left one to that side and the face buttons the right one, and L and R lift them, which
// reads as nothing. The stick aims the foot lifted last.
static const uint16_t footKeys[2][5] = { { 0x04, 0x08, 0x01, 0x02, 0x100 }, { 0x80, 0x10, 0x40, 0x20, 0x200 } }; // left, right, up, down, lifted
enum { FOOT_LIFT = 8 };   // pictures a foot is in the air on its way

static void footSteps(struct Xavix* m) {
	struct XavState* const s = &m->s;
	for (unsigned foot = 0; foot < 2; foot++) {
		uint16_t held = 0;
		for (unsigned i = 0; i < 5; i++) held |= (uint16_t) (m->buttons & footKeys[foot][i]);
		if (held != s->footKeys[foot]) {
			s->footKeys[foot] = held;
			if (held & footKeys[foot][4]) s->leftAimed = !foot;
			s->footLift[foot] = FOOT_LIFT;
		} else if (s->footLift[foot]) {
			s->footLift[foot]--;
		}
	}
}

static bool footBit(const struct Xavix* m) {
	unsigned const bit = m->s.footBit - 1u;   // the clock falls once before the first
	if (bit < 3 || bit > 38) {
		return bit != 1;
	}
	unsigned const foot = (bit - 3) / 18, part = (bit - 3) / 6 % 3;
	unsigned at[3] = { foot ? 23 : 42, 20, m->s.footLift[foot] ? 0 : 63 };   // counted from the right and from the player's side
	for (unsigned i = 0; i < 5; i++) {
		if (m->buttons & footKeys[foot][i]) {
			if (i == 4) {
				at[2] = 0;
			} else if (i < 2) {
				at[0] = i ? (foot ? 4 : 28) : (foot ? 34 : 58);
				at[1] = 14;   // the near corners, with up the far ones
			} else {
				at[1] = i == 3 ? 4 : m->buttons & (footKeys[foot][0] | footKeys[foot][1]) ? 41 : 23;
			}
		}
	}
	if (foot == !m->s.leftAimed && !m->s.footKeys[foot]) {   // the stick reaches everywhere
		int const x = (int) at[0] - m->stick[0] * 40 / 32767, y = 20 - m->stick[1] * 26 / 32767;
		at[0] = x < 0 ? 0 : x > 63 ? 63 : (unsigned) x;
		at[1] = y < 0 ? 0 : y > 63 ? 63 : (unsigned) y;
	}
	return at[part] >> (bit - 3) % 6 & 1;
}

// Port 0's pins in order where no port list names the buttons, and on SuperXaviX extra port 0's
static uint8_t plainKeys(const struct Xavix* m) {
	static const uint16_t keys[8] = { 0x10, 0x20, 0x04, 0x08, 0x01, 0x02, 0x400, 0x800 }; // A, B, left, right, up, down, Start, Select
	uint8_t v = 0;
	for (unsigned i = 0; i < 8; i++) {
		v |= (uint8_t) ((m->buttons & keys[i] ? 1u : 0u) << i);
	}
	if (m->gun == 1) {
		v = (uint8_t) ((v & ~2) | (m->buttons2 & 0x10 ? 2 : 0));   // the second gun's trigger
	}
	return v;
}

static uint8_t portPins(const struct Xavix* m, unsigned port) {
	const struct PlugPorts* const p = m->ports;
	uint8_t v = (uint8_t) p->idle[port];
	for (unsigned n = 0; n < 12; n++) {
		if ((m->buttons >> n & 1) && p->port[n] == port) {
			v ^= (uint8_t) p->mask[n];
		}
	}
	if (port == 1 && m->swords) {
		v |= 0x20;
	}
	if (m->keyGrid && port == (m->keyGrid == 1)) {
		v |= gridKeys(m);
	}
	if (port == 0 && m->plainKeys) {
		v ^= plainKeys(m);
	}
	if (port == 1 && m->keyGrid == 2) {
		bool const high = (m->s.wordLines & 2) ? m->s.eeprom.out && m->s.cartEeprom.out : m->s.wordOut;
		v = (uint8_t) ((v & ~0x20) | (high ? 0x20 : 0));
	}
	if (port == 1 && m->eeprom) {
		v = (uint8_t) ((v & ~(1u << m->sdaBit)) | (m->s.eeprom.out ? 1u << m->sdaBit : 0));
	}
	if (m->radio == RADIO_ROD) {
		v = port ? (uint8_t) ((v & ~4) | (m->s.rodLines & 1) << 2) : (uint8_t) ((v & ~0x80) | (m->s.rodLines & 2) << 6);
	} else if (port == 1 && m->radio == RADIO_ROBOT) {
		v = (uint8_t) ((v & ~4) | (m->s.radioLeft ? m->s.radioBits & 1 : 1) << 2);
	} else if (port == 1 && m->radio) {
		v = (uint8_t) ((v & ~1) | (m->s.radioLeft ? m->s.radioBits & 1 : 1));
	}
	if (port == 0 && m->mouse) {
		v = (uint8_t) ((v & ~0x80) | (m->buttons & 0x10) << 3);
	}
	if (port == 0 && m->console0) {
		v = (uint8_t) ((v & ~1) | !consoleKey(m));
	}
	if (port == 1 && m->camera == 1) {
		v = (uint8_t) ((v & ~6) | cameraLines(m));
	} else if (port == 1 && m->sensorBits) {
		v = (uint8_t) ((v & ~m->sensorBits) | (sensorNoise(m) & m->sensorBits));
	}
	return v;
}

static uint8_t portRead(const struct Xavix* m, unsigned port) {
	const struct XavState* const s = &m->s;
	return (uint8_t) ((s->portData[port] & s->portDir[port]) | (portPins(m, port) & ~s->portDir[port]));
}

// SuperXaviX's extra ports: what the pins read, and the EEPROM on port 1 where a board has one there
static uint8_t xioRead(struct Xavix* m, unsigned n) {
	// The buttons boards wire here read high when pressed, so nothing held reads 0
	uint8_t input = 0;
	if (m->extraEeprom) {
		bool const sda = m->extraEeprom == 2 ? m->s.eeprom64.out : m->s.eeprom.out;
		input = n == 1 ? (uint8_t) (sda << 3) : 0;
		if (n == 1 && m->clockChip) {
			input |= (uint8_t) (m->s.clock35.out << 7);
		}
	}
	if (m->drawing) {
		static const uint16_t keys[3][8] = {
			{ 0, 0, 0, 0, 0x10, 0, 0x80, 0x20 }, // A, Y, B
			{ 0x40, 0x08, 0x01, 0x02, 0x04 },    // X, right, up, down, left
		};
		for (unsigned i = 0; i < 8; i++) {
			input |= (uint8_t) ((m->buttons & keys[n][i] ? 1u : 0u) << i);
		}
	}
	if (n == 0 && m->plainKeys) {
		input |= plainKeys(m);
	}
	if (n == 0 && m->panels) {
		static const uint16_t keys[6] = { 0x10, 0x20, 0x40, 0x80, 0x08, 0x04 }; // A chooses, B, X and Y, right and left
		for (unsigned i = 0; i < 6; i++) {
			input |= (uint8_t) ((m->buttons & keys[i] ? 1u : 0u) << i);
		}
	}
	if (n == 0 && m->fourKeys) {
		static const uint16_t keys[4] = { 0x20, 0x04, 0x08, 0x10 }; // B, left, right, A
		for (unsigned i = 0; i < 4; i++) {
			input |= (uint8_t) ((m->buttons & keys[i] ? 1u : 0u) << i);
		}
	}
	if (n == 2 && m->mat) {
		// The console's own six keys first, low when held
		// A step sensor follows from the eighth bit: its number in four bits, then its front row's four pads (left, L, R,
		// right) and on the fitness units' the two behind them (Y, X), which have two contacts each. Standing is both
		// middle pads at once, so those aren't the d-pad's.
		static const uint16_t board[8] = { 0x04, 0x100, 0x200, 0x08, 0x80, 0x80, 0x40, 0x40 };
		unsigned const bit = m->s.matBit;
		bool const on = bit < 6 ? consoleKey(m)
		              : bit < 12 ? bit >= 8 && (m->stepBoard >> (11 - bit) & 1)
		                       : bit < (m->stepBoard == 2 ? 20 : 16) && m->stepBoard && (m->buttons & board[bit - 12]);
		input |= on ? 0 : 0x20;
	}
	if (n == 0 && m->feet) {
		input = (uint8_t) ((input & ~0x10) | (footBit(m) ? 0x10 : 0));
	}
	if (n == 1 && m->camera == 2) {
		input = (uint8_t) ((input & ~6) | cameraLines(m));
	} else if (n == 1 && m->sensorExtraBits) {
		input = (uint8_t) ((input & ~m->sensorExtraBits) | (sensorNoise(m) & m->sensorExtraBits));
	}
	return (uint8_t) ((m->s.xioOut[n] & m->s.xioDir[n]) | (input & ~m->s.xioDir[n]));
}

// The S-35390A clock chip: a register for each of eight device bytes from 0x60, every byte least significant bit
// first. Register 0 is the status (bit 7 resets, bit 6 asks for 24 hours, bit 0 says the power was lost), 2 is the
// year, month, day, weekday, hour, minute and second, and 3 the last three of those, in BCD
enum { CLOCK_DEVICE = 0x60 };

static uint8_t turned(uint8_t v) {
	v = (uint8_t) (v << 4 | v >> 4);
	v = (uint8_t) ((v & 0x33) << 2 | (v >> 2 & 0x33));
	return (uint8_t) ((v & 0x55) << 1 | (v >> 1 & 0x55));
}

static uint8_t* clockRegister(struct Xavix* m, unsigned n, bool read) {
	return m->s.clock35.data + i2cUnitPage((uint8_t) (CLOCK_DEVICE + n * 2)) + (read ? 8 : 0);
}

static void clockReset(struct Xavix* m, bool lost) {
	static const uint8_t first[7] = { 0x07, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00 };
	for (unsigned n = 0; n < 8; n++) {
		memset(clockRegister(m, n, false), 0, 16);
		clockRegister(m, n, true)[7] = 1;   // it answers
	}
	for (unsigned i = 0; i < 7; i++) clockRegister(m, 2, true)[i] = turned(first[i]);
	memcpy(clockRegister(m, 3, true), clockRegister(m, 2, true) + 4, 3);
	clockRegister(m, 0, true)[0] = lost;
}

static void clockSecond(struct Xavix* m) {
	uint8_t* const t = clockRegister(m, 2, true);
	unsigned v[7];
	for (unsigned i = 0; i < 7; i++) {
		uint8_t const b = turned(t[i]);
		v[i] = (b >> 4) * 10u + (b & 15u);
	}
	v[4] %= 40;   // the afternoon's flag is bit 6
	static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	unsigned const month = v[1] >= 1 && v[1] <= 12 ? v[1] : 1, last = days[month - 1] + (month == 2 && !(v[0] & 3));
	if (++v[6] > 59) {
		v[6] = 0;
		if (++v[5] > 59) {
			v[5] = 0;
			if (++v[4] > 23) {
				v[4] = 0;
				v[3] = (v[3] + 1) % 7;
				if (++v[2] > last) {
					v[2] = 1;
					if (++v[1] > 12) {
						v[1] = 1;
						v[0] = (v[0] + 1) % 100;
					}
				}
			}
		}
	}
	for (unsigned i = 0; i < 7; i++) {
		t[i] = turned((uint8_t) (v[i] / 10 << 4 | v[i] % 10 | (i == 4 && v[4] >= 12 ? 0x40 : 0)));
	}
	memcpy(clockRegister(m, 3, true), t + 4, 3);
}

static void clockLines(struct Xavix* m) {
	uint8_t const dir = m->s.xioDir[1], out = m->s.xioOut[1];
	struct I2cMem* const e = &m->s.clock35;
	uint16_t const before = e->address;
	i2cUnitLines(e, (dir & 0x40) ? (out >> 6 & 1) : true, (dir & 0x80) ? (out >> 7 & 1) : true);
	if (e->address == before) return;
	// A byte written goes to what is read
	for (unsigned n = 0; n < 8; n++) {
		uint32_t const at = i2cUnitPage((uint8_t) (CLOCK_DEVICE + n * 2));
		if (before < at || before >= at + 7 || e->address != before + 1) continue;
		uint8_t const v = e->data[before];
		if (n) {
			e->data[before + 8] = v;
			if (n == 2 && before - at == 6) {
				m->s.clockFrames = 0;
				memcpy(clockRegister(m, 3, true), clockRegister(m, 2, true) + 4, 3);
			}
		} else if (v & 0x80) {
			clockReset(m, false);
			clockRegister(m, 0, true)[0] = v & 0x70;
		} else {
			e->data[before + 8] = v & 0x70;
		}
	}
}

static void xioLines(struct Xavix* m) {
	if (m->clockChip) {
		clockLines(m);
	}
	if (m->romWindow && (m->s.xioDir[2] & 4)) {
		m->s.romBank = m->s.xioOut[2] >> 2 & 1;
	}
	if (!m->extraEeprom) {
		return;
	}
	uint8_t const dir = m->s.xioDir[1], out = m->s.xioOut[1];
	bool const sda = (dir & 8) ? (out >> 3 & 1) : true;
	bool const scl = (dir & 16) ? (out >> 4 & 1) : false;
	if (m->extraEeprom == 2) {
		i2cMem64Lines(&m->s.eeprom64, scl, sda);
	} else {
		i2cMemLines(&m->s.eeprom, scl, sda);
	}
}

// The music console's outside chips, on port 1 (docs/notes/xavix2000.md): two on an I2C bus of pins 5 (data) and 4, and one
// that shares the data pin, with its clock on pin 1 and picked by pin 6 low. Its words are a register's number (4 bits), 1 to
// read it, and 11 bits of data, taken as the clock rises and given as it falls
static void musicChips(struct Xavix* m) {
	struct XavState* const s = &m->s;
	uint8_t const dir = s->portDir[1], out = s->portData[1];
	bool const data = !(dir & 0x20) || (out & 0x20), clock = (dir & 0x10) && (out & 0x10);
	i2cChipLines(&s->eeprom, 0xFC, clock, data);
	i2cChipLines(&s->cartEeprom, 0x4A, clock, data);
	uint8_t const lines = (uint8_t) (((dir & 2) && (out & 2) ? 1 : 0) | (!(dir & 0x40) || (out & 0x40) ? 2 : 0));
	uint8_t const was = s->wordLines;
	s->wordLines = lines;
	if (lines & 2) {
		s->wordBits = 0;
		s->word = 0;
		s->wordOut = true;
		return;
	}
	if (was & 2) return;   // just picked
	bool const reading = s->wordBits >= 5 && (s->word >> (s->wordBits - 5) & 1);
	if ((lines & ~was & 1) && s->wordBits < 16) {
		s->word = (uint16_t) (s->word << 1 | (reading ? s->wordOut : data));
		if (++s->wordBits == 16 && !(s->word & 0x800)) s->wordRegs[s->word >> 12] = s->word & 0x7FF;
	} else if ((was & ~lines & 1) && reading && s->wordBits < 16) {
		s->wordOut = s->wordRegs[s->word >> (s->wordBits - 4) & 15] >> (15 - s->wordBits) & 1;
	}
}

static void portLines(struct Xavix* m) {
	if (m->keyGrid == 2) {
		musicChips(m);
		return;
	}
	if (!m->eeprom || m->extraEeprom) {
		return;
	}
	struct XavState* const s = &m->s;
	uint8_t const dir = s->portDir[1], out = s->portData[1];
	bool sda, scl;
	if (m->openDrain) {
		sda = !(dir >> m->sdaBit & 1) || (out >> m->sdaBit & 1);
		scl = !(dir >> m->sclBit & 1) || (out >> m->sclBit & 1);
	} else {
		sda = (dir >> m->sdaBit & 1) ? (out >> m->sdaBit & 1) : true;
		scl = (dir >> m->sclBit & 1) ? (out >> m->sclBit & 1) : false;
	}
	i2cMemLines(&s->eeprom, scl, sda);
}

// ---- DMA ----

static void generalDma(struct Xavix* m) {
	struct XavState* const s = &m->s;
	uint32_t const from = (uint32_t) s->dma[1] | (uint32_t) s->dma[2] << 8 | (uint32_t) s->dma[3] << 16;
	uint16_t const to = (uint16_t) (s->dma[4] | s->dma[5] << 8);
	unsigned const length = (unsigned) (s->dma[6] | s->dma[7] << 8);
	for (unsigned i = 0; i < length; i++) {
		uint32_t const at = (from & 0xFF0000) | ((from + i) & 0xFFFF);
		uint16_t const dest = (uint16_t) (to + i);
		uint8_t const v = xavVideoRead(m, at + ((from & 0xFFFF) + i > 0xFFFF ? 0x10000 : 0));
		if (dest < 0x8000) {
			lowWrite(m, dest, v);
		}
	}
	s->dma[6] = s->dma[7] = 0;
}

static void spriteWrite(struct Xavix* m, unsigned o, uint8_t v) {
	struct XavState* const s = &m->s;
	o &= 0x7FF;
	s->sprites[o] = v;
	if (o < 0x100) {
		s->sprites[0x400 | o] = v & 1;
	} else if (o >= 0x400 && o < 0x500) {
		s->sprites[o] = v & 1;
		s->sprites[o & 0xFF] = (uint8_t) ((s->sprites[o & 0xFF] & ~1u) | (v & 1));
		s->highXUsed = true;
	}
}

static void spriteDma(struct Xavix* m, uint8_t trigger) {
	struct XavState* const s = &m->s;
	if (!(trigger & 0x40)) {
		return;
	}
	unsigned const blocks = trigger & 7 ? trigger & 7 : 8;
	unsigned const blockSize = s->spriteDma[6] ? s->spriteDma[6] : 256;
	uint32_t src = (uint32_t) (s->spriteDma[1] | s->spriteDma[2] << 8);
	unsigned const dest = (unsigned) s->spriteDma[5] << 8;
	for (unsigned j = 0; j < blocks * 256; j++) {
		if ((j & 255) < blockSize) {
			spriteWrite(m, dest + j, xavVideoRead(m, src++));
		}
	}
}

// ---- The math unit ----

static void multiply(struct Xavix* m) {
	struct XavState* const s = &m->s;
	int32_t const a = s->mulControl & 2 ? (int8_t) s->mulA : s->mulA;
	int32_t const b = s->mulControl & 1 ? (int8_t) s->mulB : s->mulB;
	uint16_t const product = (uint16_t) (a * b);
	s->result = (uint16_t) (s->mulControl & 0x80 ? s->result + product : product);
}

static void shift(struct Xavix* m) {
	struct XavState* const s = &m->s;
	int32_t const v = s->shiftControl & 0x80 ? (int8_t) s->shiftValue : s->shiftValue;
	s->result = (uint16_t) (v * (1 << (s->shiftControl & 7)));
	s->mulControl &= (uint8_t) ~0x81;
}

// ---- The low bus ----

// ---- SuperXaviX's additions on the low bus (docs/notes/xavix2000.md, section 4) ----

// A palette port's field, as its wide form: hue 6 bits, saturation 4, lightness 6, each a field of the
// 16-bit entry with the entry's extension bit as its low bit
static uint8_t palPortRead(const uint8_t* pal, unsigned n, unsigned field) {
	uint16_t const e = (uint16_t) (pal[n] | pal[0x100 | n] << 8);
	switch (field) {
	case 1: return (uint8_t) (((e & 31) << 1 | (e >> 13 & 1)) << 2);
	case 2: return (uint8_t) (((e >> 5 & 7) << 1 | (e >> 14 & 1)) << 4);
	default: return (uint8_t) (((e >> 8 & 31) << 1 | (e >> 15 & 1)) << 2);
	}
}

static void palPortWrite(uint8_t* pal, unsigned n, unsigned field, uint8_t v) {
	uint16_t e = (uint16_t) (pal[n] | pal[0x100 | n] << 8);
	switch (field) {
	case 1: {
		unsigned const w = v >> 2;
		e = (uint16_t) ((e & ~0x201F) | (w >> 1) | (w & 1) << 13);
		break;
	}
	case 2: {
		unsigned const w = v >> 4;
		e = (uint16_t) ((e & ~0x40E0) | (w >> 1) << 5 | (w & 1) << 14);
		break;
	}
	default: {
		unsigned const w = v >> 2;
		e = (uint16_t) ((e & ~0x9F00) | (w >> 1) << 8 | (w & 1) << 15);
		break;
	}
	}
	pal[n] = (uint8_t) e;
	pal[0x100 | n] = (uint8_t) (e >> 8);
}

// The drawing board's 16 Mbit flash, in words. The plotter writes it, a word's low byte first. It
// takes AMD's commands, and the program polls bit 7 of what it reads for the end of an erase or write, which here is at once
static bool flashAt(const struct Xavix* m, uint32_t bitAddress) {
	return m->flash && (bitAddress >> 3 & 0xE00000) == 0xC00000;
}

static uint8_t plotRead(struct Xavix* m) {
	uint32_t const at = m->s.pltAddress;
	uint8_t const v = flashAt(m, at) ? m->flash[at >> 3 & (XAV_FLASH - 1)] : extRead(m, at >> 3 & 0x7FFFFF);
	m->s.pltAddress += 8;
	return v;
}

static bool superRead(struct Xavix* m, uint16_t a, uint8_t* v) {
	struct XavState* const s = &m->s;
	if (a >= 0x6A40 && a < 0x6A80) {
		*v = s->extSegments[a - 0x6A40];
	} else if (a >= 0x6C00 && a < 0x6E00) {
		*v = s->bitPal[a - 0x6C00];
	} else if (a >= 0x6F64 && a < 0x6F68) {
		*v = s->plot[a - 0x6F60];
	} else if (a == 0x6F63) {
		*v = plotRead(m);
	} else if (a >= 0x6F78 && a < 0x6F80) {
		unsigned const which = a >= 0x6F7C, field = a & 3;
		uint8_t const* const pal = which ? s->bitPal : s->palette;
		*v = field ? palPortRead(pal, s->palIndex[which], field) : s->palIndex[which];
	} else if (a >= 0x6F80 && a < 0x6FA8) {
		*v = s->crtc[a - 0x6F80];
	} else if (a >= 0x6FB0 && a < 0x6FC8) {
		*v = s->bitmap[a - 0x6FB0];
	} else {
		return false;
	}
	return true;
}

// The plotter: each data write puts its low bits, one a pixel, at the bit address, read-modify-write a
// byte at a time on the external bus

static void flashWrite(struct Xavix* m, uint32_t at, uint16_t word) {
	struct XavState* const s = &m->s;
	at &= XAV_FLASH - 2;
	unsigned const command = at >> 1 & 0x7FF;
	uint8_t const v = (uint8_t) word;
	if (s->flashCommand == 0xA0) {   // the word to write: bits only go from 1 to 0
		m->flash[at] &= v;
		m->flash[at + 1] &= (uint8_t) (word >> 8);
		s->flashCommand = 0;
		s->flashStep = 0;
	} else if (!s->flashStep && command == 0x555 && v == 0xAA) {
		s->flashStep = 1;
	} else if (s->flashStep == 1 && command == 0x2AA && v == 0x55) {
		s->flashStep = 2;
	} else if (s->flashStep == 2) {
		if (s->flashCommand == 0x80 && v == 0x30) {   // a sector: 64 KB, or the boot ones at the bottom
			uint32_t const size = at >= 0x10000 ? 0x10000 : at >= 0x8000 ? 0x8000 : at >= 0x4000 ? 0x2000 : 0x4000;
			memset(m->flash + (at & ~(size - 1)), 0xFF, size);
			s->flashCommand = 0;
		} else if (s->flashCommand == 0x80 && v == 0x10) {
			memset(m->flash, 0xFF, XAV_FLASH);
			s->flashCommand = 0;
		} else {
			s->flashCommand = command == 0x555 && (v == 0xA0 || v == 0x80) ? v : 0;
		}
		s->flashStep = 0;
	} else {
		s->flashStep = 0;
		s->flashCommand = 0;
	}
}

static void plot(struct Xavix* m, uint8_t v) {
	if (flashAt(m, m->s.pltAddress)) {
		if (m->s.pltAddress & 8) {
			flashWrite(m, m->s.pltAddress >> 3, (uint16_t) (v << 8 | m->s.pltByte));
		}
		m->s.pltByte = v;
		m->s.pltAddress += 8;
		return;
	}
	struct XavState* const s = &m->s;
	for (unsigned n = (unsigned) s->pltMode + 1; n; n--) {
		uint32_t const byte = s->pltAddress >> 3 & 0x7FFFFF;
		if (!s->pltHas) {
			s->pltByte = extRead(m, byte);
			s->pltHas = 1;
		}
		unsigned const bit = s->pltAddress & 7;
		s->pltByte = (uint8_t) ((s->pltByte & ~(1u << bit)) | (v & 1u) << bit);
		v >>= 1;
		s->pltAddress++;
		if (!(s->pltAddress & 7)) {
			extWrite(m, byte, s->pltByte);
			s->pltHas = 0;
		}
	}
}

static bool superWrite(struct Xavix* m, uint16_t a, uint8_t v) {
	struct XavState* const s = &m->s;
	if (a >= 0x6A40 && a < 0x6A80) {
		s->extSegments[a - 0x6A40] = v;
	} else if (a >= 0x6C00 && a < 0x6E00) {
		s->bitPal[a - 0x6C00] = v;
		xavBitmapPaletteEntry(m, a & 0xFF);
	} else if (a == 0x6F60) {
		// Flush the byte being filled, and set how many pixels each data write gives
		if (s->pltHas) {
			extWrite(m, s->pltAddress >> 3 & 0x7FFFFF, s->pltByte);
		}
		s->pltHas = 0;
		s->pltByte = 0;
		s->pltMode = v;
	} else if (a == 0x6F62) {
		plot(m, v);
	} else if (a >= 0x6F60 && a < 0x6F68) {
		s->plot[a - 0x6F60] = v;
		if (a == 0x6F67) {
			s->pltAddress = (uint32_t) s->plot[4] | (uint32_t) s->plot[5] << 8 | (uint32_t) s->plot[6] << 16 |
			                (uint32_t) s->plot[7] << 24;
		}
	} else if (a >= 0x6F78 && a < 0x6F80) {
		unsigned const which = a >= 0x6F7C, field = a & 3;
		if (!field) {
			s->palIndex[which] = v;
		} else if (which) {
			palPortWrite(s->bitPal, s->palIndex[1], field, v);
			xavBitmapPaletteEntry(m, s->palIndex[1]);
		} else {
			palPortWrite(s->palette, s->palIndex[0], field, v);
			xavPaletteEntry(m, s->palIndex[0]);
		}
	} else if (a >= 0x6F80 && a < 0x6FA8) {
		s->crtc[a - 0x6F80] = v;
	} else if (a >= 0x6FB0 && a < 0x6FC8) {
		s->bitmap[a - 0x6FB0] = v;
	} else if (a == 0x7909 || a == 0x790B || a == 0x790D) {
		s->extBus[(a - 0x7909) / 2] = v;
	} else if (a == 0x7FFD) {
		// The watchdog, which nothing here lets bite
	} else {
		return false;
	}
	return true;
}

uint8_t xavPixelRead(const struct Xavix* m, uint32_t address) {
	if (m->generation == 2) {
		// Above 25 bits MAME's fit for one mat board's title scroller: the bits cleared and the address
		// turned about 0x600000
		if (address >> 25) {
			address = (address & 0x1FFFFFF) ^ 0x600000;
		}
		// The drawing board's RAM hides its ROM's upper half; the pixel bus has that half at 0x1800000
		if (m->flash && (address & 0x1C00000) == 0x1800000) {
			return m->rom[(0x400000 | (address & 0x3FFFFF)) & m->romMask];
		}
		if ((address & 0x1000000) && m->extra) {
			uint32_t const at = address & 0x7FFFFF;
			return at < m->extraMask ? m->extra[at] : 0;
		}
	}
	return xavVideoRead(m, address & 0xFFFFFF);
}

void xavExtra(struct Xavix* m, const uint8_t* rom, uint32_t size) {
	m->extra = size ? rom : NULL;
	m->extraMask = size; // its size: reads past it give 0
}

static uint8_t lowRead(struct Xavix* m, uint16_t a) {
	struct XavState* const s = &m->s;
	if (m->generation == 2 && a >= 0x6A40) {
		uint8_t v;
		if (superRead(m, a, &v)) {
			return v;
		}
	}
	if (a < 0x4000) {
		if (a == 0xFE) {
			return s->cpu.codeBank;
		}
		if (a == 0xFF) {
			return s->cpu.dataBank;
		}
		return s->ram[a];
	}
	if (a < 0x5000 || (a >= 0x6000 && a < 0x6A20)) {
		return xavVideoRead(m, a);
	}
	if (a >= 0x6FC8 && a < 0x6FD8) {
		return s->layer[(a - 0x6FC8) >> 3][a & 7];
	}
	if (a >= 0x7400 && a < 0x7580) {
		return s->soundRam[a - 0x7400];
	}
	if (a >= 0x7980 && a < 0x7988) {
		return a == 0x7980 ? 0 : s->dma[a & 7];
	}
	switch (a) {
	case 0x6FD8: return s->spriteMode;
	case 0x6FE0: return 0;
	case 0x6FE1: case 0x6FE2: case 0x6FE5: case 0x6FE6: return s->spriteDma[a & 7];
	case 0x6FE8: case 0x6FE9: return s->arena[a & 3];
	case 0x6FEA:
		s->arenaToggle ^= 0x40;
		return (uint8_t) ((s->arena[2] & ~0x40u) | s->arenaToggle);
	case 0x6FF0: case 0x6FF1: case 0x6FF2: return s->mix[a & 3];
	case 0x6FF8: return s->display;
	case 0x6FF9: return m->region;
	case 0x6FFA: return s->rasterX;
	case 0x6FFB: return s->rasterY;
	case 0x6FFC: case 0x6FFD: case 0x6FFE: case 0x6FFF: return m->gun ? gunRead(m, m->stick, a & 3) : 0xFF;
	case 0x7B18: case 0x7B19: case 0x7B1A: case 0x7B1B: return m->gun == 1 ? gunRead(m, m->stick2, a & 3) : 0xFF;
	case 0x75F0: case 0x75F1: return s->sound[a & 15];
	case 0x75F2: case 0x75F3: return 0;
	case 0x75F4: case 0x75F5: {
		uint8_t v = 0;
		for (unsigned b = 0; b < 8; b++) {
			v |= (uint8_t) (s->voice[(a & 1) * 8 + b].on << b);
		}
		return v;
	}
	case 0x75F6: case 0x75F7: case 0x75F8: case 0x75F9: case 0x75FA: case 0x75FB: case 0x75FC: case 0x75FD:
	case 0x75FE: case 0x75FF:
		return s->sound[a & 15];
	case 0x7810: return s->slot;
	case 0x7900: case 0x7901: case 0x7902: return s->busControl[a & 3];
	case 0x7A00: case 0x7A01: return portRead(m, a & 1);
	case 0x7A02: case 0x7A03: return s->portDir[a & 1];
	case 0x7A10: case 0x7A11: case 0x7A12: return m->generation == 2 ? s->xioDir[a & 3] : 0;
	case 0x7A20: case 0x7A21: case 0x7A22: return m->generation == 2 ? s->xioOut[a & 3] : 0;
	case 0x7A30: case 0x7A31: case 0x7A32: return m->generation == 2 ? xioRead(m, a & 3) : 0;
	case 0x7A80: return s->eventEnable;
	case 0x7A81: return s->eventStatus;
	case 0x7B00: case 0x7B01: return m->mouseRest[a & 1];
	case 0x7B10: case 0x7B11: return m->drawing || m->mouse ? (uint8_t) s->penMoved[a & 1] : m->mouseRest[2 + (a & 1)];
	case 0x7B80: return s->adc;
	// Conversions finish at once, so bit 7, which programs wait on after starting one, reads done
	case 0x7B81: return (uint8_t) (s->adcControl | 0x80);
	case 0x7C00: case 0x7C01: case 0x7C02: return s->timer[a & 3];
	case 0x7C03: return s->timer[3];
	case 0x7FF0: return (uint8_t) (s->shiftControl & 0xC7);
	case 0x7FF1:
		return s->shiftControl & 0x40 ? (uint8_t) (s->result ^ s->result >> 8)
		     : s->shiftControl & 0x08 ? (uint8_t) (s->result >> 8)
		                              : (uint8_t) s->result;
	case 0x7FF2: return s->mulControl;
	case 0x7FF3: return s->mulA;
	case 0x7FF4: return s->mulB;
	case 0x7FF5: return (uint8_t) s->result;
	case 0x7FF6: return (uint8_t) (s->result >> 8);
	case 0x7FFC: return s->irqSources;
	case 0x7FF9: case 0x7FFA: case 0x7FFB: case 0x7FFD: case 0x7FFE: case 0x7FFF: return s->vectors[a - 0x7FF9];
	default: return 0;
	}
}

static void lowWrite(struct Xavix* m, uint16_t a, uint8_t v) {
	struct XavState* const s = &m->s;
	if (m->generation == 2 && a >= 0x6A40 && superWrite(m, a, v)) {
		return;
	}
	if (a < 0x4000) {
		if (a == 0xFE) {
			s->cpu.codeBank = v;
		} else if (a == 0xFF) {
			s->cpu.dataBank = v;
		} else {
			s->ram[a] = v;
		}
		return;
	}
	if (a < 0x5000) {
		if ((a & 0xFFF) >= 0x400) {
			s->text[((a & 0xFFF) >> 10) - 1] = v;
		}
		return;
	}
	if (a >= 0x6000 && a < 0x6800) {
		spriteWrite(m, a, v);
		return;
	}
	if (a >= 0x6800 && a < 0x6A00) {
		if (s->palette[a & 0x1FF] != v) {
			s->palette[a & 0x1FF] = v;
			xavPaletteEntry(m, a & 0xFF);
		}
		return;
	}
	if (a >= 0x6A00 && a < 0x6A20) {
		s->segments[a & 0x1F] = v;
		return;
	}
	if (a >= 0x6FC8 && a < 0x6FD8) {
		s->layer[(a - 0x6FC8) >> 3][a & 7] = v;
		return;
	}
	if (a >= 0x7400 && a < 0x7580) {
		s->soundRam[a - 0x7400] = v;
		return;
	}
	if (a >= 0x75F0 && a < 0x7600) {
		soundWrite(m, a & 15, v);
		return;
	}
	if (a >= 0x7981 && a < 0x7988) {
		s->dma[a & 7] = v;
		return;
	}
	switch (a) {
	case 0x6FD8: s->spriteMode = v & 0x7F; break;
	case 0x6FE0: spriteDma(m, v); break;
	case 0x6FE1: case 0x6FE2: case 0x6FE5: case 0x6FE6: s->spriteDma[a & 7] = v; break;
	case 0x6FE8: case 0x6FE9: s->arena[a & 3] = v; break;
	case 0x6FEA: s->arena[2] = v & 0x7F; break;
	case 0x6FF0: case 0x6FF1: case 0x6FF2: s->mix[a & 3] = v; break;
	case 0x6FF8:
		if (v & 0x40) {
			s->irqSources &= (uint8_t) ~0x40;
		}
		s->display = v & 0x3F;
		if (!(v & 0x10)) {
			s->irqSources &= (uint8_t) ~0x40;
		}
		break;
	case 0x6FFA: s->rasterX = v; break;
	case 0x6FFB: s->rasterY = v; break;
	case 0x7810: s->slot = v; break;
	case 0x7900: case 0x7901: case 0x7902: s->busControl[a & 3] = v; break;
	case 0x7980:
		if (v & 0x80) {
			s->irqSources &= (uint8_t) ~0x20;
		}
		if (v & 1) {
			generalDma(m);
			if (v & 0x40) {
				s->irqSources |= 0x20;
			}
		}
		break;
	case 0x7A00: case 0x7A01:
		if (a == 0x7A00 && m->console0) {
			if (!(v & 2)) {
				s->matBit = 0;
			} else if ((s->portData[0] & ~v & 4) && s->matBit < 40) {
				s->matBit++;
			}
		}
		s->portData[a & 1] = v;
		portLines(m);
		break;
	case 0x7A02: case 0x7A03: s->portDir[a & 1] = v; portLines(m); break;
	case 0x7A10: case 0x7A11: case 0x7A12: s->xioDir[a & 3] = v; xioLines(m); break;
	case 0x7A20: case 0x7A21: case 0x7A22:
		if (a == 0x7A22 && !(v & 0x10)) {
			s->matBit = 0;
		} else if (a == 0x7A22 && (s->xioOut[2] & ~v & 8) && s->matBit < 40) {
			s->matBit++;
		}
		if (a == 0x7A20 && m->feet && (s->xioOut[0] & ~v & 0x40)) {   // a bit for each fall, and a new reading after a pause
			s->footBit = m->s.clock - s->footAt > 4096 ? 0 : (uint8_t) (s->footBit + (s->footBit < 41));
			s->footAt = m->s.clock;
		}
		s->xioOut[a & 3] = v;
		xioLines(m);
		break;
	case 0x7A80:
		s->eventEnable = v;
		s->eventStatus &= v;   // one turned off is dropped: a program doesn't acknowledge it otherwise
		updateIrq(m);
		break;
	case 0x7A81: s->eventStatus &= (uint8_t) ~v; updateIrq(m); break;
	case 0x7B10: case 0x7B11: s->penMoved[a & 1] = (int8_t) v; break;
	case 0x7B81:
		s->adcControl = v;
		// The camera is on channel 0; the only other thing wired is the battery, which reads full
		s->adc = m->camera && !(v & 0x13) ? cameraLight(m) : 0xFF;
		if (m->bat && !(v & 0x12)) {
			s->adc = batTilt(m, v & 1);
		}
		if (m->drums && !(v & 0x12)) {
			s->adc = m->buttons & (v & 1 ? 0xA0 : 0x50) ? 0x80 : 0;   // A or X the skin, B or Y the rim
		}
		break;
	case 0x7C00:
		if ((v & 0x80) || !(v & 0x40)) {   // acknowledged, or its interrupt turned off
			s->irqSources &= (uint8_t) ~0x10;
		}
		s->timer[0] = (uint8_t) ((s->timer[0] & 0x80 & ~(v & 0x80)) | (v & 0x7F));
		s->timerRunning = v & 1;
		if (v & 1) {
			s->timer[3] = s->timer[1];
			s->timerCount = 0;
		}
		break;
	case 0x7C01: s->timer[1] = v; break;
	case 0x7C02: s->timer[2] = v; break;
	case 0x7FF0: s->shiftControl = v; shift(m); break;
	case 0x7FF1: s->shiftValue = v; break;
	case 0x7FF2: s->mulControl = v; break;
	case 0x7FF3: s->mulA = v; break;
	case 0x7FF4: s->mulB = v; multiply(m); break;
	case 0x7FF5: s->result = (uint16_t) ((s->result & 0xFF00) | v); break;
	case 0x7FF6: s->result = (uint16_t) ((s->result & 0xFF) | v << 8); break;
	case 0x7FF9: case 0x7FFA: case 0x7FFB: case 0x7FFD: case 0x7FFE: case 0x7FFF: s->vectors[a - 0x7FF9] = v; break;
	default: break;
	}
}

// ---- The CPU: an NMOS 6502 with the banks, CALLF (0x22) and RETF (0x80) ----

// Each access is a cycle; cycles counts them for the instruction being run
#define CPU struct XavCpu* const c = &m->s.cpu
#define TICK() (cycles++, c->intPrev = c->intNow, c->intNow = c->nmi || (m->s.irqSources && !(c->p & FLAG_I)))
#define FETCH() (TICK(), fetch(m, c->pc++))
#define DUMMY() TICK()
#define ZRD(a) (TICK(), lowRead(m, (uint16_t) (a)))
#define ZWR(a, v) (TICK(), lowWrite(m, (uint16_t) (a), (uint8_t) (v)))
#define RD(a) (TICK(), dataRead(m, (uint16_t) (a)))
#define WR(a, v) (TICK(), dataWrite(m, (uint16_t) (a), (uint8_t) (v)))
#define PUSH(v) (ZWR(0x100 | c->s, v), c->s--)
#define PULL() (c->s++, ZRD(0x100 | c->s))
#define SETNZ(v) (c->p = (uint8_t) ((c->p & ~(FLAG_N | FLAG_Z)) | ((v) & 0x80) | ((uint8_t) (v) ? 0 : FLAG_Z)))
#define SETC(cond) (c->p = (uint8_t) ((c->p & ~FLAG_C) | ((cond) ? FLAG_C : 0)))
#define SETV(cond) (c->p = (uint8_t) ((c->p & ~FLAG_V) | ((cond) ? FLAG_V : 0)))

// The code bank's push and pull: on the original chip to its hidden stack, on the later chips to the
// stack, above the return address
#define BANKPUSH(v) (m->generation ? (void) PUSH(v) : (void) (TICK(), bankPush(c, v)))
#define BANKPULL() (m->generation ? PULL() : (TICK(), bankPull(c)))

static void bankPush(struct XavCpu* c, uint8_t v) {
	c->bankStack[c->bankSp--] = v;
}

static uint8_t bankPull(struct XavCpu* c) {
	return c->bankStack[++c->bankSp];
}

static void adc(struct XavCpu* c, uint8_t v) {
	unsigned const carry = c->p & FLAG_C;
	if (!(c->p & FLAG_D)) {
		unsigned const sum = c->a + v + carry;
		SETV(~(c->a ^ v) & (c->a ^ sum) & 0x80);
		SETC(sum > 0xFF);
		c->a = (uint8_t) sum;
		SETNZ(c->a);
		return;
	}
	unsigned lo = (c->a & 15) + (v & 15) + carry;
	unsigned hi = (c->a >> 4) + (v >> 4);
	c->p = (uint8_t) ((c->p & ~FLAG_Z) | ((uint8_t) (c->a + v + carry) ? 0 : FLAG_Z));
	if (lo > 9) {
		lo += 6;
		hi++;
	}
	c->p = (uint8_t) ((c->p & ~FLAG_N) | ((hi << 4) & 0x80));
	SETV(~(c->a ^ v) & (c->a ^ (hi << 4)) & 0x80);
	if (hi > 9) {
		hi += 6;
	}
	SETC(hi > 15);
	c->a = (uint8_t) (hi << 4 | (lo & 15));
}

static void sbc(struct XavCpu* c, uint8_t v) {
	unsigned const borrow = !(c->p & FLAG_C);
	unsigned const diff = c->a - v - borrow;
	uint8_t const a = c->a;
	SETV((a ^ v) & (a ^ diff) & 0x80);
	SETC(diff < 0x100);
	c->a = (uint8_t) diff;
	SETNZ(c->a);
	if (c->p & FLAG_D) {
		int lo = (a & 15) - (v & 15) - (int) borrow;
		int hi = (a >> 4) - (v >> 4);
		if (lo & 16) {
			lo -= 6;
			hi--;
		}
		if (hi & 16) {
			hi -= 6;
		}
		c->a = (uint8_t) ((unsigned) hi << 4 | (lo & 15));
	}
}

static void cmp(struct XavCpu* c, uint8_t r, uint8_t v) {
	SETC(r >= v);
	SETNZ((uint8_t) (r - v));
}

static uint8_t asl(struct XavCpu* c, uint8_t v) { SETC(v & 0x80); v = (uint8_t) (v << 1); SETNZ(v); return v; }
static uint8_t lsr(struct XavCpu* c, uint8_t v) { SETC(v & 1); v >>= 1; SETNZ(v); return v; }
static uint8_t rol(struct XavCpu* c, uint8_t v) { uint8_t in = c->p & FLAG_C; SETC(v & 0x80); v = (uint8_t) (v << 1 | in); SETNZ(v); return v; }
static uint8_t ror(struct XavCpu* c, uint8_t v) { uint8_t in = (uint8_t) ((c->p & FLAG_C) << 7); SETC(v & 1); v = (uint8_t) (v >> 1 | in); SETNZ(v); return v; }
static uint8_t inc(struct XavCpu* c, uint8_t v) { v++; SETNZ(v); return v; }
static uint8_t dec(struct XavCpu* c, uint8_t v) { v--; SETNZ(v); return v; }

// Interrupt entry (BRK too): the code bank to the hidden stack, then PC and P; bank 0 after, and the
// vector from the vector registers when they're on
static unsigned interrupt(struct Xavix* m, bool brk) {
	CPU;
	unsigned cycles = 0;
	if (brk) {
		FETCH();
	} else {
		DUMMY();
		DUMMY();
	}
	bool const nmi = c->nmi;
	c->nmi = false;
	BANKPUSH(c->codeBank);
	PUSH(c->pc >> 8);
	PUSH(c->pc);
	PUSH((c->p & ~FLAG_B) | FLAG_U | (brk ? FLAG_B : 0));
	c->p |= FLAG_I;
	c->codeBank = 0;
	const uint8_t* const v = m->s.vectors;
	if (v[0]) {
		c->pc = nmi ? (uint16_t) (v[1] | v[2] << 8) : (uint16_t) (v[5] | v[6] << 8);
	} else {
		uint16_t const at = nmi ? 0xFFFA : 0xFFFE;
		TICK();
		uint8_t const lo = extRead(m, at);
		TICK();
		c->pc = (uint16_t) (lo | extRead(m, at + 1) << 8);
	}
	c->intPrev = false;
	return cycles;
}

static uint16_t indexed(struct Xavix* m, unsigned* cyc, uint8_t index, bool always) {
	CPU;
	unsigned cycles = 0;
	uint16_t base = FETCH();
	base |= (uint16_t) (FETCH() << 8);
	uint16_t const ea = (uint16_t) (base + index);
	if (always || (ea ^ base) & 0xFF00) {
		DUMMY();
	}
	*cyc += cycles;
	return ea;
}

static uint16_t indirectY(struct Xavix* m, unsigned* cyc, bool always) {
	CPU;
	unsigned cycles = 0;
	uint8_t const zp = FETCH();
	uint16_t base = ZRD(zp);
	base |= (uint16_t) (ZRD((uint8_t) (zp + 1)) << 8);
	uint16_t const ea = (uint16_t) (base + c->y);
	if (always || (ea ^ base) & 0xFF00) {
		DUMMY();
	}
	*cyc += cycles;
	return ea;
}

static uint16_t indirectX(struct Xavix* m, unsigned* cyc) {
	CPU;
	unsigned cycles = 0;
	uint8_t zp = FETCH();
	DUMMY();
	zp = (uint8_t) (zp + c->x);
	uint16_t const ea = ZRD(zp);
	uint16_t const r = (uint16_t) (ea | ZRD((uint8_t) (zp + 1)) << 8);
	*cyc += cycles;
	return r;
}

// Addressing: zero page modes on the low bus (zp set), the rest through the data bank
#define A_IMM (ea = c->pc, zp = 2)
#define A_ZP (ea = FETCH(), zp = 1)
#define A_ZPX (ea = FETCH(), DUMMY(), ea = (uint8_t) (ea + c->x), zp = 1)
#define A_ZPY (ea = FETCH(), DUMMY(), ea = (uint8_t) (ea + c->y), zp = 1)
#define A_ABS (ea = FETCH(), ea |= (uint16_t) (FETCH() << 8), zp = 0)
#define A_ABX (ea = indexed(m, &cycles, c->x, false), zp = 0)
#define A_ABY (ea = indexed(m, &cycles, c->y, false), zp = 0)
#define A_ABXW (ea = indexed(m, &cycles, c->x, true), zp = 0)
#define A_ABYW (ea = indexed(m, &cycles, c->y, true), zp = 0)
#define A_IZX (ea = indirectX(m, &cycles), zp = 0)
#define A_IZY (ea = indirectY(m, &cycles, false), zp = 0)
#define A_IZYW (ea = indirectY(m, &cycles, true), zp = 0)
#define LOAD() (zp == 2 ? FETCH() : zp ? ZRD(ea) : RD(ea))
#define STORE(v) (zp ? ZWR(ea, v) : WR(ea, v))

#define OP_ORA (c->a |= LOAD(), SETNZ(c->a))
#define OP_AND (c->a &= LOAD(), SETNZ(c->a))
#define OP_EOR (c->a ^= LOAD(), SETNZ(c->a))
#define OP_ADC adc(c, LOAD())
#define OP_SBC sbc(c, LOAD())
#define OP_CMP cmp(c, c->a, LOAD())
#define OP_LDA (c->a = LOAD(), SETNZ(c->a))
#define OP_LDX (c->x = LOAD(), SETNZ(c->x))
#define OP_LDY (c->y = LOAD(), SETNZ(c->y))
#define OP_NOP ((void) LOAD())
#define RMW(op) do { uint8_t v = LOAD(); STORE(v); v = op(c, v); STORE(v); } while (0)

#define ALU(base, op) \
	case base + 0x01: A_IZX; op; break; \
	case base + 0x05: A_ZP; op; break; \
	case base + 0x09: A_IMM; op; break; \
	case base + 0x0D: A_ABS; op; break; \
	case base + 0x11: A_IZY; op; break; \
	case base + 0x15: A_ZPX; op; break; \
	case base + 0x19: A_ABY; op; break; \
	case base + 0x1D: A_ABX; op; break;
#define SHIFT(base, op) \
	case base + 0x06: A_ZP; RMW(op); break; \
	case base + 0x0E: A_ABS; RMW(op); break; \
	case base + 0x16: A_ZPX; RMW(op); break; \
	case base + 0x1E: A_ABXW; RMW(op); break;
#define OP_SLO(v) (v = asl(c, v), c->a |= v, SETNZ(c->a))
#define OP_RLA(v) (v = rol(c, v), c->a &= v, SETNZ(c->a))
#define OP_SRE(v) (v = lsr(c, v), c->a ^= v, SETNZ(c->a))
#define OP_RRA(v) (v = ror(c, v), adc(c, v))
#define OP_DCP(v) (v--, cmp(c, c->a, v))
#define OP_ISC(v) (v++, sbc(c, v))
#define RMW2(op) do { uint8_t v = LOAD(); STORE(v); op(v); STORE(v); } while (0)
#define UNDOC(base, op) \
	case base + 0x03: A_IZX; RMW2(op); break; \
	case base + 0x07: A_ZP; RMW2(op); break; \
	case base + 0x0F: A_ABS; RMW2(op); break; \
	case base + 0x13: A_IZYW; RMW2(op); break; \
	case base + 0x17: A_ZPX; RMW2(op); break; \
	case base + 0x1B: A_ABYW; RMW2(op); break; \
	case base + 0x1F: A_ABXW; RMW2(op); break;

static void branch(struct Xavix* m, unsigned* cyc, bool taken) {
	CPU;
	unsigned cycles = 0;
	int8_t const offset = (int8_t) FETCH();
	if (taken) {
		bool const polled = c->intPrev;
		DUMMY();
		uint16_t const target = (uint16_t) (c->pc + offset);
		if ((target ^ c->pc) & 0xFF00) {
			DUMMY();
			c->intPrev |= polled;
		} else {
			c->intPrev = polled;
		}
		c->pc = target;
	}
	*cyc += cycles;
}

// The XaviX 2000's and 2002's opcodes in the slots where they differ from the original chip
// (docs/notes/xavix2000.md): J, K, L and M, the PA and PB pointers, and the rest
static const uint8_t laterSlot[32] = {
	// a bit per opcode that the later chips change, 8 opcodes a byte
	0x9C, 0x98, 0x9C, 0x9C, 0x88, 0x88, 0x9C, 0x9C, 0x9C, 0x88, 0x9C, 0x98, 0x9C, 0x88, 0x9C, 0x98,
	0x8C, 0x8A, 0x8C, 0xD8, 0x88, 0x88, 0x8C, 0x88, 0x8C, 0x88, 0x9C, 0x98, 0x8C, 0x88, 0x9C, 0x98,
};

static void laterAlu(struct XavCpu* c, unsigned op, uint8_t v) {
	switch (op) {
	case 0: c->a |= v; SETNZ(c->a); break;
	case 1: c->a &= v; SETNZ(c->a); break;
	case 2: c->a ^= v; SETNZ(c->a); break;
	case 3: adc(c, v); break;
	case 5: c->a = v; SETNZ(c->a); break;
	case 6: cmp(c, c->a, v); break;
	default: sbc(c, v); break;
	}
}

static unsigned later(struct Xavix* m, uint8_t opcode, unsigned cycles) {
	CPU;
	unsigned const col = opcode & 15, row = opcode >> 4;
	if (col == 3 || col == 7 || col == 0xB || col == 0xF) {
		if (!(row & 1)) {
			// J, K, L and M (by column), with the ALU operation of the row pair
			uint8_t* const r = col == 3 ? &c->j : col == 7 ? &c->k : col == 0xB ? &c->l : &c->m;
			DUMMY();
			if (row >> 1 == 4) {
				*r = c->a;
			} else {
				laterAlu(c, row >> 1, *r);
			}
			return cycles;
		}
		uint32_t* const p = col == 3 || col == 0xB ? &c->pa : &c->pb;
		if (col == 3 || col == 7) {
			// Through the pointer, its own top byte as the bank
			unsigned const op = row >> 1;
			uint8_t const bank = (uint8_t) (*p >> 16);
			uint16_t const at = (uint16_t) *p;
			if (op == 4) {
				TICK();
				bankWrite(m, bank, at, c->a);
			} else {
				TICK();
				uint8_t const v = bankRead(m, bank, at);
				if (op < 3) {
					DUMMY();
				}
				laterAlu(c, op, v);
			}
			return cycles;
		}
		// Byte moves between A and the pointer, and steps of its low byte
		DUMMY();
		switch (row) {
		case 0x1: *p = (*p & 0xFFFF00) | c->a; break;
		case 0x3: c->a = (uint8_t) *p; SETNZ(c->a); break;
		case 0x5: *p = (*p & 0xFF00FF) | (uint32_t) c->a << 8; break;
		case 0x7: c->a = (uint8_t) (*p >> 8); SETNZ(c->a); break;
		case 0x9: *p = (*p & 0x00FFFF) | (uint32_t) c->a << 16; break;
		case 0xB: c->a = (uint8_t) (*p >> 16); SETNZ(c->a); break;
		case 0xD: *p = (*p & 0xFFFF00) | ((*p - 1) & 0xFF); SETNZ((uint8_t) *p); break;
		default: *p = (*p & 0xFFFF00) | ((*p + 1) & 0xFF); SETNZ((uint8_t) *p); break;
		}
		return cycles;
	}
	uint16_t ea;
	switch (opcode) {
	case 0x02: DUMMY(); c->p ^= FLAG_C; break;
	case 0x12: DUMMY(); PUSH(c->x); break;
	case 0x52: DUMMY(); PUSH(c->y); break;
	case 0x32: DUMMY(); DUMMY(); c->x = PULL(); SETNZ(c->x); break;
	case 0x72: DUMMY(); DUMMY(); c->y = PULL(); SETNZ(c->y); break;
	case 0xB2: DUMMY(); c->a = 0; SETNZ(c->a); break;
	case 0xC2: DUMMY(); c->a--; SETNZ(c->a); break;
	case 0xE2: DUMMY(); c->a++; SETNZ(c->a); break;
	case 0xD2: DUMMY(); c->a ^= 0xFF; SETNZ(c->a); break;
	case 0xF2: DUMMY(); c->a = (uint8_t) -c->a; SETNZ(c->a); break;
	case 0x1A: DUMMY(); SETC(c->a & 1); c->a = (uint8_t) ((c->a >> 1) | (c->a & 0x80)); SETNZ(c->a); break;
	case 0x89: DUMMY(); c->p |= FLAG_V; break;
	case 0x04: case 0x14: case 0x0C: case 0x1C: {
		// ASR on memory: a shift right keeping bit 7
		bool const zp = opcode == 0x04 || opcode == 0x14;
		ea = FETCH();
		if (opcode == 0x14) {
			DUMMY();
			ea = (uint8_t) (ea + c->x);
		} else if (!zp) {
			ea |= (uint16_t) (FETCH() << 8);
			if (opcode == 0x1C) {
				DUMMY();
				ea = (uint16_t) (ea + c->x);
			}
		}
		uint8_t v = zp ? ZRD(ea) : RD(ea);
		zp ? ZWR(ea, v) : WR(ea, v);
		SETC(v & 1);
		v = (uint8_t) ((v >> 1) | (v & 0x80));
		SETNZ(v);
		zp ? ZWR(ea, v) : WR(ea, v);
		break;
	}
	case 0x3A: {
		uint8_t const v = FETCH();
		c->p = (uint8_t) ((c->p & ~(FLAG_N | FLAG_V | FLAG_Z)) | (v & 0xC0) | (c->a & v ? 0 : FLAG_Z));
		break;
	}
	case 0x34: case 0x3C: {
		ea = FETCH();
		uint8_t v;
		if (opcode == 0x34) {
			DUMMY();
			v = ZRD((uint8_t) (ea + c->x));
		} else {
			ea |= (uint16_t) (FETCH() << 8);
			v = RD((uint16_t) (ea + c->x));
		}
		c->p = (uint8_t) ((c->p & ~(FLAG_N | FLAG_V | FLAG_Z)) | (v & 0xC0) | (c->a & v ? 0 : FLAG_Z));
		break;
	}
	case 0x82: ea = FETCH(); ZWR(ea, 0); break;
	case 0x92: ea = FETCH(); ea |= (uint16_t) (FETCH() << 8); WR(ea, 0); break;
	case 0x9C: ea = FETCH(); ea |= (uint16_t) (FETCH() << 8); WR((uint16_t) (ea + c->x), c->y); break;
	case 0x9E: ea = FETCH(); ea |= (uint16_t) (FETCH() << 8); WR((uint16_t) (ea + c->y), c->x); break;
	case 0x5C: {
		// The far JMP: bank, then the address
		uint8_t const bank = FETCH();
		uint8_t const lo = FETCH();
		uint8_t const hi = FETCH();
		c->pc = (uint16_t) (lo | hi << 8);
		c->codeBank = bank;
		break;
	}
	case 0x7C: {
		// JMPF (abs): low, high and bank from a pointer read through the data bank
		ea = FETCH();
		ea |= (uint16_t) (FETCH() << 8);
		uint8_t const lo = RD(ea);
		uint8_t const hi = RD((ea & 0xFF00) | ((ea + 1) & 0xFF));
		uint8_t const bank = RD((uint16_t) (ea + 2));
		c->pc = (uint16_t) (lo | hi << 8);
		c->codeBank = bank;
		break;
	}
	default:
		// The slots that became 1-byte NOPs
		DUMMY();
		break;
	}
	return cycles;
}

// Runs one instruction or interrupt, giving its cycles
static unsigned step(struct Xavix* m) {
	CPU;
	unsigned cycles = 0;
	if (c->jammed) {
		return 1;
	}
	if (c->intPrev) {
		return interrupt(m, false);
	}
	uint16_t ea = 0, tmp;
	int zp = 0;
	uint8_t const opcode = FETCH();
	if (m->generation && laterSlot[opcode >> 3] >> (opcode & 7) & 1) {
		return later(m, opcode, cycles);
	}
	switch (opcode) {
	ALU(0x00, OP_ORA)
	ALU(0x20, OP_AND)
	ALU(0x40, OP_EOR)
	ALU(0x60, OP_ADC)
	ALU(0xA0, OP_LDA)
	ALU(0xC0, OP_CMP)
	ALU(0xE0, OP_SBC)
	SHIFT(0x00, asl)
	SHIFT(0x20, rol)
	SHIFT(0x40, lsr)
	SHIFT(0x60, ror)
	SHIFT(0xC0, dec)
	SHIFT(0xE0, inc)

	case 0x81: A_IZX; STORE(c->a); break;
	case 0x85: A_ZP; STORE(c->a); break;
	case 0x8D: A_ABS; STORE(c->a); break;
	case 0x91: A_IZYW; STORE(c->a); break;
	case 0x95: A_ZPX; STORE(c->a); break;
	case 0x99: A_ABYW; STORE(c->a); break;
	case 0x9D: A_ABXW; STORE(c->a); break;
	case 0x86: A_ZP; STORE(c->x); break;
	case 0x8E: A_ABS; STORE(c->x); break;
	case 0x96: A_ZPY; STORE(c->x); break;
	case 0x84: A_ZP; STORE(c->y); break;
	case 0x8C: A_ABS; STORE(c->y); break;
	case 0x94: A_ZPX; STORE(c->y); break;

	case 0xA2: A_IMM; OP_LDX; break;
	case 0xA6: A_ZP; OP_LDX; break;
	case 0xAE: A_ABS; OP_LDX; break;
	case 0xB6: A_ZPY; OP_LDX; break;
	case 0xBE: A_ABY; OP_LDX; break;
	case 0xA0: A_IMM; OP_LDY; break;
	case 0xA4: A_ZP; OP_LDY; break;
	case 0xAC: A_ABS; OP_LDY; break;
	case 0xB4: A_ZPX; OP_LDY; break;
	case 0xBC: A_ABX; OP_LDY; break;

	case 0xE0: A_IMM; cmp(c, c->x, LOAD()); break;
	case 0xE4: A_ZP; cmp(c, c->x, LOAD()); break;
	case 0xEC: A_ABS; cmp(c, c->x, LOAD()); break;
	case 0xC0: A_IMM; cmp(c, c->y, LOAD()); break;
	case 0xC4: A_ZP; cmp(c, c->y, LOAD()); break;
	case 0xCC: A_ABS; cmp(c, c->y, LOAD()); break;
	case 0x24:
	case 0x2C: {
		if (opcode == 0x24) {
			A_ZP;
		} else {
			A_ABS;
		}
		uint8_t const v = LOAD();
		c->p = (uint8_t) ((c->p & ~(FLAG_N | FLAG_V | FLAG_Z)) | (v & 0xC0) | (c->a & v ? 0 : FLAG_Z));
		break;
	}

	case 0x0A: DUMMY(); c->a = asl(c, c->a); break;
	case 0x2A: DUMMY(); c->a = rol(c, c->a); break;
	case 0x4A: DUMMY(); c->a = lsr(c, c->a); break;
	case 0x6A: DUMMY(); c->a = ror(c, c->a); break;

	case 0x10: branch(m, &cycles, !(c->p & FLAG_N)); break;
	case 0x30: branch(m, &cycles, c->p & FLAG_N); break;
	case 0x50: branch(m, &cycles, !(c->p & FLAG_V)); break;
	case 0x70: branch(m, &cycles, c->p & FLAG_V); break;
	case 0x90: branch(m, &cycles, !(c->p & FLAG_C)); break;
	case 0xB0: branch(m, &cycles, c->p & FLAG_C); break;
	case 0xD0: branch(m, &cycles, !(c->p & FLAG_Z)); break;
	case 0xF0: branch(m, &cycles, c->p & FLAG_Z); break;

	case 0x18: DUMMY(); c->p &= (uint8_t) ~FLAG_C; break;
	case 0x38: DUMMY(); c->p |= FLAG_C; break;
	case 0x58: DUMMY(); c->p &= (uint8_t) ~FLAG_I; break;
	case 0x78: DUMMY(); c->p |= FLAG_I; break;
	case 0xB8: DUMMY(); c->p &= (uint8_t) ~FLAG_V; break;
	case 0xD8: DUMMY(); c->p &= (uint8_t) ~FLAG_D; break;
	case 0xF8: DUMMY(); c->p |= FLAG_D; break;

	case 0xAA: DUMMY(); c->x = c->a; SETNZ(c->x); break;
	case 0xA8: DUMMY(); c->y = c->a; SETNZ(c->y); break;
	case 0x8A: DUMMY(); c->a = c->x; SETNZ(c->a); break;
	case 0x98: DUMMY(); c->a = c->y; SETNZ(c->a); break;
	case 0xBA: DUMMY(); c->x = c->s; SETNZ(c->x); break;
	case 0x9A: DUMMY(); c->s = c->x; break;
	case 0xE8: DUMMY(); c->x++; SETNZ(c->x); break;
	case 0xC8: DUMMY(); c->y++; SETNZ(c->y); break;
	case 0xCA: DUMMY(); c->x--; SETNZ(c->x); break;
	case 0x88: DUMMY(); c->y--; SETNZ(c->y); break;
	case 0xEA: DUMMY(); break;

	case 0x48: DUMMY(); PUSH(c->a); break;
	case 0x08: DUMMY(); PUSH(c->p | FLAG_B | FLAG_U); break;
	case 0x68: DUMMY(); DUMMY(); c->a = PULL(); SETNZ(c->a); break;
	case 0x28: DUMMY(); DUMMY(); tmp = PULL(); c->p = (uint8_t) ((tmp & ~FLAG_B) | FLAG_U); break;

	case 0x00: return cycles + interrupt(m, true);
	case 0x40:
		DUMMY();
		DUMMY();
		tmp = PULL();
		c->p = (uint8_t) ((tmp & ~FLAG_B) | FLAG_U);
		c->pc = PULL();
		c->pc |= (uint16_t) (PULL() << 8);
		c->codeBank = BANKPULL();
		break;
	case 0x60:
		DUMMY();
		DUMMY();
		c->pc = PULL();
		c->pc |= (uint16_t) (PULL() << 8);
		DUMMY();
		c->pc++;
		break;
	case 0x20:
		ea = FETCH();
		DUMMY();
		PUSH(c->pc >> 8);
		PUSH(c->pc);
		c->pc = (uint16_t) (ea | fetch(m, c->pc) << 8);
		TICK();
		break;
	case 0x22: {
		// CALLF bank, low, high: the bank to the hidden stack, then the address of its last byte (9
		// cycles, as MAME counts them)
		DUMMY();
		DUMMY();
		uint8_t const bank = FETCH();
		BANKPUSH(c->codeBank);
		uint8_t const lo = FETCH();
		uint16_t const last = c->pc;
		uint8_t const hi = fetch(m, c->pc);
		TICK();
		PUSH(last >> 8);
		PUSH(last);
		c->pc = (uint16_t) (lo | hi << 8);
		c->codeBank = bank;
		break;
	}
	case 0x80:
		// RETF
		DUMMY();
		DUMMY();
		c->pc = PULL();
		c->pc |= (uint16_t) (PULL() << 8);
		c->codeBank = BANKPULL();
		DUMMY();
		c->pc++;
		break;
	case 0x4C: A_ABS; c->pc = ea; break;
	case 0x6C:
		A_ABS;
		tmp = RD(ea);
		c->pc = (uint16_t) (tmp | RD((ea & 0xFF00) | ((ea + 1) & 0xFF)) << 8);
		break;

	UNDOC(0x00, OP_SLO)
	UNDOC(0x20, OP_RLA)
	UNDOC(0x40, OP_SRE)
	UNDOC(0x60, OP_RRA)
	UNDOC(0xC0, OP_DCP)
	UNDOC(0xE0, OP_ISC)

	case 0x83: A_IZX; STORE(c->a & c->x); break;
	case 0x87: A_ZP; STORE(c->a & c->x); break;
	case 0x8F: A_ABS; STORE(c->a & c->x); break;
	case 0x97: A_ZPY; STORE(c->a & c->x); break;
	case 0xA3: A_IZX; OP_LDA; c->x = c->a; break;
	case 0xA7: A_ZP; OP_LDA; c->x = c->a; break;
	case 0xAF: A_ABS; OP_LDA; c->x = c->a; break;
	case 0xB3: A_IZY; OP_LDA; c->x = c->a; break;
	case 0xB7: A_ZPY; OP_LDA; c->x = c->a; break;
	case 0xBF: A_ABY; OP_LDA; c->x = c->a; break;

	case 0x0B:
	case 0x2B: A_IMM; OP_AND; SETC(c->a & 0x80); break;
	case 0x4B: A_IMM; c->a &= LOAD(); c->a = lsr(c, c->a); break;
	case 0x6B: A_IMM; c->a &= LOAD(); c->a = ror(c, c->a); SETC(c->a & 0x40); SETV((c->a ^ c->a << 1) & 0x40); break;
	case 0x8B: A_IMM; c->a = (uint8_t) ((c->a | 0xEE) & c->x & LOAD()); SETNZ(c->a); break;
	case 0xAB: A_IMM; c->a = c->x = (uint8_t) ((c->a | 0xEE) & LOAD()); SETNZ(c->a); break;
	case 0xCB: {
		A_IMM;
		uint8_t const v = LOAD();
		uint8_t const ax = c->a & c->x;
		SETC(ax >= v);
		c->x = (uint8_t) (ax - v);
		SETNZ(c->x);
		break;
	}
	case 0xEB: A_IMM; OP_SBC; break;
	case 0x93: A_IZYW; STORE(c->a & c->x & ((ea >> 8) + 1)); break;
	case 0x9F: A_ABYW; STORE(c->a & c->x & ((ea >> 8) + 1)); break;
	case 0x9E: A_ABYW; STORE(c->x & ((ea >> 8) + 1)); break;
	case 0x9C: A_ABXW; STORE(c->y & ((ea >> 8) + 1)); break;
	case 0x9B: A_ABYW; c->s = c->a & c->x; STORE(c->s & ((ea >> 8) + 1)); break;
	case 0xBB: A_ABY; c->a = c->x = c->s = c->s & LOAD(); SETNZ(c->a); break;

	case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xFA: DUMMY(); break;
	case 0x82: case 0x89: case 0xC2: case 0xE2: A_IMM; OP_NOP; break;
	case 0x04: case 0x44: case 0x64: A_ZP; OP_NOP; break;
	case 0x14: case 0x34: case 0x54: case 0x74: case 0xD4: case 0xF4: A_ZPX; OP_NOP; break;
	case 0x0C: A_ABS; OP_NOP; break;
	case 0x1C: case 0x3C: case 0x5C: case 0x7C: case 0xDC: case 0xFC: A_ABX; OP_NOP; break;

	default:
		c->jammed = true;
		break;
	}
	return cycles;
}

// ---- The machine ----

// A copy of a ROM padded to a power of two with its own repeat, as the board's lines leave it
static uint8_t* padded(const uint8_t* rom, uint32_t size, uint32_t* mask) {
	uint32_t pow = 1;
	while (pow < size) {
		pow <<= 1;
	}
	if (pow > 0x800000) {
		pow = 0x800000;
	}
	uint8_t* const own = malloc(pow);
	if (own) {
		for (uint32_t i = 0; i < pow; i++) {
			own[i] = rom[i % size];
		}
	}
	*mask = pow - 1;
	return own;
}

bool xavCart(struct Xavix* m, const uint8_t* rom, uint32_t size, unsigned eeprom) {
	uint8_t* const own = padded(rom, size, &m->cartMask);
	if (!own) {
		return false;
	}
	free((void*) m->cart);
	m->cart = own;
	if (eeprom && m->cartPort) {
		m->eeprom = eeprom;
	} else if (eeprom) {
		// The e-pitch cartridges' 24C08 takes writes with 0x7901 bit 2, a 24LC04 with 0x7900 bit 2, the
		// others with 0x7900 bit 3
		m->cartEeprom = eeprom;
		m->cartWriteBit = eeprom == 1024 ? 0x400 : eeprom == 512 ? 0x04 : 0x08;
	}
	xavReset(m, true);
	return true;
}

bool xavInit(struct Xavix* m, const uint8_t* rom, uint32_t size, uint32_t set, uint32_t machine, uint32_t portsName,
             const struct PlugPorts* ports) {
	memset(m, 0, sizeof *m);
	m->ports = ports;
	uint8_t* const own = padded(rom, size, &m->romMask);
	if (!own) {
		return false;
	}
	m->rom = own;
	board(m, machine);
	if (m->extRamSize) {
		m->extRam = calloc(1, m->extRamSize);
		if (!m->extRam) {
			xavFree(m);
			return false;
		}
		if (m->drawing) {
			m->flash = m->extRam + m->extRamSize - XAV_FLASH;
			memset(m->flash, 0xFF, XAV_FLASH);
		}
	}
	// The console's cartridges, whose own buttons, six on a register, no port list has; the fitness units are the same
	// console. The first four with a number of their own keep it on port 0.
	static const char* const console[] = {
		"xavtenni", "xavtennij", "xavbaseb", "xavbasebj", // port 0
		"xavbassf",
		"xavgolf", "xavgolfj", "xavbowl", "xavbowlj", "xavbox", "xavboxj", "xavjmat", "xavaero", "xavmusic", "xavmusicj",
		"xavcheck", "xavpkjr", "xavpowrk",
	};
	bool cartridge = false;
	for (size_t n = 0; n < sizeof console / sizeof *console; n++) {
		if (plugNameCrc(console[n], strlen(console[n])) == set) {
			cartridge = true;
			m->console0 = n < 4;
			m->radio = n < 2 ? RADIO_RACKET : n < 4 ? RADIO_BAT : n == 4 ? RADIO_ROD : n == 5 || n == 6 ? RADIO_GOLF : 0;
		}
	}
	if (machine == plugNameCrc("superxavix_i2c_jmat_24c64", 25)) {
		// The two cartridges with a mat of their own don't look for one
		bool const own = set == plugNameCrc("xavjmat", 7) || set == plugNameCrc("xavaero", 7);
		m->stepBoard = portsName == plugNameCrc("xavixp", 6) ? 2 : cartridge && !own;
	}
	m->mat = m->stepBoard || (cartridge && !m->console0) ||
	         (machine == plugNameCrc("superxavix_i2c_jmat", 19) && portsName == plugNameCrc("xavix_i2c", 9));
	m->feet = set == plugNameCrc("udance", 6);
	static const struct { const char* name; uint8_t port, hands, middle; } cameras[] = {
		{ "xavbox", 1, 2, 15 }, { "xavboxj", 1, 2, 15 }, { "epo_hamc", 1, 2, 15 }, { "epo_mini", 1, 2, 15 },
		{ "ndpbj", 1, 2, 15 },
		{ "ban_onep", 1, 2, 15 }, { "ban_ult", 1, 2, 15 }, { "xavbowl", 1, 1, 15 }, { "xavbowlj", 1, 1, 15 },
		{ "drgqst", 1, 1, 15 }, { "epo_bowl", 1, 1, 15 }, { "epo_golf", 1, 1, 15 }, { "tom_dpgm", 1, 1, 15 },
		{ "ttv_lotr", 1, 1, 15 }, { "ttv_sw", 1, 1, 15 }, { "ttv_swj", 1, 1, 15 }, { "ban_omt", 1, 1, 15 },
		{ "ban_gkrj", 2, 2, 13 }, { "ban_kksj", 2, 2, 13 }, { "ban_pr2j", 2, 2, 13 }, { "ban_utmj", 2, 2, 13 },
		{ "ban_um2j", 2, 2, 13 }, { "epo_rgfj", 2, 1, 15 },
	};
	for (size_t n = 0; n < sizeof cameras / sizeof *cameras; n++) {
		if (plugNameCrc(cameras[n].name, strlen(cameras[n].name)) == set) {
			m->camera = cameras[n].port;
			m->hands = cameras[n].hands;
			m->cameraMiddle = cameras[n].middle;
		}
	}
	// The inputs MAME's port lists give a sensor nobody models: port 1's bits 1 and 2, or extra port 1's bit 2
	static const char* const sensors[] = { "duelmast", "epo_hamc", "ttv_lotr", "xavix_bowl", "xavix_box", "ban_ult" };
	for (size_t n = 0; n < sizeof sensors / sizeof *sensors; n++) {
		if (plugNameCrc(sensors[n], strlen(sensors[n])) == portsName) {
			m->sensorBits = 6;
		}
	}
	m->keyGrid = portsName == plugNameCrc("ekara", 5) ? 1 : portsName == plugNameCrc("hikara", 6) ? 2 : 0;
	if (portsName == plugNameCrc("daig", 4)) {
		m->radio = RADIO_ROBOT;
		m->robotHead = set != plugNameCrc("tak_daig", 8);
	}
	m->ball = portsName == plugNameCrc("rad_fb", 6);
	m->gun = set == plugNameCrc("gungunad", 8) || set == plugNameCrc("gungunrv", 8) ? 1 : 0;
	m->gunTop = GUN_TOP;
	if (set == plugNameCrc("rad_hnt", 7) || set == plugNameCrc("rad_hnt2", 8)) {
		m->gun = 8;
		m->gunTop = GUN_TOP_HUNT;
		m->swapped = true;
	}
	m->downEnters = set == plugNameCrc("rad_snow", 8);
	if (set == plugNameCrc("tak_comt", 8)) {
		m->radio = RADIO_BATON;
	}
	if (set == plugNameCrc("tmy_rkmj", 8)) {
		m->radio = RADIO_PAD;
	}
	m->bat = set == plugNameCrc("rad_bb2", 7);
	m->swords = set == plugNameCrc("tak_zuba", 8);
	m->rackets = set == plugNameCrc("rad_ping", 8) || set == plugNameCrc("rad_pingp", 9);
	if (m->swords || m->rackets) {
		m->radio = RADIO_RACKET;
	}
	m->drums = portsName == plugNameCrc("taikodp", 7);
	m->keyboard = set == plugNameCrc("epo_mail", 8) ? 2 : portsName == plugNameCrc("tvpc_tom", 8) ? 1 : 0;
	m->mouse = m->keyboard == 1;
	m->panels = set == plugNameCrc("mrangbat", 8);
	m->plainKeys = !m->keyGrid && !m->keyboard && !m->panels && !m->drums && !m->console0 && !m->mat && !m->drawing && !m->fourKeys;
	for (unsigned n = 0; n < 12; n++) {
		m->plainKeys &= m->ports->port[n] == 255;
	}
	// 0x6FF9's PAL flag comes from the set's port list: all of it on these, bit 4 on the other PAL boards
	m->region = m->pal ? 0x10 : 0x00;
	static const char* const palAll[] = { "xavixp", "rad_bassp", "rad_mtrkp", "rad_opusp" };
	for (size_t n = 0; n < sizeof palAll / sizeof *palAll; n++) {
		if (plugNameCrc(palAll[n], strlen(palAll[n])) == portsName) {
			m->region = 0xFF;
			m->pal = true;
		}
	}
	if (plugNameCrc("ban_gkr", 7) == portsName) {
		m->sensorExtraBits = 4;
	}
	// The battery-kept RAM's and the EEPROMs' factory contents, which the power-on reset keeps
	memset(m->s.ram, m->nvramZero ? 0x00 : 0xFF, sizeof m->s.ram);
	memset(m->s.eeprom.data, 0xFF, sizeof m->s.eeprom.data);
	memset(m->s.cartEeprom.data, 0xFF, sizeof m->s.cartEeprom.data);
	memset(m->s.eeprom64.data, 0xFF, sizeof m->s.eeprom64.data);
	xavReset(m, true);
	return true;
}

void xavFree(struct Xavix* m) {
	free((void*) m->rom);
	free((void*) m->cart);
	free(m->extRam);
	m->rom = m->cart = NULL;
	m->extRam = NULL;
}

void xavReset(struct Xavix* m, bool power) {
	struct XavState* const s = &m->s;
	uint8_t keep[0x4000];
	uint8_t eeprom[I2CMEM_MAX], cartEeprom[I2CMEM_MAX];
	uint8_t eeprom64[I2CMEM64_MAX];
	memcpy(eeprom64, s->eeprom64.data, sizeof eeprom64);
	memcpy(keep, s->ram, sizeof keep);
	memcpy(eeprom, s->eeprom.data, sizeof eeprom);
	memcpy(cartEeprom, s->cartEeprom.data, sizeof cartEeprom);
	memset(s, 0, sizeof *s);
	s->rodLines = 3;
	s->rodTilt = 8;
	if (power) {
		memset(s->ram, 0xFF, sizeof s->ram);
		if (m->nvram) {
			memcpy(s->ram + 0x3000, keep + 0x3000, 0x1000);
		}
	} else {
		memcpy(s->ram, keep, sizeof keep);
	}
	i2cMemReset(&s->eeprom, m->eeprom ? m->eeprom : 256);
	memcpy(s->eeprom.data, eeprom, sizeof eeprom);
	i2cMemReset(&s->cartEeprom, m->cartEeprom ? m->cartEeprom : 256);
	memcpy(s->cartEeprom.data, cartEeprom, sizeof cartEeprom);
	if (m->keyGrid == 2) {   // (chips' registers, not memories; the first has its ID in one)
		memset(s->eeprom.data, 0, sizeof s->eeprom.data);
		memset(s->cartEeprom.data, 0, sizeof s->cartEeprom.data);
		s->eeprom.data[0x0A] = 0xC1;
		s->wordLines = 2;
		s->wordOut = true;
	}
	i2cMemReset(&s->clock35, I2CMEM_MAX);
	clockReset(m, true);
	i2cMem64Reset(&s->eeprom64, 8192);
	memcpy(s->eeprom64.data, eeprom64, sizeof eeprom64);
	s->sound[6] = 0xFF;
	s->sound[7] = 2;
	s->sound[8] = 0x0F;
	s->adc = 0xFF;
	for (unsigned n = 0; n < 256; n++) {
		xavPaletteEntry(m, n);
		xavBitmapPaletteEntry(m, n);
	}
	struct XavCpu* const c = &s->cpu;
	c->s = 0xFD;
	c->p = FLAG_I | FLAG_U;
	c->bankSp = 0xFF;
	c->pc = (uint16_t) (extRead(m, 0xFFFC) | extRead(m, 0xFFFD) << 8);
}

void xavButtons(struct Xavix* m, uint16_t buttons, const int16_t stick[2]) {
	m->buttons = buttons;
	if (m->swapped) {
		m->buttons = (uint16_t) ((buttons & ~(PLUG_A | PLUG_Y)) | (buttons & PLUG_A ? PLUG_Y : 0) | (buttons & PLUG_Y ? PLUG_A : 0));
	}
	if (m->downEnters && (buttons & PLUG_A)) {
		m->buttons |= PLUG_DOWN;
	}
	m->stick[0] = stick[0];
	m->stick[1] = stick[1];
}

bool xavSecondHears(const struct Xavix* m) {
	return m->radio == RADIO_RACKET;
}

void xavSecond(struct Xavix* m, uint16_t buttons, const int16_t stick[2]) {
	m->buttons2 = buttons;
	m->stick2[0] = stick[0];
	m->stick2[1] = stick[1];
}

// Steps the timer by the CPU's cycles
static void timerRun(struct Xavix* m, unsigned cycles) {
	struct XavState* const s = &m->s;
	if (!s->timerRunning) {
		return;
	}
	uint32_t const period = 2u << (s->timer[2] & 15);
	s->timerCount += cycles;
	while (s->timerCount >= period && s->timerRunning) {
		s->timerCount -= period;
		if (s->timer[3]-- == 0) {
			if (s->timer[0] & 0x40) {
				s->irqSources |= 0x10;
				s->timer[0] |= 0x80;
				s->timerRunning = false;
			} else {   // with no interrupt it goes round: the footballs time their ball's pulses by it
				s->timer[3] = s->timer[1];
			}
		}
	}
}

// A byte as the toy robots send it: a start bit, the byte with its bits the other way up, a stop bit
static uint32_t robotByte(unsigned byte) {
	return (~byte & 0xFF) << 1 | 0x200;
}

static unsigned evenParity(unsigned code) {
	return code | (0x6996u >> ((code ^ code >> 4) & 15) & 1) << 7;
}

// The toy robot that is the controller, silent until a switch is pressed: A, left and right are its three. One whose
// head is the cartridge only says which are down. The console's own say who they are too, a number and its complement,
// both in the same frame: the program looks once a frame, and drops a number without its complement. L and R change
// which of the eleven it is; swing holds the number and, in its top two bits, whether they were down.
static void robotTalk(struct Xavix* m) {
	static const uint8_t heads[8] = { 0x03, 0x84, 0x87, 0x0F, 0x90, 0x1E, 0x37, 0xAF };
	static const uint8_t others[8] = { 0x09, 0x0A, 0x95, 0x96, 0x18, 0x1B, 0x22, 0xA5 };
	struct XavState* const s = &m->s;
	unsigned const change = m->buttons >> 2 & 0xC0, fresh = change & ~s->swing;
	unsigned const robot = ((s->swing & 15u) + (fresh & 0x80 ? 1 : fresh & 0x40 ? ROBOTS - 1 : 0)) % ROBOTS;
	s->swing = (uint8_t) (change | robot);
	if (s->radioLeft || !(m->buttons & 0x41C)) {
		return;
	}
	unsigned const switches = (m->buttons >> 4 & 1) | (m->buttons >> 1 & 6);
	s->radioClock = 0;
	radioPut(m, robotByte((m->robotHead ? heads : others)[switches]) << 1 | 1, 11);   // its line rests high
	if (!m->robotHead) {
		radioPut(m, robotByte(evenParity(0x40u | robot)), 10);
		radioPut(m, robotByte(evenParity(0x50u | (robot ^ 15u))), 10);
	}
}

static void radioRun(struct Xavix* m, unsigned cycles) {
	struct XavState* const s = &m->s;
	if (m->radio == RADIO_ROD) {
		rodRun(m, cycles);
		return;
	}
	if (!s->radioLeft || (s->radioClock += cycles) < radioBit(m)) {
		return;
	}
	s->radioClock -= radioBit(m);
	bool const was = s->radioBits & 1;
	s->radioBits >>= 1;
	bool const is = --s->radioLeft ? s->radioBits & 1 : true;
	if (was && !is) {
		s->eventStatus |= s->eventEnable & (m->radio == RADIO_ROBOT ? 4 : 1);
		updateIrq(m);
	}
}

size_t xavRunFrame(struct Xavix* m, uint32_t* picture, int16_t* sound, size_t most) {
	struct XavState* const s = &m->s;
	m->picture = picture;
	m->sound = sound;
	m->soundFrames = 0;
	m->soundMax = most;
	double const fps = m->pal ? 50.0 : 60.0;
	double const clock = XAV_CLOCK * (m->doubleClock ? 2 : 1);
	if (m->clockChip && ++s->clockFrames >= fps) {
		s->clockFrames = 0;
		clockSecond(m);
	}
	if (m->drawing || m->mouse) {
		// The stick is the pen, up to three pixels of 16 steps a frame, or the mouse, whose steps are dots; the second
		// axis counts upwards
		for (unsigned i = 0; i < 2; i++) {
			int const step = m->stick[i] * (m->mouse ? 4 : 48) / 32767, at = s->penMoved[i] + (i ? -step : step);
			s->penMoved[i] = (int8_t) (at < -127 ? -127 : at > 127 ? 127 : at);
		}
	}
	if (m->camera) {
		cameraHands(m);
	} else if (m->feet) {
		footSteps(m);
	} else if (m->radio == RADIO_ROBOT) {
		robotTalk(m);
	} else if (m->radio == RADIO_BATON) {
		batonTalk(m);
	} else if (m->radio == RADIO_PAD) {
		padTalk(m);
	} else if (m->swords) {
		swordTalk(m);
	} else if (m->radio == RADIO_ROD) {
		rodMove(m);
	} else if (m->radio) {
		radioSwing(m);
	}
	uint32_t const lineCycles = (uint32_t) (clock / fps / XAV_LINES + 0.5);
	for (unsigned line = 0; line < XAV_LINES; line++) {
		s->line = (uint16_t) line;
		if (m->ball && (m->buttons & 0x40) && line % 46 == 0 && (s->eventEnable & 1)) {
			s->eventStatus |= 1;   // X throws the ball, which pulses while it moves: 23 to 40 steps of 2048 cycles apart
			updateIrq(m);
		}
		if (m->bat && batPulse(m, line) && (s->eventEnable & 1)) {
			s->eventStatus |= 1;
			updateIrq(m);
		}
		if ((m->gun & s->eventEnable) && gunSees(m->stick, line)) {
			s->eventStatus |= m->gun;
			updateIrq(m);
		}
		if (m->gun == 1 && (s->eventEnable & 2) && gunHeld(m) && gunSees(m->stick2, line)) {
			s->eventStatus |= 2;
			updateIrq(m);
		}
		if (line == XAV_FIRST_LINE + XAV_HEIGHT) {
			// Vertical blank: the NMI, when it's on
			s->display |= 0x80;
			if (s->display & 0x20) {
				s->cpu.nmi = true;
			}
		}
		bool rasterArmed = (s->display & 0x10) && line == s->rasterY;
		uint32_t const rasterAt = (uint32_t) s->rasterX * lineCycles / XAV_WIDTH;
		uint32_t done = 0;
		while (done < lineCycles) {
			if (rasterArmed && done >= rasterAt) {
				rasterArmed = false;
				s->display |= 0x40;
				s->irqSources |= 0x40;
			}
			unsigned const cycles = step(m);
			done += cycles;
			s->clock += cycles;
			timerRun(m, cycles);
			radioRun(m, cycles);
			if (m->camera) {
				cameraRun(m, cycles);
			}
			soundUntil(m, cycles);
		}
		if (line >= XAV_FIRST_LINE && line < XAV_FIRST_LINE + XAV_HEIGHT) {
			xavDrawLine(m, line);
		}
	}
	return m->soundFrames;
}

void xavLoaded(struct Xavix* m) {
	struct XavState* const s = &m->s;
	i2cMemLoaded(&s->eeprom);
	i2cMemLoaded(&s->cartEeprom);
	i2cMemLoaded(&s->clock35);
	i2cMem64Loaded(&s->eeprom64);
	s->wordOut = s->wordOut != 0;
	s->wordBits = s->wordBits < 16 ? s->wordBits : 16;
	s->cpu.nmi = s->cpu.nmi != 0;
	s->cpu.intNow = s->cpu.intNow != 0;
	s->cpu.intPrev = s->cpu.intPrev != 0;
	s->cpu.jammed = s->cpu.jammed != 0;
	s->highXUsed = s->highXUsed != 0;
	s->timerRunning = s->timerRunning != 0;
	if (m->radio == RADIO_ROBOT) {
		s->swing = (uint8_t) ((s->swing & 0xC0) | (s->swing & 15) % ROBOTS);
	} else {
		s->swing = (uint8_t) (s->swing < 5 ? s->swing : 0);
	}
	s->radioLeft &= 63;
	s->rodStep = (uint8_t) (s->rodStep <= ROD_SPEAK ? s->rodStep : ROD_IDLE);
	s->rodLines &= 3;
	s->rodTilt &= 15;
	s->rodReel = (int8_t) (s->rodReel < -7 ? -7 : s->rodReel > 7 ? 7 : s->rodReel);
	s->cameraLit = s->cameraLit != 0;
	s->cameraClock %= CAMERA_ALL;
	s->handWay[0] &= 3;
	s->handWay[1] &= 3;
	s->swingLeft &= 15;
	for (unsigned v = 0; v < 16; v++) {
		s->voice[v].on = s->voice[v].on != 0;
		s->voice[v].mode &= 3;
		s->voice[v].envMode &= 3;
	}
	for (unsigned n = 0; n < 256; n++) {
		xavPaletteEntry(m, n);
		xavBitmapPaletteEntry(m, n);
	}
}
