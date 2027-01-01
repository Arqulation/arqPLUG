/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "beena.h"

#include <math.h>
#include <string.h>

// The music chip's voices, from the instruments in its own ROM (docs/notes/beena.md): a list of them by program, each with
// zones up to a key, and a zone's sample, loop, tuning, envelope, vibrato and release. The chip sees the ROM at 0x8000,
// and its numbers are floats for 22050 samples a second

enum { LIST = 0xDD4, LIST_END = 0xE3A, DRUMS = 0x80, TOP = 0x7FFF };

// A zone's fields
enum { Z_KEY = 0, Z_ROOT = 1, Z_START = 2, Z_LOOP = 4, Z_LENGTH = 6, Z_TUNE = 8, Z_ENVELOPE = 12, Z_VIBRATO = 14, Z_RELEASE = 16, Z_SIZE = 20 };

static unsigned word(const struct Beena* m, unsigned at) { return beenaGet16(m->tones + (at & (TOP - 1))); }

static unsigned pointer(const struct Beena* m, unsigned at) { return word(m, at) & TOP; }

static float number(const struct Beena* m, unsigned at) {
	uint32_t const v = beenaGet32(m->tones + (at & (TOP - 3)));
	float f;
	memcpy(&f, &v, 4);
	return f;
}

void beenaSynthReset(struct Beena* m) {
	memset(m->s.voices, 0, sizeof m->s.voices);   // the list's first 16 are what the channels start with
	for (int i = 0; i < 16; i++) {
		m->s.channels[i] = (struct BeenaChannel) { .program = m->tones ? m->tones[pointer(m, LIST + (unsigned) i * 2)] : 0, .volume = 100, .expression = 127, .pan = 64, .bendRange = 2, .parameter = { 127, 127 }, .bend = 1 };
	}
}

// The program's instrument, or the nearest one before it, since the ROM has 60 of the 128
static unsigned instrument(const struct Beena* m, unsigned program) {
	unsigned best = 0, found = 0;
	for (unsigned at = LIST; at < LIST_END; at += 2) {
		if (!word(m, at)) continue;
		unsigned const p = pointer(m, at), n = m->tones[p];
		if (n == program) return p;
		if (n < DRUMS && program < DRUMS && n <= program && (!found || n >= best)) best = n, found = p;
	}
	return found;
}

static void start(struct Beena* m, unsigned channel, unsigned key, unsigned speed) {
	struct BeenaState* const s = &m->s;
	unsigned const from = instrument(m, channel == 9 ? DRUMS : s->channels[channel].program);
	if (!from) return;
	unsigned zone = 0;
	for (unsigned i = 0; i < m->tones[from + 1]; i++) {
		unsigned const z = pointer(m, from + 2 + i * 2);
		if (key <= m->tones[z + Z_KEY]) {
			zone = z;
			break;
		}
	}
	if (!zone || zone > TOP - Z_SIZE) return;
	// A free voice, or the quietest
	struct BeenaVoice* v = s->voices;
	for (int i = 0; i < BEENA_VOICES; i++) {
		struct BeenaVoice* const o = s->voices + i;
		if (!o->on) {
			v = o;
			break;
		}
		if (o->level * o->gain < v->level * v->gain) v = o;
	}
	unsigned const envelope = pointer(m, zone + Z_ENVELOPE);
	*v = (struct BeenaVoice) {
		.on = true, .channel = (uint8_t) channel, .key = (uint8_t) key, .zone = (uint16_t) zone, .step = (uint16_t) (envelope + 4),
		.level = number(m, envelope), .gain = (float) speed / 127,
		.pitch = exp2f((float) ((int) key - m->tones[zone + Z_ROOT]) / 12) * number(m, zone + Z_TUNE),
	};
}

static void stop(struct Beena* m, unsigned channel, unsigned key) {
	for (int i = 0; i < BEENA_VOICES; i++) {
		struct BeenaVoice* const v = m->s.voices + i;
		if (!v->on || v->released || v->channel != channel || v->key != key) continue;
		if (m->s.channels[channel].pedal) v->held = true;
		else v->released = true;
	}
}

