/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "elan.h"

#include "../plug.h"

#include <stdlib.h>
#include <string.h>

// The machine: the 6502's bus, the system block (banking, DMA, interrupts), the ports, the sound and
// the frame (docs/notes/elan.md, sections 1, 2, 4 and 5)

// The boards, by MAME's machine configurations
struct ElanBoard {
	const char* name;
	enum ElanChip chip;
	uint32_t romSpan; // the ROM's size on the bus: it repeats every this many bytes
	bool pal, altTimer, timerOff, trackball;
	uint8_t extRamAt;
	uint16_t tileRamBase;
	uint8_t spriteList;
	double clock;
};

#define CLOCK_PAL8 (21281370.0 / 8)
#define CLOCK_NTSC2 (21477272.0 / 2)
#define CLOCK_NTSC8 (21477272.0 / 8)

static const struct ElanBoard boards[] = {
	{ "elan_eu3a05_4mb", ELAN_EU3A05, 0x400000, false, false, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "elan_eu3a05_1mb", ELAN_EU3A05, 0x100000, false, false, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "elan_eu3a05_512kb", ELAN_EU3A05, 0x80000, false, false, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "elan_eu3a05_pal_4mb", ELAN_EU3A05, 0x400000, true, false, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "elan_rad_sinv", ELAN_EU3A05, 0x100000, false, false, false, false, 3, 0, 0, CLOCK_PAL8 },
	{ "elan_buzztime", ELAN_EU3A05, 0x200000, false, true, false, false, 2, 0, 0, CLOCK_PAL8 },
	{ "pvwwcas", ELAN_EU3A05, 0x200000, true, false, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "elan_eu3a13_1mb", ELAN_EU3A13, 0x100000, false, true, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "elan_eu3a13_pal_1mb", ELAN_EU3A13, 0x100000, true, true, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "elan_eu3a13_pal_2mb", ELAN_EU3A13, 0x200000, true, true, false, false, 0, 0, 0, CLOCK_PAL8 },
	{ "radica_eu3a14", ELAN_EU3A14, 0x400000, false, false, false, false, 0, 0, 0x14, CLOCK_NTSC2 },
	{ "radica_eu3a14p", ELAN_EU3A14, 0x400000, true, false, false, false, 0, 0, 0x14, CLOCK_NTSC2 },
	{ "radica_eu3a14_altrambase", ELAN_EU3A14, 0x400000, false, false, false, false, 0, 0x800, 0x14, CLOCK_NTSC2 },
	{ "radica_eu3a14p_altrambase", ELAN_EU3A14, 0x400000, true, false, false, false, 0, 0x800, 0x14, CLOCK_NTSC2 },
	{ "radica_eu3a14_altrambase_bb3", ELAN_EU3A14, 0x400000, false, false, true, false, 0, 0x800, 0x14, CLOCK_NTSC2 },
	{ "radica_eu3a14p_altrambase_bb3", ELAN_EU3A14, 0x400000, true, false, true, false, 0, 0x800, 0x14, CLOCK_NTSC2 },
	{ "radica_eu3a14_altrambase_adc", ELAN_EU3A14, 0x400000, false, false, false, true, 0, 0x800, 0x14, CLOCK_NTSC2 },
	{ "radica_eu3a14_altspritebase", ELAN_EU3A14, 0x800000, false, false, false, false, 0, 0, 0x04, CLOCK_NTSC2 },
	{ "radica_eu3a14_altspritebase_bat", ELAN_EU3A14, 0x800000, false, false, false, false, 0, 0, 0x0C, CLOCK_NTSC2 },
	{ "elan_ep3a19a", ELAN_EP3A19A, 0x200000, false, false, false, false, 0, 0, 0, CLOCK_NTSC8 },
	{ "elan_ep3a19a_1mb", ELAN_EP3A19A, 0x100000, false, false, false, false, 0, 0, 0, CLOCK_NTSC8 },
	// The 10-in-1's 26.6 MHz is MAME's, which one of its games needs not to crash
	{ "elan_ep3a19a_2mb_pal_fast", ELAN_EP3A19A, 0x200000, true, false, false, false, 0, 0, 0, 26601712.0 },
};

static uint32_t nextRandom(struct Elan* m) {
	uint32_t x = m->s.random;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return m->s.random = x;
}

