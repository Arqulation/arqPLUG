/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "speech.h"

#include <math.h>
#include <string.h>

enum { STATUS_DONE = 1, STATUS_WAITING = 4, STATUS_PLAYING = 16, STATUS_WANTS = 64 };
enum { PART = SPEECH_SAMPLES / 4, PAIRS = 29 };

// FS1016's line spectrum tables, in Hz at its own 8 kHz
static const uint8_t spectrumBits[SPEECH_ORDER] = { 3, 4, 4, 4, 4, 3, 3, 3, 3, 3 };
static const uint16_t spectrumTable[SPEECH_ORDER][16] = {
	{ 100, 170, 225, 250, 280, 340, 420, 500 },
	{ 210, 235, 265, 295, 325, 360, 400, 440, 480, 520, 560, 610, 670, 740, 810, 880 },
	{ 420, 460, 500, 540, 585, 640, 705, 775, 850, 950, 1050, 1150, 1250, 1350, 1450, 1550 },
	{ 620, 660, 720, 795, 880, 970, 1080, 1170, 1270, 1370, 1470, 1570, 1670, 1770, 1870, 1970 },
	{ 1000, 1050, 1130, 1210, 1285, 1350, 1430, 1510, 1590, 1670, 1750, 1850, 1950, 2050, 2150, 2250 },
	{ 1470, 1570, 1690, 1830, 2000, 2200, 2400, 2600 },
	{ 1800, 1880, 1960, 2100, 2300, 2480, 2700, 2900 },
	{ 2225, 2400, 2525, 2650, 2800, 2950, 3150, 3350 },
	{ 2760, 2880, 3000, 3100, 3200, 3310, 3430, 3550 },
	{ 3190, 3270, 3350, 3420, 3490, 3590, 3710, 3830 },
};
// Its pulse gains, without their signs
static const uint16_t pulseGains[16] = { 1, 3, 13, 35, 64, 98, 136, 178, 224, 278, 340, 418, 520, 660, 870, 1330 };

static unsigned take(const uint8_t* frame, unsigned* at, unsigned bits) {
	unsigned v = 0;
	for (unsigned i = 0; i < bits; i++, ++*at) {
		v |= (unsigned) (frame[*at >> 3] >> (*at & 7) & 1) << i;
	}
	return v;
}

// The pitch period in thirds of a sample, laid out as G.729 (3.7) does but shorter: an index alone goes by thirds
// up to 77 samples and by whole ones from there
static unsigned period(unsigned i) {
	return i < 192 ? i + 40 : 3 * (i - 115);
}

// And one of five bits, by thirds around the period before it
static unsigned periodNear(unsigned i, unsigned before) {
	unsigned const whole = (before + 1) / 3, least = whole < 18 ? 13 : whole > 136 ? 131 : whole - 5;
	return 3 * least + i - 1;
}

// The prediction filter whose line spectrum this is (Hz, rising)
static void filterFrom(const float* spectrum, float* a) {
	float half[2][SPEECH_ORDER + 2] = { { 1 }, { 1 } };
	for (unsigned i = 0; i < SPEECH_ORDER; i++) {
		float const c = -2 * cosf(spectrum[i] * (6.2831853f / 8000));
		float* const h = half[i & 1];
		for (unsigned k = SPEECH_ORDER + 1; k > 0; k--) {
			h[k] += c * h[k - 1] + (k > 1 ? h[k - 2] : 0);
		}
	}
	for (unsigned k = SPEECH_ORDER; k > 0; k--) {
		a[k] = (half[0][k] + half[0][k - 1] + half[1][k] - half[1][k - 1]) / 2;
	}
}

// The drive's past a pitch period back, between its samples
static void repeat(float* e, float back, float gain) {
	for (int n = 0; n < PART; n++) {
		float const at = n - back;
		int const whole = (int) floorf(at);
		float const part = at - whole;
		float v = 0;
		if (part < 0.01f) {
			v = e[whole];
		} else {
			for (int k = -3; k <= 4; k++) {
				float const u = (part - k) * 3.1415927f;
				v += whole + k < n ? e[whole + k] * sinf(u) / u * (0.54f + 0.46f * cosf(u / 4)) : 0;
			}
		}
		v *= gain;
		e[n] = v > 32767 ? 32767 : v < -32767 ? -32767 : v;
	}
}

