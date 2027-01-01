/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "beena.h"

#include <string.h>

// The music chip's sequencer: it takes a MIDI file's track, four bytes a write, and keeps its time by itself

enum { CONTROL_HOLD = 1, CONTROL_PLAY = 2, CONTROL_CLEAR = 4 };

static void event(struct Beena* m, uint8_t status, uint8_t a, uint8_t b) {
	if (m->debug) m->events[status >> 4 & 7]++;
	beenaNote(m, status, a, b);
}

static void clear(struct BeenaMidi* s) {
	s->at = s->count = 0;
	s->stage = 0;
	s->running = 0;
	s->value = s->wait = 0;
	s->part = 0;
	s->ended = false;
}

void beenaMidiReset(struct Beena* m) {
	memset(&m->s.music, 0, sizeof m->s.music);
	m->s.music.tempo = 500000;
	beenaSynthReset(m);
}

uint32_t beenaMidiStatus(const struct Beena* m) {
	const struct BeenaMidi* const s = &m->s.music;
	return 0x400 | (s->count > BEENA_MIDI_QUEUE - 4 ? 2 : 0) | (s->count && !s->ended ? 4 : 0);
}

void beenaMidiControl(struct Beena* m, uint32_t v) {
	if (v & CONTROL_CLEAR) {
		clear(&m->s.music);
		m->s.music.tempo = 500000;
		if (v & CONTROL_HOLD) for (uint8_t i = 0; i < 16; i++) event(m, 0xB0 | i, 123, 0);
	}
}

void beenaMidiPut(struct Beena* m, uint32_t word) {
	struct BeenaMidi* const s = &m->s.music;
	for (int i = 24; i >= 0 && s->count < BEENA_MIDI_QUEUE; i -= 8) {
		s->queue[(s->at + s->count++) % BEENA_MIDI_QUEUE] = (uint8_t) (word >> i);
	}
}

void beenaMidiDirect(struct Beena* m, uint32_t word) {
	if (word >> 31) event(m, (uint8_t) (word >> 24), word >> 16 & 127, word >> 8 & 127);
}

// What a byte of the track completes, a stage at a time, since the queue may run dry anywhere
enum { TIME, STATUS, DATA_A, DATA_B, META, LENGTH, BODY };

static void step(struct Beena* m, uint8_t v) {
	struct BeenaMidi* const s = &m->s.music;
	switch (s->stage) {
	case TIME:
		s->value = s->value << 7 | (v & 127);
		if (v & 128) return;
		s->wait = s->value;
		s->value = 0;
		s->stage = STATUS;
		return;
	case STATUS:
		if (v == 0xFF) {
			s->stage = META;
			return;
		}
		if (v == 0xF0 || v == 0xF7) {
			s->meta = 0;
			s->stage = LENGTH;
			return;
		}
		if (v & 128) {
			s->running = v;
			s->stage = DATA_A;
			return;
		}
		if (!s->running) return;
		// The last status again
		// fall through
	case DATA_A:
		if ((s->running & 0xE0) == 0xC0) {
			event(m, s->running, v, 0);
			s->stage = TIME;
			return;
		}
		s->first = v;
		s->stage = DATA_B;
		return;
	case DATA_B:
		event(m, s->running, s->first, v);
		s->stage = TIME;
		return;
	case META:
		s->meta = v;
		s->stage = LENGTH;
		return;
	case LENGTH:
		s->value = s->value << 7 | (v & 127);
		if (v & 128) return;
		s->length = s->value;
		s->value = 0;
		s->stage = s->length ? BODY : TIME;
		if (s->meta == 0x2F) s->ended = true;
		return;
	case BODY:
		s->value = s->value << 8 | v;
		if (--s->length) return;
		if (s->meta == 0x51 && (s->value & 0xFFFFFF)) s->tempo = s->value & 0xFFFFFF;
		s->value = 0;
		s->stage = TIME;
		return;
	}
}

void beenaMidiRun(struct Beena* m, unsigned microseconds) {
	struct BeenaMidi* const s = &m->s.music;
	uint32_t const control = beenaGet32(m->s.midi + 4), division = beenaGet32(m->s.midi + 0x18) & 0x7FFF;
	if ((control & 7) != CONTROL_PLAY || !division || s->ended) return;
	s->part += (uint64_t) microseconds * division;
	for (;;) {
		if (s->stage == STATUS && s->wait) {
			if (s->part < s->tempo) return;
			uint64_t const ticks = s->part / s->tempo, n = ticks < s->wait ? ticks : s->wait;
			s->part -= n * s->tempo;
			s->wait -= (uint32_t) n;
			if (s->wait) return;
		}
		if (!s->count || s->ended) {
			if (s->stage != STATUS) s->part = 0;
			return;
		}
		uint8_t const v = s->queue[s->at];
		s->at = (s->at + 1) % BEENA_MIDI_QUEUE;
		s->count--;
		step(m, v);
	}
}
