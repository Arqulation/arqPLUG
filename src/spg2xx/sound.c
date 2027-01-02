/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "spg2xx.h"

static int16_t with(int a, int b) {
	return (int16_t) (a + b > 32767 ? 32767 : a + b < -32768 ? -32768 : a + b);
}

static void soundOut(struct Spg2xx* m, int16_t left, int16_t right) {
	if (m->portChip & PLUG_CHIP_SPEECH) {
		int const voice = speechNext(&m->s.speech, SPG_SOUND_RATE, m->plainSpeech);
		left = with(left, voice);
		right = with(right, voice);
	}
	if (m->soundFrames < m->soundMax) {
		m->sound[2 * m->soundFrames] = left;
		m->sound[2 * m->soundFrames + 1] = right;
		m->soundFrames++;
	}
}

#define SOUND_NAME(x) spgSound##x
#define SOUND_BUS struct Spg2xx
#define SOUND_STATE(m) (&(m)->s.sound)
#define SOUND_READ(m, a) spgBusRead(m, a)
#define SOUND_OUT(m, l, r) soundOut(m, l, r)
#include "sound.inc"