// The filter speech decoders of this kind end with (G.729 4.2 has one): what stands between the spectrum's peaks, where the
// coding's noise is heard, is turned down, the treble that costs is given back, and the part stays as loud as it was
static void smooth(struct SpeechChip* s, float* v, const float* a) {
	float up[SPEECH_ORDER], down[SPEECH_ORDER], less = 1, more = 1, before = 1, after = 1;
	for (unsigned k = 0; k < SPEECH_ORDER; k++) {
		up[k] = a[k + 1] * (less *= 0.55f);
		down[k] = a[k + 1] * (more *= 0.75f);
	}
	for (unsigned n = 0; n < PART; n++) {
		float y = v[n];
		for (unsigned k = 0; k < SPEECH_ORDER; k++) {
			y += up[k] * s->smoothIn[k] - down[k] * s->smoothOut[k];
		}
		memmove(s->smoothIn + 1, s->smoothIn, (SPEECH_ORDER - 1) * sizeof *s->smoothIn);
		memmove(s->smoothOut + 1, s->smoothOut, (SPEECH_ORDER - 1) * sizeof *s->smoothOut);
		s->smoothIn[0] = v[n];
		s->smoothOut[0] = y;
		before += v[n] * v[n];
		v[n] = y - 0.35f * s->smoothLast;
		s->smoothLast = y;
		after += v[n] * v[n];
	}
	float const wanted = sqrtf(before / after);
	for (unsigned n = 0; n < PART; n++) {
		s->smoothLevel += (wanted - s->smoothLevel) * 0.03f;
		v[n] *= s->smoothLevel;
	}
}

static void decode(struct SpeechChip* s, const uint8_t* frame, bool plain) {
	unsigned at = 0, index[SPEECH_ORDER];
	index[0] = take(frame, &at, 3);
	index[1] = take(frame, &at, 1);
	take(frame, &at, 4); // always 2: it may tell this rate from others
	index[1] |= take(frame, &at, 3) << 1;
	for (unsigned i = 2; i < SPEECH_ORDER; i++) {
		index[i] = take(frame, &at, spectrumBits[i]);
	}
	float now[SPEECH_ORDER];
	for (unsigned i = 0; i < SPEECH_ORDER; i++) {
		now[i] = spectrumTable[i][index[i]];
	}
	if (!s->spectrumKnown) {
		memcpy(s->spectrum, now, sizeof now);
		s->spectrumKnown = true;
	}
	memmove(s->drive, s->drive + SPEECH_SAMPLES, SPEECH_PAST * sizeof *s->drive);
	unsigned pitch = 0;
	for (unsigned part = 0; part < 4; part++) {
		float* const e = s->drive + SPEECH_PAST + part * PART;
		pitch = (part & 1) ? periodNear(take(frame, &at, 5), pitch) : period(take(frame, &at, 8));
		// Two pulses on even samples, numbered as a pair, each with a sign, the later one's first
		unsigned pair = take(frame, &at, 9), low = 0;
		unsigned const pitchGain = take(frame, &at, 5), gain = pulseGains[take(frame, &at, 4)], signs = take(frame, &at, 2);
		while (low < PAIRS && pair >= PAIRS - low) {
			pair -= PAIRS - low++;
		}
		repeat(e, pitch / 3.0f, pitchGain * (1.1f / 31));
		unsigned const pulses[2] = { 2 * low, 2 * (low + 1 + pair) };
		for (unsigned i = 0; i < 2; i++) {
			if (pulses[i] < PART) {
				e[pulses[i]] += (signs >> (1 - i) & 1) ? -(float) gain : (float) gain;
			}
		}
		float mixed[SPEECH_ORDER], a[SPEECH_ORDER + 1];
		for (unsigned i = 0; i < SPEECH_ORDER; i++) {
			mixed[i] = s->spectrum[i] + (now[i] - s->spectrum[i]) * (float) (2 * part + 1) / 8;
		}
		filterFrom(mixed, a);
		float heard[PART];
		for (unsigned n = 0; n < PART; n++) {
			float v = e[n];
			for (unsigned k = 0; k < SPEECH_ORDER; k++) {
				v -= a[k + 1] * s->past[k];
			}
			memmove(s->past + 1, s->past, (SPEECH_ORDER - 1) * sizeof *s->past);
			v = v > 32767 ? 32767 : v < -32767 ? -32767 : v;
			s->past[0] = heard[n] = v;
		}
		if (!plain) {
			smooth(s, heard, a);
		}
		for (unsigned n = 0; n < PART; n++) {
			float const v = heard[n] * 8;
			s->out[part * PART + n] = (int16_t) (v > 32767 ? 32767 : v < -32767 ? -32767 : v);
		}
	}
	memcpy(s->spectrum, now, sizeof now);
}

