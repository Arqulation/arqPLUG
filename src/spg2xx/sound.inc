/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The SPG2xx's sound block, which the GPL16250 has too (at other addresses), for each machine that
// includes it. Define before including:
//   SOUND_NAME(x)        the public functions' names
//   SOUND_BUS            the machine's type
//   SOUND_STATE(m)       its struct SpgSound
//   SOUND_READ(m, a)     a word of its memory, as the sound block reads it
//   SOUND_OUT(m, l, r)   takes a stereo sample
//   SOUND_CHANNELS       16, or 32 for the GPL16250's
//   SOUND_HIGH(s, c)     optional: channel c's address bits above the 22 the registers hold, for a
//                        block with more memory (the SPG29x's); 0 if not defined
// and SOUND_API as static if the public functions are only for that file.

#ifndef SOUND_API
#define SOUND_API
#endif
#ifndef SOUND_CHANNELS
#define SOUND_CHANNELS 16
#endif

#ifndef SOUND_HIGH
#define SOUND_HIGH(s, c) 0u
#endif

#include <string.h>

// docs/notes/spg2xx.md has the registers. Channel registers are at 0x3000 + 16 * channel, phase
// registers at 0x3200 + 16 * channel, and the block's own registers at 0x3400.

enum {
	R_WAVE, R_MODE, R_LOOP, R_PAN_VOLUME, R_ENVELOPE0, R_ENVELOPE_DATA, R_ENVELOPE1, R_ENVELOPE_HIGH,
	R_ENVELOPE_ADDR, R_PREVIOUS, R_ENVELOPE_LOOP, R_DATA, R_ADPCM_SELECT = 0x0D,
};

enum { P_PHASE_HIGH, P_PHASE = 4 };

enum {
	C_ENABLE, C_VOLUME, C_FIQ_ENABLE, C_FIQ_STATUS, C_BEAT_BASE, C_BEAT, C_ENVELOPE_CLOCK0,
	C_ENVELOPE_CLOCK0_HIGH, C_ENVELOPE_CLOCK1, C_ENVELOPE_CLOCK1_HIGH, C_RAMP_DOWN, C_STOP, C_ZERO_CROSS,
	C_CONTROL, C_COMPRESS, C_STATUS, C_WAVE_IN_L, C_WAVE_IN_R, C_WAVE_OUT_L, C_WAVE_OUT_R, C_REPEAT,
	C_ENVELOPE_MODE, C_TONE_RELEASE, C_ENVELOPE_IRQ, C_PITCH_BEND,
};

enum {
	MODE_ADPCM = 0x8000, MODE_16BIT = 0x4000,
	TONE_SOFTWARE = 0, TONE_ONE_SHOT = 1,
	BEAT_ENABLE = 0x8000, BEAT_STATUS = 0x4000, BEAT_COUNT = 0x3FFF,
	CONTROL_NO_INTERPOLATION = 0x0200,
	ADPCM36 = 0x8000,
	ADPCM36_LAST = 0x4000,
	ONE_SAMPLE = 1 << 17,
};

#define REG(s, c, r) ((s)->channel[(c) << 4 | (r)])
// A channel's bit in a block register: channels 16-31 have their own copies of those 0x20 on (MAME's names
// for the GPL16250's registers)
#define CTL(s, r, c) ((s)->control[(r) + ((c) >> 4 << 5)])
#define BIT(c) ((uint16_t) (1u << ((c) & 15)))

static uint32_t waveAddr(const struct SpgSound* s, unsigned c) {
	return (uint32_t) (SOUND_HIGH(s, c)) << 22 | (uint32_t) (REG(s, c, R_MODE) & 0x3F) << 16 | REG(s, c, R_WAVE);
}

static void setWaveAddr(struct SpgSound* s, unsigned c, uint32_t a) {
	REG(s, c, R_MODE) = (uint16_t) ((REG(s, c, R_MODE) & ~0x3F) | (a >> 16 & 0x3F));
	REG(s, c, R_WAVE) = (uint16_t) a;
}

static uint32_t loopAddr(const struct SpgSound* s, unsigned c) {
	return (uint32_t) (SOUND_HIGH(s, c)) << 22 | (uint32_t) (REG(s, c, R_MODE) >> 6 & 0x3F) << 16 | REG(s, c, R_LOOP);
}

