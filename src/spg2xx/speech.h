/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// A speech decoder on a serial interface (docs/notes/speech-chip.md): clips coded much as the US
// government's FS1016 standard does, or as bands of frequencies. It takes them 15 words at a time and plays them at the rate the program sets.
#ifndef SPG2XX_SPEECH_H
#define SPG2XX_SPEECH_H

#include <stdbool.h>
#include <stdint.h>

enum {
	// Samples a second for a divider of 0, and the two codings' frames: bytes and samples
	SPEECH_CLOCK = 3960000, SPEECH_FRAME = 18, SPEECH_SAMPLES = 160, SPEECH_BAND_FRAME = 40, SPEECH_BAND_SAMPLES = 128, SPEECH_PAST = 160, SPEECH_ORDER = 10,
	SPEECH_BURST = 15, SPEECH_HELD = 128, SPEECH_TAPS = 16
};

struct SpeechChip {
	// The transfer so far: its control word and how many words after it
	uint16_t control, words[SPEECH_BURST];
	uint8_t count;
	uint8_t volume;
	uint16_t divider;
	// Whether a clip plays, the program should say where the next one is, and one has finished
	bool playing, waiting, done, opened;
	bool bands;                // the clip is in the band coding
	uint8_t bandFrame;         // and its frames' bytes
	uint32_t left;             // the clip's bytes still to come
	uint8_t held[SPEECH_HELD]; // bytes waiting, from first on
	uint8_t first, waitingBytes;
	// The voice: the sound that drives the filter and its past, the filter's own past, and the last frame's spectrum
	float drive[SPEECH_PAST + SPEECH_SAMPLES], past[SPEECH_ORDER], spectrum[SPEECH_ORDER];
	bool spectrumKnown;
	// The smoothing filter's past, in and out, its last sample before the tilt's taken off, and its loudness
	float smoothIn[SPEECH_ORDER], smoothOut[SPEECH_ORDER], smoothLast, smoothLevel;
	float overlap[SPEECH_BAND_SAMPLES]; // the band coding's: the last frame's second half, for the next one's first
	int16_t out[SPEECH_SAMPLES];
	uint8_t at;                // the next sample out
	int16_t recent[SPEECH_TAPS]; // the last samples out, the newest last
	uint32_t phase;
};

void speechControl(struct SpeechChip* s, uint16_t v); // a transfer starts with this control word
void speechWord(struct SpeechChip* s, uint16_t v);    // one of the 15 words after it
uint16_t speechStatus(const struct SpeechChip* s);
// The next sample at 1/rate of a second, the clip moving on with it. Plain: without the smoothing filter
int speechNext(struct SpeechChip* s, uint32_t rate, bool plain);

#endif
