/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "beena.h"
#include "plug.h"
#include "sets.h"
#include "arm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// An instruction is taken to be two clocks
enum { LINES = 525, STEPS_LINE = 81000000 / 2 / 60 / LINES, DECODED = 1 << 16, SOUND_RATE = 44100, SOUND_FRAME = SOUND_RATE / 60 };

enum { INT_SOUND = 2, INT_FRAME = 4 };

static uint32_t get(const uint8_t* p, int size) {
	return size == 4 ? beenaGet32(p) : size == 2 ? beenaGet16(p) : *p;
}

static void put(uint8_t* p, uint32_t v, int size) {
	for (int i = size; i-- > 0; v >>= 8) p[i] = (uint8_t) v;
}

static void tell(struct Beena* m, char const* what, int size, uint32_t a, uint32_t v) {   // BEENA_DEBUG
	static uint32_t seen[1 << 16][2];
	uint32_t const pc = m->s.cpu.r[15], key = (a ^ pc * 2654435761u) | 1;
	uint32_t i = (key * 2654435761u) >> 16;
	for (int n = 0; n < 64 && seen[i][0] && seen[i][0] != key; n++) i = (i + 1) & 0xFFFF;
	if (seen[i][0] != key) seen[i][0] = key, seen[i][1] = 0;
	if (seen[i][1]++ < 3) fprintf(stderr, "be: %u.%u %s%d %08x = %08x at %08x\n", (unsigned) m->s.frames, (unsigned) m->s.line, what, size * 8, a, v, pc);
}

static uint8_t* memAt(struct Beena* m, uint32_t a) {
	if (a >> 28 == 0xC) return m->ram + (a & (BEENA_RAM - 1));
	if (a >> 28 == 2) return m->s.iram + (a & (BEENA_IRAM - 1));
	return NULL;
}

// Plain registers and the picture chip's memories
static uint8_t* regAt(struct Beena* m, uint32_t a) {
	struct BeenaState* const s = &m->s;
	uint32_t const r = a & 0xFFFF;
	switch (a >> 16) {
	case 0x4000: return s->video + (r & 0xFF);
	case 0x4001: return r < sizeof s->sprites ? s->sprites + r : NULL;
	case 0x4002: return r < sizeof s->palette ? s->palette + r : NULL;
	case 0x4003: return r < sizeof s->scrollY ? s->scrollY + r : NULL;
	case 0x5000: return s->irq + (r & 0xF);
	case 0x5001: return s->pcm + (r & 0x3F);
	case 0x5002: return s->sensors + (r & 0x7F);
	case 0x5003: return s->aux + (r & 0xFF);
	case 0x6002: return s->bus + (r & 0x3F);
	case 0x7000: return s->midi + (r & 0x1F);
	default: return NULL;
	}
}

static const uint8_t* romAt(const struct Beena* m, uint32_t a) {
	if (a >> 28 != 8 && a >> 28 != 10) return NULL;
	unsigned const i = a >> 29 & 1;
	return m->rom[i] ? m->rom[i] + (a & (m->romSize[i] - 1)) : NULL;
}

static int within(int v) { return v < 0 ? 0 : v > 65535 ? 65535 : v; }

// The pen's place as its tablet measures it, or the book's: what the book senses ends a little inside its pages' edges
// (measured by tapping a whole spread and comparing what answered with the page scan)
static uint32_t pen(const struct Beena* m) {
	int x = m->s.pen[0] + 32768, y = m->s.pen[1] + 32768;
	if (m->s.onBook) x = within(x * 109 / 100 - 3670), y = within(y * 118 / 100 - 7670);
	uint32_t const h = (uint32_t) (m->s.onBook ? 0x1B6 - x * (0x1B6 - 0x109) / 65536 : 0x1B8 - x * (0x1B8 - 0x58) / 65536);
	uint32_t const v = (uint32_t) (m->s.onBook ? 0x3B8 - y * (0x3B8 - 0x342) / 65536 : 0x338 - y * (0x338 - 0x248) / 65536);
	return v << 9 | h | (m->buttons & (PLUG_A | PLUG_POINT) ? 0x80000u : 0);
}