static uint32_t envelopeAddr(const struct SpgSound* s, unsigned c) {
	return (uint32_t) (SOUND_HIGH(s, c)) << 22 | (uint32_t) (REG(s, c, R_ENVELOPE_HIGH) & 0x3F) << 16 | REG(s, c, R_ENVELOPE_ADDR);
}

static unsigned toneMode(const struct SpgSound* s, unsigned c) {
	return REG(s, c, R_MODE) >> 12 & 3;
}

// The SPG110's channels always play 16-bit samples, and take their phase from register 0x0E
enum { R_SPG110_PHASE = 0x0E };

static bool adpcm36(const struct SpgSound* s, unsigned c) {
	return !s->spg110 && (REG(s, c, R_ADPCM_SELECT) & ADPCM36);
}

static bool adpcm(const struct SpgSound* s, unsigned c) {
	return !s->spg110 && (REG(s, c, R_MODE) & MODE_ADPCM);
}

static bool wide(const struct SpgSound* s, unsigned c) {
	return s->spg110 || (REG(s, c, R_MODE) & MODE_16BIT);
}

static unsigned edd(const struct SpgSound* s, unsigned c) {
	return REG(s, c, R_ENVELOPE_DATA) & 0x7F;
}

static void setEdd(struct SpgSound* s, unsigned c, unsigned v) {
	REG(s, c, R_ENVELOPE_DATA) = (uint16_t) ((REG(s, c, R_ENVELOPE_DATA) & ~0x7F) | (v & 0x7F));
}

static void setEnvelopeCount(struct SpgSound* s, unsigned c, unsigned v) {
	REG(s, c, R_ENVELOPE_DATA) = (uint16_t) (edd(s, c) | (v & 0xFF) << 8);
}

// Samples between envelope steps, by the channel's 4-bit clock
static uint32_t envelopeFrames(const struct SpgSound* s, unsigned c) {
	static const uint16_t frames[16] = { 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 8192, 8192,
		                                 8192, 8192 };
	static const uint8_t regs[4] = { C_ENVELOPE_CLOCK0, C_ENVELOPE_CLOCK0_HIGH, C_ENVELOPE_CLOCK1,
		                             C_ENVELOPE_CLOCK1_HIGH };
	return frames[CTL(s, regs[(c & 15) >> 2], c) >> (4 * (c & 3)) & 15];
}

// Samples between ramp-down steps, by the channel's 3-bit ramp clock
static uint32_t rampFrames(const struct SpgSound* s, unsigned c) {
	static const uint32_t frames[8] = { 13 * 4, 13 * 16, 13 * 64, 13 * 256, 13 * 1024, 13 * 4096, 13 * 8192,
		                                13 * 8192 };
	return frames[s->phase[c << 4 | 3] & 7];
}

static void start(struct SpgSound* s, unsigned c) {
	struct SpgVoice* const v = &s->voice[c];
	v->fiq = (CTL(s, C_FIQ_ENABLE, c) & BIT(c)) != 0;
	CTL(s, C_STATUS, c) |= BIT(c);
	v->envelopeAddr = envelopeAddr(s, c);
	setEnvelopeCount(s, c, REG(s, c, R_ENVELOPE1) & 0xFF);
	v->imaSignal = 0;
	v->imaIndex = 0;
	v->shift = 0;
	if (adpcm36(s, c)) {
		v->header = 0;
		v->remaining = 0;
		v->previous = 0;
	}
}

static void stop(struct SpgSound* s, unsigned c) {
	uint16_t const bit = BIT(c);
	CTL(s, C_STATUS, c) &= (uint16_t) ~bit;
	REG(s, c, R_MODE) &= (uint16_t) ~MODE_ADPCM;
	CTL(s, C_TONE_RELEASE, c) &= (uint16_t) ~bit;
	CTL(s, C_RAMP_DOWN, c) &= (uint16_t) ~bit;
	s->voice[c].fiq = false;
}

// A channel that ends by itself is marked stopped, so it stays off until the program clears the mark
static void end(struct SpgSound* s, unsigned c) {
	CTL(s, C_STOP, c) |= BIT(c);
	stop(s, c);
}