// ---- The external bus ----

uint8_t elanExtRead(const struct Elan* m, uint32_t address) {
	address &= 0xFFFFFF;
	if ((m->extRamAt & 1) && (address & 0xFF0000) == 0x400000) {
		return m->s.extRam[0][address & 0xFFFF];
	}
	if ((m->extRamAt & 2) && (address & 0xFF0000) == 0x800000) {
		return m->s.extRam[1][address & 0xFFFF];
	}
	uint32_t const at = address & m->romMask;
	return at < m->romSize ? m->romCopy[at] : 0;
}

static void extWrite(struct Elan* m, uint32_t address, uint8_t v) {
	address &= 0xFFFFFF;
	if ((m->extRamAt & 1) && (address & 0xFF0000) == 0x400000) {
		m->s.extRam[0][address & 0xFFFF] = v;
	} else if ((m->extRamAt & 2) && (address & 0xFF0000) == 0x800000) {
		m->s.extRam[1][address & 0xFFFF] = v;
	}
}

// ---- Interrupts: each of 16 levels sends the CPU through the NMI to its slot at 0xFFB0 + 4n ----

static void raise(struct Elan* m, unsigned level) {
	unsigned const mask = (unsigned) m->s.sys[7] << 8 | m->s.sys[8];
	if (mask >> level & 1) {
		m->s.vector = (uint16_t) (0xFFB0 + 4 * level);
		m->s.cpu.nmi = true;
	}
}

// ---- Ports ----

// The light gun: where the beam passed it, in pixels and lines past the picture's corner
enum { GUN_LEFT = 24, GUN_TOP = 24 };

static uint8_t gunRead(const struct Elan* m, unsigned axis) {
	int const v = axis ? GUN_TOP + 112 + m->stick[1] * 112 / 32768 : GUN_LEFT + 128 + m->stick[0] * 128 / 32768;
	return (uint8_t) (v > 255 ? 255 : v);
}

// ---- Controllers that send messages (docs/notes/elan.md, 5.4) ----

// What one is sending, in system registers the chips don't have: its buttons already down, its bits, top first, how many
// are left, the ticks to the next change, and the flags below
#define sendHeld(s) ((s)->sys[0x18])
#define sendBits(s) (&(s)->sys[0x19])
#define sendLeft(s) ((s)->sys[0x1C])
#define sendWait(s) ((s)->sys[0x1D])
#define sendFlags(s) ((s)->sys[0x1E])
// Whether the second timer's tick, halfway between the first's, is still to come
#define secondTimer(s) ((s)->sys[0x1F])
enum { SEND_LINE = 1, SEND_HALF = 2, SEND_ASKED = 4 };
enum { GLOVE_SHORT = 2, GLOVE_LONG = 6, HANDSET_HELD = 2 };

static void sendStart(struct ElanState* s, uint32_t bits, unsigned count) {
	bits <<= 24 - count;
	for (unsigned i = 0; i < 3; i++) {
		sendBits(s)[i] = (uint8_t) (bits >> (16 - 8 * i));
	}
	sendLeft(s) = (uint8_t) count;
	sendWait(s) = 0;
	sendFlags(s) &= (uint8_t) ~SEND_HALF;
}

static bool sendBit(const struct ElanState* s) {
	return sendBits(s)[0] & 0x80;
}

static void sendNext(struct ElanState* s) {
	uint32_t const bits = ((uint32_t) sendBits(s)[0] << 16 | (uint32_t) sendBits(s)[1] << 8 | sendBits(s)[2]) << 1;
	for (unsigned i = 0; i < 3; i++) {
		sendBits(s)[i] = (uint8_t) (bits >> (16 - 8 * i));
	}
	sendLeft(s)--;
}

// The gloves' wire changes level at each bit's end, and in a 1's middle too, which takes two short waits to a 0's long
static void glovesTicked(struct ElanState* s) {
	if (sendWait(s) && --sendWait(s)) {
		return;
	}
	if (!sendWait(s) && !(sendFlags(s) & SEND_ASKED)) {
		return;
	}
	sendFlags(s) ^= SEND_LINE;
	if (!sendLeft(s)) {
		sendFlags(s) &= (uint8_t) ~SEND_ASKED;
	} else if (!sendBit(s)) {
		sendWait(s) = GLOVE_LONG;
		sendNext(s);
	} else {
		sendWait(s) = GLOVE_SHORT;
		if (sendFlags(s) & SEND_HALF) {
			sendNext(s);
		}
		sendFlags(s) ^= SEND_HALF;
	}
}