static uint32_t sensor(const struct Beena* m, uint32_t r) {
	switch (r) {
	case 0x00: return 7;   // the pen touches
	case 0x08: case 0x0C: case 0x10: return pen(m);
	case 0x2C: return m->s.page > 3 ? 0 : 0xFFFFFFFFu >> (m->s.page * 8);   // a byte a page, FF for one still closed
	case 0x30: return m->s.page < 5 ? 0xFFFF00 : m->s.page == 5 ? 0xFF00 : 0;
	case 0x34: {
		uint32_t v = 0x3FF;
		// The right pad's four directions and its red button, then the left's: L2 makes the D-pad the right one
		static uint16_t const way[4] = { PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT };
		for (int i = 0; i < 4; i++) if (m->buttons & way[i]) v &= ~(1u << (i + (m->buttons & PLUG_L2 ? 0 : 5)));
		if (m->buttons & PLUG_Y) v &= ~(1u << 4);
		if (m->buttons & PLUG_B) v &= ~(1u << 9);
		return v;
	}
	case 0x38: return 3;   // power, and its battery is good
	default: return get(m->s.sensors + r, 4);
	}
}

// A card pulled through the reader: bit 5 the stripe under it, bit 6 turning over as each goes by
static uint32_t readerRead(struct Beena* m) {
	uint32_t v = 0x18;
	if (m->s.reader.stage == 1) {
		v |= 0x20;
		if (!--m->s.reader.left) {
			m->s.reader.stage = 2;
			m->s.reader.left = m->reader->hold;
			m->s.reader.bit = 0;
			m->s.reader.sync = false;
		}
	} else if (m->s.reader.stage == 2) {
		uint32_t const stripe = (uint32_t) m->s.reader.code >> (m->reader->bits - 1 - m->s.reader.bit) & 1;
		if (!--m->s.reader.left) {
			m->s.reader.left = m->reader->hold;
			m->s.reader.sync = !m->s.reader.sync;
			if (!m->reader->apart || !m->s.reader.sync) m->s.reader.bit++;
			if (m->s.reader.bit == m->reader->bits) m->s.reader.stage = 0, m->s.reader.sync = false;
		}
		v |= stripe << 5 | (uint32_t) m->s.reader.sync << 6;
	}
	return v;
}

