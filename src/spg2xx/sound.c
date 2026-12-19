/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "spg2xx.h"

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
	ONE_SAMPLE = 1 << 17,
};

#define REG(s, c, r) ((s)->channel[(c) << 4 | (r)])

static uint32_t waveAddr(const struct SpgSound* s, unsigned c) {
	return (uint32_t) (REG(s, c, R_MODE) & 0x3F) << 16 | REG(s, c, R_WAVE);
}

static void setWaveAddr(struct SpgSound* s, unsigned c, uint32_t a) {
	REG(s, c, R_MODE) = (uint16_t) ((REG(s, c, R_MODE) & ~0x3F) | (a >> 16 & 0x3F));
	REG(s, c, R_WAVE) = (uint16_t) a;
}

static uint32_t loopAddr(const struct SpgSound* s, unsigned c) {
	return (uint32_t) (REG(s, c, R_MODE) >> 6 & 0x3F) << 16 | REG(s, c, R_LOOP);
}

static uint32_t envelopeAddr(const struct SpgSound* s, unsigned c) {
	return (uint32_t) (REG(s, c, R_ENVELOPE_HIGH) & 0x3F) << 16 | REG(s, c, R_ENVELOPE_ADDR);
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
	return frames[s->control[regs[c >> 2]] >> (4 * (c & 3)) & 15];
}

// Samples between ramp-down steps, by the channel's 3-bit ramp clock
static uint32_t rampFrames(const struct SpgSound* s, unsigned c) {
	static const uint32_t frames[8] = { 13 * 4, 13 * 16, 13 * 64, 13 * 256, 13 * 1024, 13 * 4096, 13 * 8192,
		                                13 * 8192 };
	return frames[s->phase[c << 4 | 3] & 7];
}

static void start(struct SpgSound* s, unsigned c) {
	struct SpgVoice* const v = &s->voice[c];
	v->fiq = s->control[C_FIQ_ENABLE] >> c & 1;
	s->control[C_STATUS] |= (uint16_t) (1u << c);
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
	uint16_t const bit = (uint16_t) (1u << c);
	s->control[C_STATUS] &= (uint16_t) ~bit;
	REG(s, c, R_MODE) &= (uint16_t) ~MODE_ADPCM;
	s->control[C_TONE_RELEASE] &= (uint16_t) ~bit;
	s->control[C_RAMP_DOWN] &= (uint16_t) ~bit;
	s->voice[c].fiq = false;
}