// A handset sends its byte while the console holds port B's line 0 up: a bit at each change of its clock
static void handsetTicked(struct ElanState* s) {
	if (!sendLeft(s) || !(s->gpioOut[1] & 1)) {
		return;
	}
	if (!(sendFlags(s) & SEND_ASKED)) {
		sendFlags(s) |= SEND_ASKED;
		sendWait(s) = HANDSET_HELD;
	} else if (!--sendWait(s)) {
		sendWait(s) = HANDSET_HELD;
		sendNext(s);
		if (!sendLeft(s)) {
			sendFlags(s) &= (uint8_t) ~SEND_ASKED;
		}
	}
}

static uint8_t handsetLines(const struct ElanState* s) {
	bool const sending = sendLeft(s) && (sendFlags(s) & SEND_ASKED);
	return (uint8_t) (sending ? (sendLeft(s) & 1 ? 0 : 1) | (sendBit(s) ? 2 : 0) : 0);
}

// A chip on port C that reads the pad and proves itself (docs/notes/elan.md, 5.4). The console clocks a word out to it
// and its answer in, low bit first: the top six bits come from the word before, the low ten are buttons. What it
// keeps: that word, the one coming in, how many bits of it there are, and the clock's level
#define lockBefore(s) (&(s)->sys[0x19])
#define lockWord(s) (&(s)->sys[0x1B])
#define lockBits(s) ((s)->sys[0x1D])
#define lockClock(s) ((s)->sys[0x1E])

static void lockWritten(struct ElanState* s) {
	uint8_t const out = s->gpioOut[2];
	bool const clock = out & 1, fell = lockClock(s) && !clock;
	lockClock(s) = clock;
	if (!(out & 8)) {
		lockBefore(s)[0] = lockBefore(s)[1] = lockBits(s) = 0;
	} else if (fell) {
		if (lockBits(s) == 16) {
			memcpy(lockBefore(s), lockWord(s), 2);
			lockBits(s) = 0;
		}
		uint8_t* const byte = &lockWord(s)[lockBits(s) / 8];
		uint8_t const bit = (uint8_t) (1u << lockBits(s) % 8);
		*byte = (uint8_t) ((*byte & ~bit) | (out & 2 ? bit : 0));
		lockBits(s)++;
	}
}

static uint8_t lockLine(const struct Elan* m) {
	static uint16_t const order[8] = { PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, PLUG_A, PLUG_B, PLUG_START, PLUG_SELECT };
	const struct ElanState* const s = &m->s;
	unsigned answer = (((lockBefore(s)[0] + 0x49u) ^ lockBefore(s)[1]) & 0xFC) << 8;
	for (unsigned i = 0; i < 8 && m->lockPad; i++) {
		answer |= (m->buttons & order[i]) ? 1u << i : 0;
	}
	return lockBits(s) ? answer >> (lockBits(s) - 1) & 1 : 0;
}

static void controllerPressed(struct Elan* m, uint16_t buttons) {
	// Gloves: both hands, the right, the left, and the hands at rest, then the second player's; a byte of the move twice
	static uint16_t const gloves[8] = { PLUG_X, PLUG_Y, PLUG_A, PLUG_B, PLUG_SELECT, PLUG_START, PLUG_R, PLUG_L };
	static uint8_t const moves[8] = { 0x8, 0x9, 0xA, 0xB, 0x4, 0x5, 0x6, 0x7 };
	// The quiz handset: answers 1 to 5, then back, on and enter
	static uint16_t const handset[8] = {
		PLUG_A, PLUG_B, PLUG_X, PLUG_Y, PLUG_L, PLUG_UP | PLUG_LEFT, PLUG_DOWN | PLUG_RIGHT, PLUG_START
	};
	struct ElanState* const s = &m->s;
	if (m->controller != ELAN_GLOVES && m->controller != ELAN_HANDSET) {
		return;
	}
	uint8_t const before = sendHeld(s);
	sendHeld(s) = 0;
	for (unsigned i = 0; i < 8; i++) {
		bool const down = buttons & (m->controller == ELAN_GLOVES ? gloves : handset)[i], pressed = down && !(before >> i & 1);
		sendHeld(s) |= (uint8_t) (down << i);
		if (m->controller == ELAN_GLOVES && pressed && !(sendFlags(s) & SEND_ASKED)) {
			unsigned const v = moves[i];
			sendStart(s, 0xFFD000u | v << 8 | v << 4 | (2 * v & 15), 24);
			sendFlags(s) |= SEND_ASKED;
		} else if (m->controller == ELAN_HANDSET && pressed && !sendLeft(s)) {
			sendStart(s, i << 2 | 2, 8);
		}
	}
}

