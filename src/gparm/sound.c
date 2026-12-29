/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gparm.h"

// The sound unit at D0400000 is the SPG2xx's block with 32 channels (the GPL16250's layout), each
// register in a 32-bit word: the block's own registers at +0xE00 (channels 16-31's copies 0x20 on),
// the channels' at +0x1000 (0x40 apart) and their phase registers at +0x1800 (0x40 apart too). It reads
// the SDRAM; channel register 0x0F holds the address bits above the 22 the others hold. It mixes at
// 70312.5 Hz, as the SPG2xx's does, and the DAC's channels are added to its mix.

static int16_t clampOut(int32_t v) {
	return (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

static void soundOut(struct GpArm* m, int16_t left, int16_t right) {
	if (m->soundFrames < m->soundMax) {
		bool const stereo = m->s.dacStereo;
		m->sound[2 * m->soundFrames] = clampOut(left + m->s.dacOut[0]);
		m->sound[2 * m->soundFrames + 1] = clampOut(right + (stereo ? m->s.dacOut[1] : m->s.dacOut[0]));
		m->soundFrames++;
	}
}

static uint16_t soundRead(const struct GpArm* m, uint32_t a) {
	uint32_t const at = (a * 2) & (GPARM_SDRAM - 1);
	return (uint16_t) (m->sdram[at] | m->sdram[at + 1] << 8);
}

#define SOUND_NAME(x) gpSound##x
#define SOUND_BUS struct GpArm
#define SOUND_STATE(m) (&(m)->s.sound)
#define SOUND_READ(m, a) soundRead(m, a)
#define SOUND_OUT(m, l, r) soundOut(m, l, r)
#define SOUND_CHANNELS 32
#define SOUND_HIGH(s, c) ((s)->channel[(c) << 4 | 0x0F] & 0xFFu)
#include "../spg2xx/sound.inc"

// The sound unit's register for an offset from D0400000, as the shared block numbers them; -1 if none
static int soundIndex(uint32_t o) {
	o &= 0x1FFC;
	if (o >= 0xE00 && o < 0x1000) return 0x400 + (int) ((o - 0xE00) / 4);
	if (o >= 0x1000 && o < 0x1800) return (int) ((o - 0x1000) / 0x40 * 16 + (o & 0x3F) / 4);
	if (o >= 0x1800) return 0x200 + (int) ((o - 0x1800) / 0x40 * 16 + (o & 0x3F) / 4);
	return -1;
}

uint32_t gpArmSoundGet(struct GpArm* m, uint32_t o) {
	int const i = soundIndex(o);
	return i < 0 ? 0 : gpSoundRead(m, (unsigned) i);
}

void gpArmSoundPut(struct GpArm* m, uint32_t o, uint32_t v) {
	int const i = soundIndex(o);
	if (i < 0) return;
	if (m->cortex && i < 0x200) {   // the later chip has the high bits in 0x0E: the sample's, and from bit 6 the loop's, taken as the same
		if ((i & 15) == 15) return;
		if ((i & 15) == 14) gpSoundWrite(m, (unsigned) i + 1, v & 0x3F);
	}
	gpSoundWrite(m, (unsigned) i, (uint16_t) v);
}

void gpArmSoundSample(struct GpArm* m) {
	gpSoundSample(m);
}

bool gpArmSoundBeat(struct GpArm* m) {
	return gpSoundIrq(&m->s.sound);
}

bool gpArmSoundFiq(struct GpArm* m) {
	return gpSoundFiq(&m->s.sound);
}

void gpArmSoundReset(struct GpArm* m) {
	gpSoundReset(&m->s.sound);
}

void gpArmSoundLoaded(struct GpArm* m) {
	gpSoundLoaded(&m->s.sound);
}