static void control(struct Beena* m, unsigned channel, unsigned which, unsigned value) {
	struct BeenaChannel* const c = m->s.channels + channel;
	switch (which) {
	case 6:
		if (!c->parameter[0] && !c->parameter[1]) c->bendRange = (uint8_t) value;
		break;
	case 7: c->volume = (uint8_t) value; break;
	case 10: c->pan = (uint8_t) value; break;
	case 11: c->expression = (uint8_t) value; break;
	case 64: c->pedal = value >= 64; break;
	case 98: case 99: c->parameter[0] = c->parameter[1] = 127; break;
	case 100: c->parameter[0] = (uint8_t) value; break;
	case 101: c->parameter[1] = (uint8_t) value; break;
	case 121:
		c->expression = 127;
		c->bend = 1;
		c->pedal = false;
		break;
	}
	for (int i = 0; i < BEENA_VOICES; i++) {
		struct BeenaVoice* const v = m->s.voices + i;
		if (v->channel != channel) continue;
		if (which == 120) v->on = false;
		if (which == 123 || (v->held && !c->pedal)) v->released = true;
	}
}

void beenaNote(struct Beena* m, uint8_t status, uint8_t a, uint8_t b) {
	unsigned const channel = status & 15;
	struct BeenaChannel* const c = m->s.channels + channel;
	if (!m->tones) return;
	switch (status >> 4) {
	case 8: stop(m, channel, a); break;
	case 9:
		if (b) start(m, channel, a, b);
		else stop(m, channel, a);
		break;
	case 0xB: control(m, channel, a, b); break;
	case 0xC: c->program = a & 127; break;
	case 0xE: c->bend = exp2f((float) ((b << 7 | a) - 8192) / 8192 * c->bendRange / 12); break;
	}
}

// One of the chip's samples on: the envelope, a list of an end and a step, added or, by the end's top byte, multiplied
static void advance(const struct Beena* m, struct BeenaVoice* v) {
	v->age++;
	if (v->released) {
		v->level *= number(m, v->zone + Z_RELEASE);
	} else {
		uint32_t const end = beenaGet32(m->tones + (v->step & (TOP - 3)));
		float const by = number(m, v->step + 4u);
		if (end >> 24) v->level *= by;
		else v->level += by;
		if ((end & 0xFFFFFF) && v->age >= (end & 0xFFFFFF)) v->step += 8;
	}
	if (v->level < 0.0001f && (v->released || v->age > 2048)) v->on = false;
	unsigned const vibrato = pointer(m, v->zone + Z_VIBRATO);
	if (vibrato) {   // a wait, and then 16 slopes for a turn
		unsigned const wait = word(m, vibrato), each = word(m, vibrato + 2);
		if (v->age > wait && each) v->sway += number(m, pointer(m, vibrato + 4) + (v->age - wait) / each % 16 * 4);
	}
}

static void voice(const struct Beena* m, struct BeenaVoice* v, int32_t* mix, unsigned count, bool odd) {
	static float const side[17] = { 1, 0.995185f, 0.980785f, 0.95694f, 0.92388f, 0.881921f, 0.83147f, 0.77301f, 0.707107f,
		0.634393f, 0.55557f, 0.471397f, 0.382683f, 0.290285f, 0.19509f, 0.098017f, 0 };   // a quarter turn's cosine
	const struct BeenaChannel* const c = m->s.channels + v->channel;
	const int8_t* const sample = (const int8_t*) m->tones + (word(m, v->zone + Z_START) & TOP);
	unsigned const loop = word(m, v->zone + Z_LOOP), room = TOP + 1 - (word(m, v->zone + Z_START) & TOP);
	unsigned const whole = word(m, v->zone + Z_LENGTH), length = whole < room ? whole : room;
	float const loud = v->gain * (float) c->volume / 127 * (float) c->expression / 127 * 64;
	float const left = loud * side[c->pan >> 3], right = loud * side[16 - (c->pan >> 3)];
	for (unsigned i = 0; i < count && v->on; i++) {
		if (v->place >= length) {
			if (!loop || loop > length) {
				v->on = false;
				return;
			}
			v->place = length - loop + (v->place - length) % loop;
		}
		unsigned const next = v->place + 1 < length ? v->place + 1 : loop ? length - loop : v->place;
		float const at = ((float) sample[v->place] + (float) (sample[next] - sample[v->place]) * (float) v->part / 65536) * v->level;
		mix[i * 2] += (int32_t) (at * left);
		mix[i * 2 + 1] += (int32_t) (at * right);
		v->part += (uint32_t) (v->pitch * c->bend * (1 + v->sway) * 32768);
		v->place += v->part >> 16;
		v->part &= 0xFFFF;
		if ((i & 1) == odd) advance(m, v);
	}
}

void beenaSynth(struct Beena* m, int32_t* mix, unsigned count) {
	if (!m->tones) return;
	bool const odd = m->s.synthOdd;
	for (int i = 0; i < BEENA_VOICES; i++) {
		if (m->s.voices[i].on) voice(m, m->s.voices + i, mix, count, odd);
	}
	m->s.synthOdd = odd != (count & 1);
}