static uint8_t portRead(struct Elan* m, unsigned port) {
	const struct PlugPorts* const p = m->ports;
	uint8_t v = (uint8_t) p->idle[port];
	for (unsigned n = 0; n < 12; n++) {
		if ((m->buttons >> n & 1) && p->port[n] == port) {
			v ^= (uint8_t) p->mask[n];
		}
	}
	if (m->gun && port == 1) {
		v ^= 1; // the trigger's line rests high
	}
	if (m->controller == ELAN_GLOVES && port == 1) {
		v = (uint8_t) ((v & ~4) | (sendFlags(&m->s) & SEND_LINE ? 4 : 0));
	} else if (m->controller == ELAN_HANDSET && port == 0) {
		v = (uint8_t) ((v & ~3) | handsetLines(&m->s));
	}
	if (port == 2 && m->controller == ELAN_LOCK) {
		// Its outputs, those with the direction bit clear, read back
		uint8_t const in = m->s.gpioDir[2];
		v = (uint8_t) ((m->s.gpioOut[2] & ~in) | (((v & ~4) | lockLine(m) << 2) & in));
	}
	return v;
}

// ---- Sound: six channels of 4-bit ADPCM at 8 kHz ----

static int16_t adpcmStep(unsigned index) {
	// 16 x 1.1^index, as the OKI chips' table rounds it
	static int16_t table[49];
	if (!table[0]) {
		double v = 16;
		for (unsigned n = 0; n < 49; n++) {
			table[n] = (int16_t) v;
			v *= 1.1;
		}
	}
	return table[index];
}