static int16_t ima(struct SpgVoice* v, unsigned nibble) {
	static const uint16_t steps[89] = {
		7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
		31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
		130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
		544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
		2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
		9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
	};
	static const int8_t moves[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
	int const step = steps[v->imaIndex];
	int delta = step >> 3;
	delta += (nibble & 1) ? step >> 2 : 0;
	delta += (nibble & 2) ? step >> 1 : 0;
	delta += (nibble & 4) ? step : 0;
	int signal = v->imaSignal + ((nibble & 8) ? -delta : delta);
	v->imaSignal = (int16_t) (signal < -32768 ? -32768 : signal > 32767 ? 32767 : signal);
	int const index = v->imaIndex + moves[nibble & 7];
	v->imaIndex = (uint8_t) (index < 0 ? 0 : index > 88 ? 88 : index);
	return v->imaSignal;
}

// 3.6-bit ADPCM: each block's header word gives a shift (bits 0-3) and a predictor (bits 4-9, signed)
// The last block's header has bit 14 set, and how many pairs of samples it holds, less one, in bits 10-13;
// FFFF in the data is ordinary, and what follows the last sample is filled with it.
// Joined clips have such a block, full, in the middle, with no FFFF after it: they play on.
static int16_t adpcm36Nibble(struct SpgVoice* v, unsigned nibble) {
	int const shift = v->header & 15;
	int filter = v->header >> 4 & 0x3F;
	filter -= (filter & 0x20) ? 0x40 : 0;
	int const sample = (int16_t) (nibble << 12) >> shift;
	int16_t const out = (int16_t) (sample + ((v->previous * filter + 32) >> 12));
	v->previous = out;
	return out;
}

static void loop(struct SpgSound* s, unsigned c) {
	setWaveAddr(s, c, loopAddr(s, c));
	s->voice[c].shift = 0;
}

// The channel's next sample into its data register (offset-binary); false when it ends
static bool fetch(SOUND_BUS* m, unsigned c) {
	struct SpgSound* const s = SOUND_STATE(m);
	struct SpgVoice* const v = &s->voice[c];
	REG(s, c, R_PREVIOUS) = REG(s, c, R_DATA);
	unsigned const tone = toneMode(s, c);
	bool is36 = adpcm36(s, c);
	if (is36 && tone != TONE_SOFTWARE) {
		unsigned const played = (8u - v->remaining) * 4 + v->shift / 4u, last = ((v->header >> 10 & 15u) + 1) * 2;
		if ((v->header & ADPCM36_LAST) && played >= last &&
		    (v->remaining || SOUND_READ(m, waveAddr(s, c)) == 0xFFFF)) {
			if (tone == TONE_ONE_SHOT) {
				end(s, c);
				return false;
			}
			// A loop plays on as PCM
			loop(s, c);
			REG(s, c, R_ADPCM_SELECT) &= (uint16_t) ~ADPCM36;
			REG(s, c, R_MODE) &= (uint16_t) ~MODE_ADPCM;
			v->header = 0;
			v->remaining = 0;
			is36 = false;
		} else if (v->remaining == 0) {
			v->header = SOUND_READ(m, waveAddr(s, c));
			v->remaining = 8;
			setWaveAddr(s, c, waveAddr(s, c) + 1);
		}
	}
	uint16_t raw = tone != TONE_SOFTWARE ? SOUND_READ(m, waveAddr(s, c)) : REG(s, c, R_DATA);
	if (adpcm(s, c) || is36) {
		if (tone != TONE_SOFTWARE && raw == 0xFFFF && !is36) {
			if (tone == TONE_ONE_SHOT) {
				end(s, c);
				return false;
			}
			// A loop plays on as PCM
			loop(s, c);
			REG(s, c, R_MODE) &= (uint16_t) ~MODE_ADPCM;
		} else {
			unsigned const nibble = raw >> v->shift & 15;
			int16_t const out = is36 ? adpcm36Nibble(v, nibble) : ima(v, nibble);
			REG(s, c, R_DATA) = (uint16_t) out ^ 0x8000;
		}
	} else if (wide(s, c)) {
		if (tone != TONE_SOFTWARE && raw == 0xFFFF) {
			if (tone == TONE_ONE_SHOT) {
				end(s, c);
				return false;
			}
			loop(s, c);
		} else {
			REG(s, c, R_DATA) = raw;
		}
	} else if (tone != TONE_SOFTWARE) {
		// 8-bit: the low byte first, each byte doubled to 16 bits; 0xFF ends the sample
		raw = v->shift ? (raw & 0xFF00) : (uint16_t) (raw << 8);
		raw |= raw >> 8;
		if (raw == 0xFFFF) {
			if (tone == TONE_ONE_SHOT) {
				end(s, c);
				return false;
			}
			loop(s, c);
		} else {
			REG(s, c, R_DATA) = raw;
		}
	}
	return true;
}

// Steps the channel by its phase; false when it ends
static bool advance(SOUND_BUS* m, unsigned c) {
	struct SpgSound* const s = SOUND_STATE(m);
	struct SpgVoice* const v = &s->voice[c];
	v->accum += s->spg110 ? REG(s, c, R_SPG110_PHASE)
	                      : (uint32_t) (s->phase[c << 4 | P_PHASE_HIGH] & 7) << 16 | s->phase[c << 4 | P_PHASE];
	while (v->accum >= ONE_SAMPLE) {
		v->accum -= ONE_SAMPLE;
		if (!fetch(m, c)) {
			return false;
		}
		if (v->fiq) {
			CTL(s, C_FIQ_STATUS, c) |= BIT(c);
		}
		unsigned const bits = adpcm(s, c) || adpcm36(s, c) ? 4 : wide(s, c) ? 16 : 8;
		v->shift = (uint8_t) (v->shift + bits);
		if (v->shift >= 16) {
			v->shift = 0;
			setWaveAddr(s, c, waveAddr(s, c) + 1);
			if (bits == 4 && adpcm36(s, c) && v->remaining) {
				v->remaining--;
			}
		}
	}
	return true;
}

static void rampStep(struct SpgSound* s, unsigned c) {
	unsigned const now = edd(s, c), down = REG(s, c, R_ENVELOPE_LOOP) >> 9;
	if (now > down) {
		setEdd(s, c, now - down);
		s->voice[c].rampFrames = rampFrames(s, c);
	} else {
		end(s, c);
	}
}

// One envelope step: counts down the channel's count, then moves its level toward the target, and at
// the target loads the next pair of envelope words from memory
static void envelopeStep(SOUND_BUS* m, unsigned c) {
	struct SpgSound* const s = SOUND_STATE(m);
	struct SpgVoice* const v = &s->voice[c];
	unsigned count = REG(s, c, R_ENVELOPE_DATA) >> 8;
	if (count > 0) {
		setEnvelopeCount(s, c, --count);
	}
	if (count != 0) {
		return;
	}
	unsigned const e0 = REG(s, c, R_ENVELOPE0), target = e0 >> 8 & 0x7F, inc = e0 & 0x7F;
	int level = (int) edd(s, c);
	if (level != (int) target) {
		if (e0 & 0x80) {
			level -= (int) inc;
			level = level < 0 ? 0 : level < (int) target ? (int) target : level;
			if (level == 0) {
				end(s, c);
				return;
			}
		} else {
			level += (int) inc;
			level = level > (int) target ? (int) target : level;
		}
	}
	if (level == (int) target) {
		uint16_t const e1 = REG(s, c, R_ENVELOPE1);
		if (e1 & 0x100) {
			unsigned const repeat = ((e1 >> 9) - 1) & 0x7F;
			if (repeat == 0) {
				REG(s, c, R_ENVELOPE0) = SOUND_READ(m, v->envelopeAddr);
				REG(s, c, R_ENVELOPE1) = SOUND_READ(m, v->envelopeAddr + 1);
				REG(s, c, R_ENVELOPE_LOOP) = SOUND_READ(m, v->envelopeAddr + 2);
				v->envelopeAddr = envelopeAddr(s, c) + (REG(s, c, R_ENVELOPE_LOOP) & 0x1FF);
			} else {
				REG(s, c, R_ENVELOPE1) = (uint16_t) ((e1 & 0x1FF) | repeat << 9);
			}
		} else {
			REG(s, c, R_ENVELOPE0) = SOUND_READ(m, v->envelopeAddr);
			REG(s, c, R_ENVELOPE1) = SOUND_READ(m, v->envelopeAddr + 1);
			v->envelopeAddr += 2;
		}
	}
	setEnvelopeCount(s, c, REG(s, c, R_ENVELOPE1) & 0xFF);
	setEdd(s, c, (unsigned) level);
}

static void beat(struct SpgSound* s) {
	if (s->beatBase > 0) {
		s->beatBase--;
	}
	if (s->beatBase != 0) {
		return;
	}
	s->beatBase = s->control[C_BEAT_BASE];
	unsigned count = s->control[C_BEAT] & BEAT_COUNT;
	if (count > 0) {
		count--;
		s->control[C_BEAT] = (uint16_t) ((s->control[C_BEAT] & ~BEAT_COUNT) | count);
	}
	if (count == 0 && (s->control[C_BEAT] & BEAT_ENABLE)) {
		s->control[C_BEAT] |= BEAT_STATUS;
	}
}

static int16_t clamp16(int32_t v) {
	return (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

SOUND_API void SOUND_NAME(Sample)(SOUND_BUS* m) {
	struct SpgSound* const s = SOUND_STATE(m);
	beat(s);
	int32_t left = 0, right = 0;
	for (unsigned c = 0; c < SOUND_CHANNELS; c++) {
		uint16_t const bit = BIT(c);
		if (!(CTL(s, C_STATUS, c) & bit) || !advance(m, c)) {
			continue;
		}
		int32_t sample = (int16_t) (REG(s, c, R_DATA) ^ 0x8000);
		if (!(s->control[C_CONTROL] & CONTROL_NO_INTERPOLATION)) {
			// Between the last two samples, by how far the channel is toward the next
			int32_t const at = (int32_t) (s->voice[c].accum >> 9);
			int32_t const before = (int16_t) (REG(s, c, R_PREVIOUS) ^ 0x8000);
			sample = ((before * (256 - at)) >> 8) + ((sample * at) >> 8);
		}
		sample = (sample * (int32_t) edd(s, c)) >> 7;
		int32_t const volume = REG(s, c, R_PAN_VOLUME) & 0x7F, pan = REG(s, c, R_PAN_VOLUME) >> 8 & 0x7F;
		int32_t const toLeft = pan < 0x40 ? 0x7F * volume : (0x7F - pan) * 2 * volume;
		int32_t const toRight = pan < 0x40 ? pan * 2 * volume : 0x7F * volume;
		left += (sample * toLeft) >> 14;
		right += (sample * toRight) >> 14;
		struct SpgVoice* const v = &s->voice[c];
		if (CTL(s, C_RAMP_DOWN, c) & bit) {
			if (v->rampFrames > 0) {
				v->rampFrames--;
			}
			if (v->rampFrames == 0) {
				rampStep(s, c);
			}
		} else if (!(CTL(s, C_ENVELOPE_MODE, c) & bit)) {
			if (v->envelopeFrames > 0) {
				v->envelopeFrames--;
			}
			if (v->envelopeFrames == 0) {
				envelopeStep(m, c);
				v->envelopeFrames = envelopeFrames(s, c);
			}
		}
	}
	if (s->control[C_WAVE_IN_L]) {
		left += (int32_t) s->control[C_WAVE_IN_L] - 0x8000;
	}
	if (s->control[C_WAVE_IN_R]) {
		right += (int32_t) s->control[C_WAVE_IN_R] - 0x8000;
	}
	// The mix's level: 1/16 for the first setting; the louder ones taken as 1/4, as they clip otherwise
	int const down = (s->control[C_CONTROL] >> 6 & 3) == 0 ? 4 : 2;
	int32_t const main = s->control[C_VOLUME];
	SOUND_OUT(m, clamp16(((left >> down) * main) >> 7), clamp16(((right >> down) * main) >> 7));
}

SOUND_API bool SOUND_NAME(Irq)(const struct SpgSound* s) {
	return (s->control[C_BEAT] & (BEAT_ENABLE | BEAT_STATUS)) == (BEAT_ENABLE | BEAT_STATUS);
}

SOUND_API bool SOUND_NAME(Fiq)(const struct SpgSound* s) {
	return s->control[C_FIQ_STATUS] != 0 || (SOUND_CHANNELS > 16 && s->control[0x20 + C_FIQ_STATUS] != 0);
}

SOUND_API void SOUND_NAME(Reset)(struct SpgSound* s) {
	memset(s, 0, sizeof *s);
	s->control[C_REPEAT] = 0x3F;
	s->control[C_ENVELOPE_MODE] = 0x3F;
	for (unsigned c = 0; c < SOUND_CHANNELS; c++) {
		s->voice[c].envelopeFrames = 4;
	}
}

SOUND_API uint16_t SOUND_NAME(Read)(SOUND_BUS* m, unsigned a) {
	struct SpgSound* const s = SOUND_STATE(m);
	a &= 0x7FF;
	if (a < 0x200) {
		return s->channel[a];
	}
	if (a < 0x400) {
		return s->phase[a - 0x200];
	}
	return s->control[a - 0x400];
}

static void controlWrite(struct SpgSound* s, unsigned r, uint16_t v) {
	uint16_t const old = s->control[r];
	unsigned const group = r >> 5, first = group * 16;
	if (group >= SOUND_CHANNELS / 16) {
		s->control[r] = v;
		return;
	}
	switch (r & 0x1F) {
	case C_ENABLE:
		s->control[r] = v;
		for (unsigned c = first; c < first + 16; c++) {
			uint16_t const bit = BIT(c);
			if (!((old ^ v) & bit)) {
				continue;
			}
			if ((v & bit) && !(CTL(s, C_STOP, c) & bit) && !(CTL(s, C_STATUS, c) & bit)) {
				start(s, c);
			} else if (!(v & bit) && (CTL(s, C_STATUS, c) & bit)) {
				// Disabling a channel marks it stopped too (the SPG290 guide, ChEn): programs enable every
				// channel once and start each by clearing its mark
				end(s, c);
			}
		}
		return;
	case C_FIQ_STATUS: s->control[r] &= (uint16_t) ~v; return;
	case C_ENVELOPE_CLOCK0: case C_ENVELOPE_CLOCK0_HIGH: case C_ENVELOPE_CLOCK1: case C_ENVELOPE_CLOCK1_HIGH: {
		s->control[r] = v;
		unsigned const at = first + ((r & 0x1F) - C_ENVELOPE_CLOCK0) * 4;
		for (unsigned i = 0; i < 4; i++) {
			if ((old ^ v) >> (4 * i) & 15) {
				s->voice[at + i].envelopeFrames = envelopeFrames(s, at + i);
			}
		}
		return;
	}
	case C_RAMP_DOWN:
		s->control[r] = v & CTL(s, C_STATUS, first);
		for (unsigned c = first; c < first + 16; c++) {
			if ((old ^ s->control[r]) & v >> (c & 15) & 1) {
				s->voice[c].rampFrames = rampFrames(s, c);
			}
		}
		return;
	case C_STOP:
		s->control[r] &= (uint16_t) ~v;
		for (unsigned c = first; c < first + 16; c++) {
			uint16_t const bit = BIT(c);
			if (((old ^ s->control[r]) & bit) && (CTL(s, C_ENABLE, c) & bit) && !(CTL(s, C_STATUS, c) & bit)) {
				start(s, c);
			}
		}
		return;
	case C_STATUS: return;
	case C_ENVELOPE_IRQ: s->control[r] &= (uint16_t) ~v; return;
	}
	if (group == 0) {
		switch (r) {
		case C_VOLUME: s->control[r] = v & 0x7F; return;
		case C_BEAT_BASE:
			s->control[r] = v & 0x7FF;
			s->beatBase = s->control[r];
			return;
		case C_BEAT:
			// The status bit clears where a 1 is written; the rest takes the value
			s->control[r] = (uint16_t) ((old & ~v & BEAT_STATUS) | (v & ~BEAT_STATUS));
			return;
		case C_CONTROL: s->control[r] = v & 0x9FE8; return;
		}
	}
	s->control[r] = v;
}

SOUND_API void SOUND_NAME(Write)(SOUND_BUS* m, unsigned a, uint16_t v) {
	struct SpgSound* const s = SOUND_STATE(m);
	a &= 0x7FF;
	if (a < 0x200) {
		switch (a & 15) {
		case R_PAN_VOLUME: v &= 0x7F7F; break;
		case R_ENVELOPE_DATA: v &= 0xFF7F; break;
		case R_ADPCM_SELECT: v &= 0xFE00; break;
		}
		s->channel[a] = v;
		if (s->spg110 && (a & 15) == R_SPG110_PHASE && (a >> 4) < SOUND_CHANNELS) {
			s->voice[a >> 4].accum = 0;
		}
	} else if (a < 0x400) {
		unsigned const r = a - 0x200;
		switch (r & 15) {
		case 0: case 1: case 2: case 3: v &= 7; break;
		}
		s->phase[r] = v;
		if (((r & 15) == P_PHASE_HIGH || (r & 15) == P_PHASE) && (r >> 4) < SOUND_CHANNELS) {
			s->voice[r >> 4].accum = 0;
		}
	} else {
		controlWrite(s, a - 0x400, v);
	}
}

SOUND_API void SOUND_NAME(Loaded)(struct SpgSound* s) {
	for (unsigned c = 0; c < SOUND_CHANNELS; c++) {
		struct SpgVoice* const v = &s->voice[c];
		v->accum &= 0xFFFFF;
		v->imaIndex = v->imaIndex > 88 ? 88 : v->imaIndex;
		v->shift &= 12;
		v->remaining = v->remaining > 8 ? 8 : v->remaining;
		v->fiq = v->fiq ? true : false;
	}
}