// The band coding: 16 bands of eight frequencies each, for 128 samples. Every band has a loudness, and its bits by how
// it ranks in loudness: the place and sign of its largest value, then its others' signs and sizes, as many as fit
enum { BANDS = 16, WIDTH = 8, WAVES = 1024, END_MARK = 4 };

// At 40 bytes a frame and at 32
static const uint8_t rankBits[2][BANDS] = {
	{ 32, 32, 32, 32, 32, 24, 16, 8, 8, 8, 8, 8, 4, 4, 4, 4 },
	{ 32, 32, 32, 24, 24, 8, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4 },
};
// A value's size against the band's largest, in three bits and in one
static const float fine[8] = { 0.036f, 0.11f, 0.182f, 0.266f, 0.357f, 0.453f, 0.575f, 0.79f };
static const float coarse[2] = { 0.1f, 0.5f };
// The quietest band's largest value, and each step of loudness from there, 4.3 dB
static const float quietest = 4.0f, louder = 1.6406f;

static unsigned around(unsigned peak, unsigned wide) {
	unsigned const from = peak ? peak - 1 : 0;
	return from + wide > WIDTH ? WIDTH - wide : from;
}

static void decodeBands(struct SpeechChip* s, const uint8_t* frame) {
	static float wave[WAVES];
	if (wave[0] == 0) {
		for (unsigned i = 0; i < WAVES; i++) {
			wave[i] = cosf((float) i * 6.2831853f / WAVES);
		}
	}
	unsigned at = 0, loud[BANDS];
	float values[BANDS * WIDTH] = { 0 };
	for (unsigned b = 0; b < BANDS; b++) {
		loud[b] = take(frame, &at, 4);
	}
	for (unsigned b = 0; b < BANDS; b++) {
		unsigned rank = 0;
		for (unsigned i = 0; i < BANDS; i++) {
			rank += loud[i] > loud[b] || (loud[i] == loud[b] && i < b);
		}
		unsigned const peak = take(frame, &at, 3), bits = rankBits[s->bandFrame < SPEECH_BAND_FRAME][rank];
		unsigned from = 0, to = WIDTH, fineFrom = 0, fineTo = 0;
		if (bits == 32) {
			fineTo = WIDTH;
		} else if (bits == 24) {
			fineFrom = around(peak, 4);
			fineTo = fineFrom + 4;
		} else if (bits == 16) {
			from = peak > 3;
			to = from + 7;
		} else {
			unsigned const wide = bits == 8 ? 3 : 1;
			from = bits == 8 ? around(peak, 3) : peak;
			to = from + wide;
		}
		float const largest = loud[b] ? quietest * powf(louder, (float) loud[b]) : 0;
		for (unsigned i = from; i < to; i++) {
			bool const minus = take(frame, &at, 1);
			float const size = i == peak ? 1 : i >= fineFrom && i < fineTo ? fine[take(frame, &at, 3)] : coarse[take(frame, &at, 1)];
			values[b * WIDTH + i] = minus ? -size * largest : size * largest;
		}
	}
	// An MDCT, its halves overlapped under a sine
	for (unsigned n = 0; n < 2 * SPEECH_BAND_SAMPLES; n++) {
		float v = 0;
		for (unsigned k = 0; k < SPEECH_BAND_SAMPLES; k++) {
			v += values[k] * wave[(2 * n + 129) * (2 * k + 1) % WAVES];
		}
		v *= wave[(2 * n + 1 + 3 * WAVES / 4) % WAVES];
		if (n < SPEECH_BAND_SAMPLES) {
			v += s->overlap[n];
			s->out[SPEECH_SAMPLES - SPEECH_BAND_SAMPLES + n] = (int16_t) (v > 32767 ? 32767 : v < -32767 ? -32767 : v);
		} else {
			s->overlap[n - SPEECH_BAND_SAMPLES] = v;
		}
	}
}

static void quiet(struct SpeechChip* s) {
	s->playing = s->waiting = s->opened = false;
	s->waitingBytes = 0;
	s->at = SPEECH_SAMPLES;
}

static void store(struct SpeechChip* s, uint16_t v) {
	for (unsigned i = 0; i < 2 && s->left && s->waitingBytes < SPEECH_HELD; i++, s->left--) {
		s->held[(s->first + s->waitingBytes++) % SPEECH_HELD] = (uint8_t) (v >> 8 * i);
	}
}

void speechControl(struct SpeechChip* s, uint16_t v) {
	s->control = v;
	s->count = 0;
}