static void soundSample(struct Elan* m) {
	struct ElanState* const s = &m->s;
	int32_t sum = 0;
	for (unsigned c = 0; c < 6; c++) {
		if (s->soundStopped >> c & 1) {
			continue;
		}
		struct ElanChannel* const ch = &s->channel[c];
		uint32_t const start = s->sound[3 * c] | s->sound[3 * c + 1] << 8 | (uint32_t) s->sound[3 * c + 2] << 16;
		uint32_t const length = s->sound[0x12 + 3 * c] | s->sound[0x13 + 3 * c] << 8 |
		                        (uint32_t) s->sound[0x14 + 3 * c] << 16;
		uint8_t const byte = elanExtRead(m, start + ch->pos / 2);
		unsigned const nibble = ch->pos & 1 ? byte & 15 : byte >> 4;
		int const step = adpcmStep(ch->step);
		int diff = step / 8;
		if (nibble & 4) {
			diff += step;
		}
		if (nibble & 2) {
			diff += step / 2;
		}
		if (nibble & 1) {
			diff += step / 4;
		}
		int signal = ch->signal + (nibble & 8 ? -diff : diff);
		signal = signal < -2048 ? -2048 : signal > 2047 ? 2047 : signal;
		ch->signal = (int16_t) signal;
		static const int8_t moves[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
		int index = ch->step + moves[nibble & 7];
		ch->step = (uint8_t) (index < 0 ? 0 : index > 48 ? 48 : index);
		unsigned const volume = c < 4 ? s->sound[0x26] >> (2 * c) & 3 : s->sound[0x27] >> (2 * (c - 4)) & 3;
		sum += signal * 16 * (int) volume / 3;
		if (++ch->pos >= length * 2) {
			ch->pos = 0;
			ch->signal = 0;
			ch->step = 0;
			s->soundStopped |= (uint8_t) (1 << c);
			// Only the EU3A14 is known to take the channel's end as an interrupt
			if (m->chip == ELAN_EU3A14 && (s->sound[0x29] >> c & 1)) {
				raise(m, 2 + c);
			}
		}
	}
	sum /= 3;
	// The decoded sound wanders well off zero, so it goes out through a coupling capacitor, as a board's
	// amplifier takes it: a high-pass about 6 Hz, in fixed point so a state replays exactly
	s->dcOut = (int32_t) (((int64_t) s->dcOut * 65209) >> 16) + (sum - s->dcIn) * 65536;
	s->dcIn = sum;
	int32_t const filtered = s->dcOut / 65536;
	int16_t const out = (int16_t) (filtered < -32768 ? -32768 : filtered > 32767 ? 32767 : filtered);
	if (m->sound && m->soundFrames < m->soundMax) {
		m->sound[2 * m->soundFrames] = out;
		m->sound[2 * m->soundFrames + 1] = out;
		m->soundFrames++;
	}
}

static void soundWrite(struct Elan* m, unsigned r, uint8_t v) {
	struct ElanState* const s = &m->s;
	if (r == 0x28 || r >= 0x2A) {
		return;
	}
	s->sound[r] = v;
	if (r == 0x25) {
		// A stopped channel with something to play starts; a playing one plays on
		for (unsigned c = 0; c < 6; c++) {
			uint32_t const length = s->sound[0x12 + 3 * c] | s->sound[0x13 + 3 * c] << 8 |
			                        (uint32_t) s->sound[0x14 + 3 * c] << 16;
			if ((v >> c & 1) && (s->soundStopped >> c & 1) && length) {
				s->channel[c] = (struct ElanChannel) { 0 };
				s->soundStopped &= (uint8_t) ~(1 << c);
			}
		}
	}
}

// ---- The CPU's bus ----

static uint8_t cpuRead(struct Elan* m, uint16_t a);
static void cpuWrite(struct Elan* m, uint16_t a, uint8_t v);

static void dma(struct Elan* m, uint32_t source, uint16_t dest, uint32_t length) {
	for (uint32_t n = 0; n < length; n++) {
		cpuWrite(m, (uint16_t) (dest + n), elanExtRead(m, source + n));
	}
}

static bool chip05Video(const struct Elan* m) {
	return m->chip != ELAN_EU3A14;
}

static uint8_t sysRead(struct Elan* m, unsigned r) {
	struct ElanState* const s = &m->s;
	if (m->chip == ELAN_EP3A19A) {
		return r == 0x0C ? (uint8_t) s->bank : r >= 0x0D && r < 0x14 ? s->sys[r] : 0;
	}
	switch (r) {
	case 0x03: case 0x09: return (uint8_t) nextRandom(m);
	case 0x0B: return m->pal ? 0x00 : 0xFF;
	case 0x02: case 0x05: case 0x0E: return 0;
	case 0x16: case 0x18: return 0;
	default: return r < 0x18 ? s->sys[r] : 0;
	}
}

static void sysWrite(struct Elan* m, unsigned r, uint8_t v) {
	struct ElanState* const s = &m->s;
	if (m->chip == ELAN_EP3A19A) {
		if (r == 0x0C) {
			s->bank = v;
		} else if (r >= 0x0D && r < 0x14) {
			s->sys[r] = v;
		} else if (r == 0x14 && v) {
			uint32_t source = s->sys[0x0D] | s->sys[0x0E] << 8 | (uint32_t) s->sys[0x0F] << 16;
			uint16_t dest = (uint16_t) (s->sys[0x10] | s->sys[0x11] << 8);
			uint16_t const length = (uint16_t) (s->sys[0x12] | s->sys[0x13] << 8);
			dma(m, source, dest, length);
			// This chip's registers move on past the copy
			source += length;
			dest = (uint16_t) (dest + length);
			s->sys[0x0D] = (uint8_t) source;
			s->sys[0x0E] = (uint8_t) (source >> 8);
			s->sys[0x0F] = (uint8_t) (source >> 16);
			s->sys[0x10] = (uint8_t) dest;
			s->sys[0x11] = (uint8_t) (dest >> 8);
			s->sys[0x12] = s->sys[0x13] = 0;
		}
		return;
	}
	if (r >= 0x19 || r == 0x02 || r == 0x05 || r == 0x09 || r == 0x0E) {
		return;
	}
	if (m->chip != ELAN_EU3A14 && r >= 0x17) {
		return;
	}
	if (r != 0x18) { // it only starts a copy, and its place has the controllers' sendHeld
		s->sys[r] = v;
	}
	if (r == 0x0C) {
		s->bank = (uint16_t) (v << 8 | s->sys[0x0D]);
	} else if (r == 0x0D && m->chip == ELAN_EU3A13) {
		s->bank = (uint16_t) (s->sys[0x0C] << 8 | v);
	} else if (r == 0x16 && m->chip != ELAN_EU3A14 && v) {
		dma(m, s->sys[0x0F] | s->sys[0x10] << 8 | (uint32_t) s->sys[0x11] << 16,
		    (uint16_t) (s->sys[0x12] | s->sys[0x13] << 8), (uint32_t) (s->sys[0x14] | s->sys[0x15] << 8));
	} else if (r == 0x18 && m->chip == ELAN_EU3A14 && v == 0x08) {
		dma(m, s->sys[0x0F] | s->sys[0x10] << 8 | (uint32_t) s->sys[0x11] << 16,
		    (uint16_t) (s->sys[0x12] | s->sys[0x13] << 8),
		    s->sys[0x15] | s->sys[0x16] << 8 | (uint32_t) s->sys[0x17] << 16);
	}
}

static uint8_t cpuRead(struct Elan* m, uint16_t a) {
	struct ElanState* const s = &m->s;
	if (a < 0x4000) {
		return s->ram[a];
	}
	if (a >= 0xE000) {
		if (a == 0xFFFA || a == 0xFFFB) {
			uint16_t const vector = m->chip == ELAN_EP3A19A ? 0xFFD4 : s->vector;
			return (uint8_t) (a == 0xFFFA ? vector : vector >> 8);
		}
		// The fixed window: the EU3A05's at 0x3F8000, the later chips' at the bus's start
		uint32_t const base = m->chip == ELAN_EU3A05 ? 0x3F8000 : 0;
		return elanExtRead(m, base + (a - 0xE000u));
	}
	if (a >= 0x6000) {
		return elanExtRead(m, (uint32_t) s->bank * 0x8000 + (a - 0x6000u));
	}
	unsigned const paletteEnd = m->chip == ELAN_EU3A14 ? 0x4C00 : 0x4A00;
	if (a >= 0x4800 && a < paletteEnd) {
		return s->palette[a - 0x4800];
	}
	if (a >= 0x5000 && a < 0x5020) {
		return sysRead(m, a - 0x5000u);
	}
	if (chip05Video(m) && a >= 0x5020 && a < 0x5039) {
		return s->video[a - 0x5020];
	}
	if (m->gun && (a == 0x5176 || a == 0x5177)) {
		return gunRead(m, a & 1);
	}
	if (m->chip == ELAN_EU3A14 && a >= 0x5100 && a < 0x5180) {
		return s->video[a - 0x5100];
	}
	if (a >= 0x5040 && a < 0x5046) {
		if (a & 1) {
			return portRead(m, (a - 0x5040u) >> 1);
		}
		return m->chip == ELAN_EU3A14 ? 0 : s->gpioDir[(a - 0x5040u) >> 1];
	}
	if (a >= 0x5060 && a < 0x506E && (m->chip == ELAN_EU3A05 || m->chip == ELAN_EU3A13)) {
		return s->adcRam[a - 0x5060];
	}
	if (a >= 0x5080 && a < 0x50C0) {
		unsigned const r = a - 0x5080u;
		if (r == 0x28) {
			return s->soundStopped | 0xC0;
		}
		return r < 0x2A ? s->sound[r] : 0;
	}
	return 0;
}

static void cpuWrite(struct Elan* m, uint16_t a, uint8_t v) {
	struct ElanState* const s = &m->s;
	if (a < 0x4000) {
		s->ram[a] = v;
	} else if (a >= 0x6000 && a < 0xE000) {
		extWrite(m, (uint32_t) s->bank * 0x8000 + (a - 0x6000u), v);
	} else if (a >= 0x4800 && a < (m->chip == ELAN_EU3A14 ? 0x4C00 : 0x4A00)) {
		s->palette[a - 0x4800] = v;
		elanPaletteEntry(m, (a - 0x4800u) >> 1);
	} else if (a >= 0x5000 && a < 0x5020) {
		sysWrite(m, a - 0x5000u, v);
	} else if (chip05Video(m) && a >= 0x5020 && a < 0x5039) {
		s->video[a - 0x5020] = v;
	} else if (m->chip == ELAN_EU3A14 && a >= 0x5100 && a < 0x5180) {
		s->video[a - 0x5100] = v;
	} else if (a >= 0x5040 && a < 0x5046) {
		unsigned const port = (a - 0x5040u) >> 1;
		if (a & 1) {
			s->gpioOut[port] = v;
			if (port == 2 && m->controller == ELAN_LOCK) {
				lockWritten(s);
			}
		} else {
			s->gpioDir[port] = v;
		}
	} else if (a >= 0x5060 && a < 0x506E && (m->chip == ELAN_EU3A05 || m->chip == ELAN_EU3A13)) {
		s->adcRam[a - 0x5060] = v;
	} else if (a >= 0x5080 && a < 0x50C0) {
		soundWrite(m, a - 0x5080u, v);
	}
}

// Each bus access is one CPU cycle
static inline uint8_t busRead(struct Elan* m, uint16_t a) {
	m->s.cycles++;
	return cpuRead(m, a);
}

static inline void busWrite(struct Elan* m, uint16_t a, uint8_t v) {
	m->s.cycles++;
	cpuWrite(m, a, v);
}

#define M6502_BUS struct Elan
#define M6502_RD(m, a) busRead(m, a)
#define M6502_WR(m, a, v) busWrite(m, a, v)
#define M6502_NAME(x) elanCpu##x
#include "../../arqulators/cpu/m6502/m6502.inc"
#undef M6502_NAME
#undef M6502_RD
#undef M6502_WR
#undef M6502_BUS

// ---- The machine ----

static void tvbgSwap(uint8_t* rom, uint32_t size) {
	// The board game sets' data lines cross: each decoded bit comes from this raw bit
	static const uint8_t from[8] = { 4, 1, 3, 2, 0, 7, 5, 6 };
	for (uint32_t n = 0; n < size; n++) {
		uint8_t const raw = rom[n];
		uint8_t v = 0;
		for (unsigned b = 0; b < 8; b++) {
			v |= (uint8_t) ((raw >> from[b] & 1) << b);
		}
		rom[n] = v;
	}
}

bool elanInit(struct Elan* m, const uint8_t* rom, uint32_t size, uint32_t machine, uint32_t init,
              uint32_t portsName, const struct PlugPorts* ports) {
	memset(m, 0, sizeof *m);
	const struct ElanBoard* board = &boards[0];
	for (size_t n = 0; n < sizeof boards / sizeof *boards; n++) {
		if (plugNameCrc(boards[n].name, strlen(boards[n].name)) == machine) {
			board = &boards[n];
		}
	}
	m->chip = board->chip;
	m->pal = board->pal;
	m->altTimer = board->altTimer;
	m->timerOff = board->timerOff;
	m->trackball = board->trackball;
	m->extRamAt = board->extRamAt;
	m->tileRamBase = board->tileRamBase;
	m->spriteListDefault = board->spriteList;
	m->clock = board->clock;
	m->fps = m->pal ? 50.0 : 60.0;
	m->ports = ports;
	m->romSize = size < board->romSpan ? size : board->romSpan;
	m->romMask = board->romSpan - 1;
	m->romCopy = malloc(m->romSize);
	if (!m->romCopy) {
		return false;
	}
	memcpy(m->romCopy, rom, m->romSize);
	m->rom = rom;
	// The board games' crossed lines
	if (init == plugNameCrc("init_tvbg", 9)) {
		tvbgSwap(m->romCopy, m->romSize);
	}
	m->controller = machine == plugNameCrc("elan_buzztime", 13) ? ELAN_HANDSET :
	                portsName == plugNameCrc("tsbuzz", 6) ? ELAN_GLOVES :
	                portsName == plugNameCrc("sudoku", 6) ? ELAN_LOCK : ELAN_PAD;
	m->lockPad = machine != plugNameCrc("elan_eu3a13_pal_2mb", 19); // the quiz unit's has the third and fourth players
	m->bothTimers = portsName == plugNameCrc("vjstarzd", 8);
	m->gun = portsName == plugNameCrc("radica_hnt3", 11);
	for (unsigned n = 0; n < 512; n++) {
		elanPaletteEntry(m, n);
	}
	return true;
}

void elanFree(struct Elan* m) {
	free(m->romCopy);
	m->romCopy = NULL;
}

void elanReset(struct Elan* m) {
	struct ElanState* const s = &m->s;
	memset(s, 0, sizeof *s);
	s->random = 0x2545F491;
	s->sys[0x0D] = 0x7F;
	s->bank = 0x7F;
	s->soundStopped = 0x3F;
	s->sound[0x26] = 0xFF;
	s->sound[0x27] = 0x0F;
	if (m->chip == ELAN_EU3A14) {
		s->video[0x50] = m->spriteListDefault;
	}
	for (unsigned n = 0; n < 512; n++) {
		elanPaletteEntry(m, n);
	}
	s->nextTimer = (uint64_t) (m->clock / 4096);
	// MAME starts S at 0x1FF before the reset sequence's three decrements; one program keeps its
	// playfield low in page 1 and would wipe its stack otherwise
	s->cpu.s = 0xFF;
	elanCpuReset(m, &s->cpu);
}

void elanButtons(struct Elan* m, uint16_t buttons, const int16_t* stick) {
	if (m->gun) {
		// A pulls the trigger, L is the safety, and Y and Start step through a menu
		unsigned const b = buttons;
		buttons = (uint16_t) ((b & ~(unsigned) (PLUG_A | PLUG_L | PLUG_Y | PLUG_START)) | (b & PLUG_A ? PLUG_L : 0) |
			(b & PLUG_L ? PLUG_Y : 0) | (b & PLUG_Y ? PLUG_START : 0) | (b & PLUG_START ? PLUG_A : 0));
	}
	controllerPressed(m, buttons);
	m->buttons = buttons;
	m->stick[0] = stick[0];
	m->stick[1] = stick[1];
}

size_t elanRunFrame(struct Elan* m, uint32_t* picture, int16_t* sound, size_t most) {
	struct ElanState* const s = &m->s;
	m->picture = picture;
	m->sound = sound;
	m->soundFrames = 0;
	m->soundMax = most;
	double const lineCycles = m->clock / m->fps / ELAN_LINES;
	uint64_t const timerPeriod = (uint64_t) (m->clock / 2048);
	uint32_t const cyclesPerSample = (uint32_t) m->clock;
	uint64_t const frameStart = s->cycles;
	for (unsigned line = 0; line < ELAN_LINES; line++) {
		if (line == ELAN_HEIGHT) {
			elanDrawFrame(m);
			if (m->chip == ELAN_EP3A19A) {
				s->cpu.nmi = true;
			} else {
				raise(m, 9);
			}
		}
		if (m->trackball && (line == 20 || line == 40)) {
			raise(m, line == 20 ? 12 : 13);
		}
		uint64_t const end = frameStart + (uint64_t) ((line + 1) * lineCycles);
		while (s->cycles < end) {
			uint64_t const before = s->cycles;
			elanCpuStep(m, &s->cpu);
			if (s->cycles == before) {
				s->cycles += 2; // a jammed CPU: time goes on
			}
			uint32_t const spent = (uint32_t) (s->cycles - before);
			if (s->cycles >= s->nextTimer) {
				s->nextTimer += timerPeriod;
				if (!m->timerOff && m->chip != ELAN_EP3A19A) {
					raise(m, m->altTimer ? 1 : 0);
				}
				if (m->controller == ELAN_GLOVES) {
					glovesTicked(s);
				} else if (m->controller == ELAN_HANDSET) {
					handsetTicked(s);
				}
				secondTimer(s) = true;
			} else if (m->bothTimers && secondTimer(s) && s->cycles >= s->nextTimer - timerPeriod / 2) {
				secondTimer(s) = false;
				raise(m, 1);
			}
			s->soundSub += spent * ELAN_SOUND_RATE;
			while (s->soundSub >= cyclesPerSample) {
				s->soundSub -= cyclesPerSample;
				soundSample(m);
			}
		}
	}
	return m->soundFrames;
}

void elanLoaded(struct Elan* m) {
	elanCpuLoaded(&m->s.cpu);
	for (unsigned n = 0; n < 512; n++) {
		elanPaletteEntry(m, n);
	}
}