// A channel that ends by itself is marked stopped, so it stays off until the program clears the mark
static void end(struct SpgSound* s, unsigned c) {
	s->control[C_STOP] |= (uint16_t) (1u << c);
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
static bool fetch(struct Spg2xx* m, unsigned c) {
	struct SpgSound* const s = &m->s.sound;
	struct SpgVoice* const v = &s->voice[c];
	REG(s, c, R_PREVIOUS) = REG(s, c, R_DATA);
	unsigned const tone = toneMode(s, c);
	bool const is36 = adpcm36(s, c);
	if (is36 && tone != TONE_SOFTWARE && v->remaining == 0) {
		v->header = spgBusRead(m, waveAddr(s, c));
		v->remaining = 8;
		setWaveAddr(s, c, waveAddr(s, c) + 1);
	}
	uint16_t raw = tone != TONE_SOFTWARE ? spgBusRead(m, waveAddr(s, c)) : REG(s, c, R_DATA);
	if (adpcm(s, c) || is36) {
		if (tone != TONE_SOFTWARE && raw == 0xFFFF) {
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
				stop(s, c);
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
static bool advance(struct Spg2xx* m, unsigned c) {
	struct SpgSound* const s = &m->s.sound;
	struct SpgVoice* const v = &s->voice[c];
	v->accum += s->spg110 ? REG(s, c, R_SPG110_PHASE)
	                      : (uint32_t) (s->phase[c << 4 | P_PHASE_HIGH] & 7) << 16 | s->phase[c << 4 | P_PHASE];
	while (v->accum >= ONE_SAMPLE) {
		v->accum -= ONE_SAMPLE;
		if (!fetch(m, c)) {
			return false;
		}
		if (v->fiq) {
			s->control[C_FIQ_STATUS] |= (uint16_t) (1u << c);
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
static void envelopeStep(struct Spg2xx* m, unsigned c) {
	struct SpgSound* const s = &m->s.sound;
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
				REG(s, c, R_ENVELOPE0) = spgBusRead(m, v->envelopeAddr);
				REG(s, c, R_ENVELOPE1) = spgBusRead(m, v->envelopeAddr + 1);
				REG(s, c, R_ENVELOPE_LOOP) = spgBusRead(m, v->envelopeAddr + 2);
				v->envelopeAddr = envelopeAddr(s, c) + (REG(s, c, R_ENVELOPE_LOOP) & 0x1FF);
			} else {
				REG(s, c, R_ENVELOPE1) = (uint16_t) ((e1 & 0x1FF) | repeat << 9);
			}
		} else {
			REG(s, c, R_ENVELOPE0) = spgBusRead(m, v->envelopeAddr);
			REG(s, c, R_ENVELOPE1) = spgBusRead(m, v->envelopeAddr + 1);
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

void spgSoundSample(struct Spg2xx* m) {
	struct SpgSound* const s = &m->s.sound;
	beat(s);
	int32_t left = 0, right = 0;
	for (unsigned c = 0; c < 16; c++) {
		uint16_t const bit = (uint16_t) (1u << c);
		if (!(s->control[C_STATUS] & bit) || !advance(m, c)) {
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
		if (s->control[C_RAMP_DOWN] & bit) {
			if (v->rampFrames > 0) {
				v->rampFrames--;
			}
			if (v->rampFrames == 0) {
				rampStep(s, c);
			}
		} else if (!(s->control[C_ENVELOPE_MODE] & bit)) {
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
	if (m->soundFrames < m->soundMax) {
		m->sound[2 * m->soundFrames] = clamp16(((left >> down) * main) >> 7);
		m->sound[2 * m->soundFrames + 1] = clamp16(((right >> down) * main) >> 7);
		m->soundFrames++;
	}
}

bool spgSoundIrq(const struct SpgSound* s) {
	return (s->control[C_BEAT] & (BEAT_ENABLE | BEAT_STATUS)) == (BEAT_ENABLE | BEAT_STATUS);
}

bool spgSoundFiq(const struct SpgSound* s) {
	return s->control[C_FIQ_STATUS] != 0;
}

void spgSoundReset(struct SpgSound* s) {
	memset(s, 0, sizeof *s);
	s->control[C_REPEAT] = 0x3F;
	s->control[C_ENVELOPE_MODE] = 0x3F;
	for (unsigned c = 0; c < 16; c++) {
		s->voice[c].envelopeFrames = 4;
	}
}

uint16_t spgSoundRead(struct Spg2xx* m, unsigned a) {
	struct SpgSound* const s = &m->s.sound;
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
	switch (r) {
	case C_ENABLE:
		s->control[r] = v;
		for (unsigned c = 0; c < 16; c++) {
			uint16_t const bit = (uint16_t) (1u << c);
			if (!((old ^ v) & bit)) {
				continue;
			}
			if ((v & bit) && !(s->control[C_STOP] & bit) && !(s->control[C_STATUS] & bit)) {
				start(s, c);
			} else if (!(v & bit) && (s->control[C_STATUS] & bit)) {
				stop(s, c);
			}
		}
		return;
	case C_VOLUME: s->control[r] = v & 0x7F; return;
	case C_FIQ_STATUS: s->control[r] &= (uint16_t) ~v; return;
	case C_BEAT_BASE:
		s->control[r] = v & 0x7FF;
		s->beatBase = s->control[r];
		return;
	case C_BEAT:
		// The status bit clears where a 1 is written; the rest takes the value
		s->control[r] = (uint16_t) ((old & ~v & BEAT_STATUS) | (v & ~BEAT_STATUS));
		return;
	case C_ENVELOPE_CLOCK0: case C_ENVELOPE_CLOCK0_HIGH: case C_ENVELOPE_CLOCK1: case C_ENVELOPE_CLOCK1_HIGH: {
		s->control[r] = v;
		unsigned const first = (r - C_ENVELOPE_CLOCK0) * 4;
		for (unsigned i = 0; i < 4; i++) {
			if ((old ^ v) >> (4 * i) & 15) {
				s->voice[first + i].envelopeFrames = envelopeFrames(s, first + i);
			}
		}
		return;
	}
	case C_RAMP_DOWN:
		s->control[r] = v & s->control[C_STATUS];
		for (unsigned c = 0; c < 16; c++) {
			if ((old ^ s->control[r]) & v >> c & 1) {
				s->voice[c].rampFrames = rampFrames(s, c);
			}
		}
		return;
	case C_STOP:
		s->control[r] &= (uint16_t) ~v;
		for (unsigned c = 0; c < 16; c++) {
			uint16_t const bit = (uint16_t) (1u << c);
			if (((old ^ s->control[r]) & bit) && (s->control[C_ENABLE] & bit) && !(s->control[C_STATUS] & bit)) {
				start(s, c);
			}
		}
		return;
	case C_CONTROL: s->control[r] = v & 0x9FE8; return;
	case C_STATUS: return;
	case C_ENVELOPE_IRQ: s->control[r] &= (uint16_t) ~v; return;
	}
	s->control[r] = v;
}

void spgSoundWrite(struct Spg2xx* m, unsigned a, uint16_t v) {
	struct SpgSound* const s = &m->s.sound;
	a &= 0x7FF;
	if (a < 0x200) {
		switch (a & 15) {
		case R_PAN_VOLUME: v &= 0x7F7F; break;
		case R_ENVELOPE_DATA: v &= 0xFF7F; break;
		case R_ADPCM_SELECT: v &= 0xFE00; break;
		}
		s->channel[a] = v;
		if (s->spg110 && (a & 15) == R_SPG110_PHASE) {
			s->voice[a >> 4].accum = 0;
		}
	} else if (a < 0x400) {
		unsigned const r = a - 0x200;
		switch (r & 15) {
		case 0: case 1: case 2: case 3: v &= 7; break;
		}
		s->phase[r] = v;
		if ((r & 15) == P_PHASE_HIGH || (r & 15) == P_PHASE) {
			s->voice[r >> 4].accum = 0;
		}
	} else {
		controlWrite(s, a - 0x400, v);
	}
}

void spgSoundLoaded(struct SpgSound* s) {
	for (unsigned c = 0; c < 16; c++) {
		struct SpgVoice* const v = &s->voice[c];
		v->accum &= 0xFFFFF;
		v->imaIndex = v->imaIndex > 88 ? 88 : v->imaIndex;
		v->shift &= 12;
		v->remaining = v->remaining > 8 ? 8 : v->remaining;
		v->fiq = v->fiq ? true : false;
	}
}