void speechWord(struct SpeechChip* s, uint16_t v) {
	if (s->count >= SPEECH_BURST) {
		return;
	}
	s->words[s->count] = v;
	if (++s->count < SPEECH_BURST) {
		return;
	}
	unsigned const command = s->control & 0x1FFF;
	if (s->control & 0x4000) {
		if ((command & 0x1800) == 0x1800) {
			s->divider = command & 0x3FF;
		} else if (command == 0x1002 || command == 0x1003) {
			s->bands = command == 0x1002;
			quiet(s);
			memset(s->drive, 0, sizeof s->drive);
			memset(s->past, 0, sizeof s->past);
			memset(s->overlap, 0, sizeof s->overlap);
			memset(s->smoothIn, 0, sizeof s->smoothIn);
			memset(s->smoothOut, 0, sizeof s->smoothOut);
			s->smoothLast = 0;
			s->smoothLevel = 1;
			s->spectrumKnown = s->done = false;
			s->playing = s->waiting = true;
			return;
		} else if (command & 0x0800) {
			s->volume = command & 15;
		} else if (command == 32) {
			quiet(s);
			s->done = false;
		}
		if (s->control & 0x2000) {
			return;
		}
	}
	if (!s->playing) {
		return;
	}
	unsigned i = 0;
	if (!s->opened) {
		// A clip opens with its length in bytes. The band coding's counts a word before the frames and a mark before the last
		s->left = (uint32_t) s->words[1] << 16 | s->words[0];
		s->opened = true;
		s->waiting = false;
		i = 2;
		if (s->bands) {
			s->bandFrame = s->words[2] == 0x8007 ? 32 : SPEECH_BAND_FRAME;
			s->left -= s->left < 2 ? s->left : 2;
			i = 3;
		}
	}
	for (; i < SPEECH_BURST; i++) {
		store(s, s->words[i]);
	}
}

uint16_t speechStatus(const struct SpeechChip* s) {
	unsigned v = s->done ? STATUS_DONE : 0;
	if (s->playing) {
		bool const room = !s->opened || (s->left && s->waitingBytes <= SPEECH_HELD - 2 * SPEECH_BURST);
		v |= STATUS_PLAYING | (s->waiting ? STATUS_WAITING : 0) | (room ? STATUS_WANTS : 0);
	}
	return (uint16_t) v;
}

// The sound between the middle two of the last samples, at this part of the way: a windowed sinc. Holding each sample
// instead would add harsh tones above half the clip's rate
static float between(const int16_t* recent, float part) {
	float const turn = sinf(3.14159265f * part) / 3.14159265f;
	float sum = 0;
	if (turn < 1e-4f) {
		return recent[part < 0.5f ? SPEECH_TAPS / 2 - 1 : SPEECH_TAPS / 2];
	}
	for (int i = 0; i < SPEECH_TAPS; i++) {
		float const t = part - (float) (i - (SPEECH_TAPS / 2 - 1)), u = t / (SPEECH_TAPS / 2), w = 1 - u * u;
		sum += recent[i] * (i & 1 ? turn : -turn) / t * w * w;
	}
	return sum;
}

int speechNext(struct SpeechChip* s, uint32_t rate, bool plain) {
	uint32_t const own = SPEECH_CLOCK / (s->divider + 1u);
	unsigned const size = s->bands ? s->bandFrame : SPEECH_FRAME;
	s->phase += own < rate ? own : rate;
	if (s->phase >= rate) {
		s->phase -= rate;
		if (s->playing && s->opened && s->at >= SPEECH_SAMPLES) {
			if (s->bands && s->waitingBytes >= END_MARK && s->waitingBytes + s->left == size + END_MARK) {
				s->first = (s->first + END_MARK) % SPEECH_HELD;
				s->waitingBytes -= END_MARK;
			}
			if (s->waitingBytes >= size) {
				uint8_t frame[SPEECH_BAND_FRAME];
				for (unsigned i = 0; i < size; i++) {
					frame[i] = s->held[(s->first + i) % SPEECH_HELD];
				}
				s->first = (s->first + size) % SPEECH_HELD;
				s->waitingBytes -= size;
				if (s->bands) {
					decodeBands(s, frame);
					s->at = SPEECH_SAMPLES - SPEECH_BAND_SAMPLES;
				} else {
					decode(s, frame, plain);
					s->at = 0;
				}
			} else if (!s->left) {
				quiet(s);
				s->done = true;
			}
		}
		memmove(s->recent, s->recent + 1, sizeof s->recent - sizeof *s->recent);
		s->recent[SPEECH_TAPS - 1] = s->at < SPEECH_SAMPLES ? s->out[s->at++] : 0;
	}
	return (int) (between(s->recent, (float) s->phase / (float) rate) * s->volume / 15);
}
