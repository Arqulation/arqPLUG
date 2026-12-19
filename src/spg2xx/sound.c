/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "spg2xx.h"

static void soundOut(struct Spg2xx* m, int16_t left, int16_t right) {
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
