/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "spg29x.h"

// The SPG29x's sound unit is the SPG2xx's block with 32 channels' registers (the GPL16250's
// layout), each in a 32-bit word, reading the SDRAM. Channel register 0x0E holds the address bits
// above the 22 the others hold.

static int16_t clampOut(int32_t v) {
	return (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}
// Each sample, with the soft channel's latest on top at full scale (emu293's mix)
static void soundOut(struct S29* m, int16_t left, int16_t right) {
	if (m->soundFrames < m->soundMax) {
		m->sound[2 * m->soundFrames] = clampOut(left + m->s.softOut[0]);
		m->sound[2 * m->soundFrames + 1] = clampOut(right + m->s.softOut[1]);
		m->soundFrames++;
	}
}

static uint16_t soundRead(const struct S29* m, uint32_t a) {
	uint32_t const at = (a * 2) & (m->ramSize - 1);
	return (uint16_t) (m->ram[at] | m->ram[at + 1] << 8);
}

#define SOUND_NAME(x) s29Sound##x
#define SOUND_BUS struct S29
#define SOUND_STATE(m) (&(m)->s.sound)
#define SOUND_READ(m, a) soundRead(m, a)
#define SOUND_OUT(m, l, r) soundOut(m, l, r)
#define SOUND_CHANNELS 32
#define SOUND_HIGH(s, c) ((s)->channel[(c) << 4 | 0x0E] & 0xFFu)
#include "../spg2xx/sound.inc"