static uint32_t clockRead(const struct Beena* m, uint32_t r) {
	// Seconds since midnight on Saturday, 1 January 2005
	static uint8_t const month[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	uint32_t const t = (uint32_t) (m->s.frames / 60) + m->s.began;
	uint32_t day = t / 86400, year = 5, n = 0;
	uint32_t const week = (day + 6) % 7;
	while (day >= (year % 4 ? 365u : 366u)) day -= year++ % 4 ? 365u : 366u;
	for (; n < 11; n++) {
		uint32_t const days = month[n] + (n == 1 && !(year % 4) ? 1u : 0u);
		if (day < days) break;
		day -= days;
	}
	uint32_t const v[7] = { t % 60, t / 60 % 60, t / 3600 % 24, day + 1, week, n + 1, year };
	return r / 4 < 7 ? v[r / 4] : 0;
}

static uint32_t regRead(struct Beena* m, uint32_t a) {
	struct BeenaState* const s = &m->s;
	uint32_t const r = a & 0xFFFC;
	switch (a >> 16) {
	case 0x4000:
		if ((r & 0xFF) == 4) return (20 + s->line) << 16;
		break;
	case 0x5000:
		if ((r & 0xF) == 4) return s->pending;
		break;
	case 0x5001:
		if (!(r & 0x3F)) return get(s->pcm + 4, 4) ? 0xF : 0;
		if ((r & 0x3F) == 4 && s->queueCount > 0x1FE) return get(s->pcm + 4, 4) & ~1u;
		if ((r & 0x3F) == 0x1C) return s->queueCount < 0x1FF ? s->queueCount : 0x1FF;
		break;
	case 0x5002: return sensor(m, r & 0x7F);
	case 0x5003:
		if ((r & 0xFF) == 0x0C) {
			uint32_t v = 0;
			for (int i = 0; m->keys && i < 6; i++) if (m->keys[i] && !(m->buttons & m->keys[i])) v |= 1u << i;
			// `tvochken` turns its reader off with a byte at +8
			return m->reader && (!m->keys || !(s->aux[0x0B])) ? v | readerRead(m) : m->reader ? v | 0x18 : v;
		}
		if ((r & 0xFF) == 0xBC) return s->eeprom.out && s->eeprom.sda;
		break;
	case 0x6000: return clockRead(m, r & 0xFF);
	case 0x7000:
		if (!(r & 0x1F)) return beenaMidiStatus(m);
		break;
	}
	uint8_t const* const p = regAt(m, a & ~3u);
	return p ? get(p, 4) : 0;
}

static uint32_t alignedRead(struct Beena* m, uint32_t a, int size) {
	uint8_t const* const p = memAt(m, a);
	if (p) return get(p, size);
	uint8_t const* const c = romAt(m, a);
	if (c) return get(c, size);
	if (a < 0x20000) return get(m->bios + a, size);
	if (a >> 28 < 4 || a >> 28 > 7) return size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFF : 0xFF;
	m->touched = true;
	uint32_t const v = regRead(m, a) >> (8 * (4 - size - (int) (a & 3)));
	if (m->debug) tell(m, "r", size, a, v);
	return size == 4 ? v : size == 2 ? v & 0xFFFF : v & 0xFF;
}

// The ARM7TDMI turns a misaligned load's value, and cartridges keep maps at odd addresses whose flag only shows that way
static uint32_t busRead(struct Beena* m, uint32_t address, int size) {
	uint32_t const off = address & (uint32_t) (size - 1), v = alignedRead(m, address - off, size);
	return off ? v >> (8 * off) | v << (32 - 8 * off) : v;
}

static void play(struct Beena* m, uint32_t v) {
	struct BeenaState* const s = &m->s;
	if (s->queueCount < BEENA_QUEUE) s->queue[(s->queueAt + s->queueCount++) % BEENA_QUEUE] = (int16_t) v;
}

static void busWrite(struct Beena* m, uint32_t address, uint32_t v, int size) {
	struct BeenaState* const s = &m->s;
	uint32_t const a = address & ~(uint32_t) (size - 1);
	uint8_t* const p = memAt(m, a);
	m->touched = true;
	if (p) {
		put(p, v, size);
		return;
	}
	if (m->debug && a >> 16 != 0x4001 && a >> 16 != 0x4002 && a >> 16 != 0x4003) tell(m, "w", size, a, v);
	uint8_t* const r = regAt(m, a);
	if (!r) return;
	if (a >> 16 == 0x5000 && (a & 0xC) == 4) {   // acknowledged
		s->pending &= ~v;
		return;
	}
	put(r, v, size);
	uint32_t const word = get(regAt(m, a & ~3u), 4);
	switch (a >> 16) {
	case 0x4002:
		beenaColour(m, (a & 0x1FF) >> 1);
		if (size == 4) beenaColour(m, ((a & 0x1FF) >> 1) + 1);
		break;
	case 0x5001:
		if ((a & 0x3C) == 4 && (word & 0x78) == 0x78) s->queueAt = s->queueCount = 0;   // a new stream
		if ((a & 0x3C) == 0xC || (a & 0x3C) == 0x10) {
			if (size == 4) play(m, v >> 16);
			play(m, v);
		}
		break;
	case 0x5003:
		if ((a & 0xFC) == 0xC0) i2cMemLines(&s->eeprom, word & 1, word & 2);
		break;
	case 0x7000:
		if ((a & 0x1C) == 4) beenaMidiControl(m, word);
		if ((a & 0x1C) == 8) beenaMidiPut(m, word);
		if ((a & 0x1C) == 0xC) beenaMidiDirect(m, word);
		break;
	}
}

static uint32_t codeRead(struct Beena* m, uint32_t a, int size) {
	if ((a & ~0xFFFu) + 1 != m->codePage) {
		uint32_t const page = a & ~0xFFFu;
		uint8_t const* p = page < 0x20000 ? m->bios + page : memAt(m, page);
		if (!p) p = romAt(m, page);
		if (!p) {
			if (m->debug) {
				fprintf(stderr, "be: lost at %08x, r0-r15:", a);
				for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", m->s.cpu.r[i]);
				fputc('\n', stderr);
				exit(3);
			}
			return 0;
		}
		m->codePage = page + 1;
		m->code = p;
	}
	return get(m->code + (a & 0xFFF), size);
}

static uint32_t waiting(const struct Beena* m) { return m->s.pending & beenaGet32(m->s.irq + 8); }

#define ARM_FIQ 1
#define ARM_CTX struct Beena*
#define ARM_CPU_TYPE struct BeenaCpu
#define ARM_CPU(m) (&(m)->s.cpu)
#define ARM(name) beena_##name
#define ARM_READ(m, address, size, seq) ((void) (seq), busRead(m, address, size))
#define ARM_WRITE(m, address, value, size, seq) ((void) (seq), busWrite(m, address, value, size))
#define ARM_FETCH(m, address, thumb) codeRead(m, address, (thumb) ? 2 : 4)
#define ARM_IDLE(m) ((void) 0)
#define ARM_CODE16(m, address) codeRead(m, address, 2)
#define ARM_CODE32(m, address) codeRead(m, address, 4)
#define ARM_JUMPED(m, pc) ((void) 0)
#define ARM_FETCH_NEEDED(m, pc, thumb) true
#define ARM_BLOCK_ADDRESS(m, address) ((address) & ~3u)
#define ARM_IRQ_LINE(m) ((waiting(m) & ~(uint32_t) INT_SOUND) != 0)
#define ARM_FIQ_LINE(m) ((waiting(m) & INT_SOUND) != 0)
#define ARM_IRQ_TAKEN(m, pc) ((void) 0)
#define ARM_DECODED(m, address) (&(m)->decoded[(address) >> 1 & (DECODED - 1)])
#define ARM_STEP_HOOK(m) ((void) 0)
#define ARM_STEP_TRAP(m, pc) ((void) 0)
#define ARM_VECTOR_BASE(m) 0u
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "arm-psr.inc"
#include "arm-flags.inc"
#include "arm-decode.inc"
#include "arm-step.inc"
#include "arm-run.inc"
#pragma GCC diagnostic pop

void beenaRom(struct Beena* m, const uint8_t* rom, size_t size, unsigned place) {
	if (size < 0x1000 || size & (size - 1)) return;
	if (!place) place = beenaGet32(rom + 0xDC) >> 28 == 10 ? 10 : 8;
	m->rom[place == 10] = rom;
	m->romSize[place == 10] = (uint32_t) size;
}

bool beenaInit(struct Beena* m, const uint8_t* bios, const uint8_t* tones) {
	memset(m, 0, sizeof *m);
	m->bios = bios;
	m->tones = tones;
	m->ram = calloc(1, BEENA_RAM);
	m->decoded = calloc(DECODED, sizeof *m->decoded);
	m->debug = getenv("BEENA_DEBUG") != NULL;
	m->s.eeprom.size = 2048;
	memset(m->s.eeprom.data, 0xFF, sizeof m->s.eeprom.data);
	if (m->ram && m->decoded) {
		for (int i = 0; i < DECODED; i++) m->decoded[i].address = ~0u;
		return true;
	}
	beenaFree(m);
	return false;
}

void beenaFree(struct Beena* m) {
	free(m->ram);
	free(m->decoded);
	m->ram = NULL;
	m->decoded = NULL;
}

void beenaReset(struct Beena* m) {
	struct I2cMem const kept = m->s.eeprom;
	memset(&m->s, 0, sizeof m->s);
	m->s.eeprom = kept;
	i2cMemReset(&m->s.eeprom, 2048);
	memset(m->ram, 0, BEENA_RAM);
	put(m->s.video + 0x10, 0x200, 4);
	beenaMidiReset(m);
	m->s.began = 12 * 3600;   // (noon, unless told the time)
	m->width = BEENA_WIDTH;
	m->height = BEENA_HEIGHT;
	m->codePage = 0;
	m->s.cpu.mode = MODE_SUPERVISOR;
	m->s.cpu.cpsr = MODE_SUPERVISOR | PSR_I | PSR_F;
	m->s.cpu.r[15] = 4;
	beena_stepReset(m);
}

void beenaLoaded(struct Beena* m) {
	beena_Loaded(m);
	i2cMemLoaded(&m->s.eeprom);
	m->codePage = 0;
	m->s.queueAt %= BEENA_QUEUE;
	if (m->s.queueCount > BEENA_QUEUE) m->s.queueCount = 0;
	m->s.music.at %= BEENA_MIDI_QUEUE;
	if (m->s.music.count > BEENA_MIDI_QUEUE) m->s.music.count = 0;
	if (!m->s.music.tempo) m->s.music.tempo = 500000;
}

static void lineRun(struct Beena* m) {
	uint32_t turn[17] = { 0 };   // the registers at the last jump back
	m->touched = true;
	for (int i = 0; i < STEPS_LINE; i++) {
		uint32_t const from = m->s.cpu.r[15];
		beena_stepInstruction(m);
		if (m->s.cpu.r[15] < from) {   // a loop that comes back with nothing changed waits: on to the next line
			if (!m->touched && turn[16] == m->s.cpu.cpsr && !memcmp(turn, m->s.cpu.r, 16 * sizeof *turn) && !waiting(m)) break;
			memcpy(turn, m->s.cpu.r, 16 * sizeof *turn);
			turn[16] = m->s.cpu.cpsr;
			m->touched = false;
		}
	}
}

// The queue's next sample: the stream's at 8 or 16 kHz
static void sampleNext(struct Beena* m) {
	struct BeenaState* const s = &m->s;
	s->lastSample = s->nextSample;
	s->nextSample = 0;
	if (s->queueCount) {
		s->nextSample = s->queue[s->queueAt];
		s->queueAt = (s->queueAt + 1) % BEENA_QUEUE;
		s->queueCount--;
	}
}

static void soundRun(struct Beena* m, int32_t* mix, unsigned count) {
	struct BeenaState* const s = &m->s;
	uint32_t const rate = get(s->pcm + 4, 4) & 2 ? 16000 : 8000;
	int32_t const volume = (int32_t) (get(s->pcm + 0x18, 4) >> 20 & 0x1FF);
	for (unsigned i = 0; i < count; i++) {
		s->samplePart += rate;
		if (s->samplePart >= SOUND_RATE) {
			s->samplePart -= SOUND_RATE;
			sampleNext(m);
		}
		int32_t const v = s->lastSample + (s->nextSample - s->lastSample) * (int32_t) (s->samplePart >> 4) / (SOUND_RATE >> 4);
		mix[i * 2] += v * (volume < 345 ? volume : 345) / 345;
		mix[i * 2 + 1] += v * (volume < 345 ? volume : 345) / 345;
	}
	if (s->queueCount < 0x100) s->pending |= INT_SOUND;
	beenaSynth(m, mix, count);
}

static void hand(struct Beena* m) {
	uint16_t const pressed = m->buttons & (uint16_t) ~m->s.held;
	// With R2 held a card is in hand: L and R take another, A pulls it through the reader
	m->s.reader.shown = m->reader && m->buttons & PLUG_R2;
	if (m->s.reader.shown) {
		unsigned const n = m->reader->count;
		if (pressed & PLUG_R) m->s.reader.card = (uint8_t) ((m->s.reader.card + 1) % n);
		if (pressed & PLUG_L) m->s.reader.card = (uint8_t) ((m->s.reader.card + n - 1) % n);
		if (pressed & PLUG_A && !m->s.reader.stage) {
			m->s.reader.code = plugCards[m->reader->first + m->s.reader.card].code;
			m->s.reader.stage = 1;
			m->s.reader.left = 10;
		}
		m->s.held = m->buttons;
		m->buttons = 0;
		return;
	}
	if (!m->keys) {
		if (pressed & PLUG_R && m->s.page < 6) m->s.page++;
		if (pressed & PLUG_L && m->s.page > 0) m->s.page--;
		if (pressed & PLUG_SELECT) m->s.onBook = !m->s.onBook;
	}
	m->s.held = m->buttons;
	// The stick moves the pen, faster the further it's held; a touch puts it down where it is
	if (m->s.penShown) m->s.penShown--;
	for (int i = 0; i < 2 && !m->keys; i++) {
		int const v = m->stick[i] / 256, place = m->s.pen[i] + v * abs(v) / 14;
		if (m->buttons & PLUG_POINT) m->s.pen[i] = m->stick[i];
		else if (abs(v) > 20) m->s.pen[i] = place < -32768 ? -32768 : place > 32767 ? 32767 : place, m->s.penShown = 120;
	}
}

size_t beenaRunFrame(struct Beena* m, uint32_t* picture, int16_t* sound, size_t max) {
	struct BeenaState* const s = &m->s;
	bool const high = get(s->video + 0x10, 4) & 0x200;
	m->width = high ? BEENA_WIDTH : BEENA_WIDTH / 2;
	m->height = high ? BEENA_HEIGHT : BEENA_HEIGHT / 2;
	m->picture = picture;
	hand(m);
	int32_t mix[SOUND_FRAME * 2] = { 0 };
	unsigned made = 0;
	for (s->line = 0; s->line < LINES; s->line++) {
		if (s->line == BEENA_HEIGHT) {
			s->video[3] ^= 0x10;
			s->pending |= INT_FRAME;
		}
		lineRun(m);
		if (s->line < BEENA_HEIGHT && (high || !(s->line & 1))) beenaLine(m, high ? s->line : s->line / 2);
		unsigned const due = (s->line + 1) * SOUND_FRAME / LINES;
		soundRun(m, mix + made * 2, due - made);
		made = due;
		beenaMidiRun(m, (s->line * 2 + 2) * 1000000 / 120 / LINES - s->line * 2 * 1000000 / 120 / LINES);
	}
	s->line = 0;
	s->frames++;
	if (m->debug && s->frames % 300 == 0) fprintf(stderr, "be: events off %u on %u control %u program %u bend %u, page %u, video %08x %08x %08x %08x %08x\n", m->events[0], m->events[1], m->events[3], m->events[4], m->events[6], s->page,
		get(s->video + 0x10, 4), get(s->video + 0x20, 4), get(s->video + 0x24, 4), get(s->video + 0x28, 4), get(s->video + 0x2C, 4));
	if (m->debug) fprintf(stderr, "be: frame %u at %08x cpsr %08x lr %08x sp %08x\n", (unsigned) s->frames, s->cpu.r[15], s->cpu.cpsr, s->cpu.r[14], s->cpu.r[13]);
	size_t const n = made < max ? made : max;
	for (size_t i = 0; i < n * 2; i++) sound[i] = (int16_t) (mix[i] < -32768 ? -32768 : mix[i] > 32767 ? 32767 : mix[i]);
	return n;
}
