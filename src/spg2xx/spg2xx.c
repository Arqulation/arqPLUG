/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "spg2xx.h"

#include "../plug.h"

#include <stdlib.h>
#include <string.h>

enum {
	CLOCK = 27000000,
	// I/O registers (0x3d00 on)
	IO_TIMEBASE = 0x10, IO_TIMER_A = 0x12, IO_TIMER_A_CTRL = 0x13, IO_TIMER_A_CLEAR = 0x15, IO_TIMER_B = 0x16,
	IO_TIMER_B_CTRL = 0x17, IO_TIMER_B_ON = 0x18, IO_TIMER_B_CLEAR = 0x19, IO_TIMER_B_COUNT = 0x1B, IO_LINE = 0x1C,
	IO_INT_ENABLE = 0x21, IO_INT_STATUS = 0x22, IO_EXT_MEMORY = 0x23, IO_ADC_CTRL = 0x25, IO_ADC_PAD = 0x26,
	IO_ADC_DATA = 0x27, IO_NTSC_PAL = 0x2B, IO_RANDOM = 0x2C, IO_FIQ_SELECT = 0x2E,
	IO_DS = 0x2F, IO_UART_CTRL = 0x30, IO_UART_STATUS = 0x31, IO_UART_BAUD = 0x33, IO_UART_TX = 0x35, IO_UART_RX = 0x36, IO_SPI_CTRL = 0x40, IO_SPI_TX_STATUS = 0x41,
	IO_SPI_TX = 0x42, IO_SPI_RX_STATUS = 0x43, IO_SPI_RX = 0x44, IO_SPI_MISC = 0x45, IO_SIO_SETUP = 0x50,
	IO_SIO_STATUS = 0x51, IO_SIO_CONTROL = 0x52, IO_SIO_DATA = 0x54,
	// Video registers (0x2800 on)
	V_LINE = 0x38, V_INT_ENABLE = 0x62, V_INT_STATUS = 0x63, V_SPRITE_CTRL = 0x42,
};

static bool pal(const struct Spg2xx* m) {
	return m->board->flags & PLUG_BOARD_PAL;
}

static unsigned lines(const struct Spg2xx* m) {
	return pal(m) ? SPG_LINES_PAL : SPG_LINES;
}

static uint32_t lineStart(const struct Spg2xx* m, unsigned line) {
	return (uint32_t) ((uint64_t) line * (CLOCK / (pal(m) ? 50 : 60)) / lines(m));
}

static void tickSet(struct SpgState* s, unsigned which, uint32_t hz) {
	struct SpgTick* const t = &s->tick[which];
	t->period = hz ? ((uint64_t) CLOCK << 16) / hz : 0;
	t->next = (s->clock << 16) + t->period;
	s->tickArmed = true;
}

// The SPI port's interrupt: a status word's flag (bit 15) with its own enable (bit 14). The games with a touch panel
// take it with 0x3D21 at zero
static bool spiInterrupt(const struct SpgState* s) {
	return (s->io[IO_SPI_RX_STATUS] & 0xC000) == 0xC000 || (s->io[IO_SPI_TX_STATUS] & 0xC000) == 0xC000;
}

// The CPU's interrupt lines from the I/O and video blocks' status and enables
static unsigned irqLines(const struct Spg2xx* m, bool* fiq) {
	const struct SpgState* const s = &m->s;
	unsigned const io = s->io[IO_INT_STATUS] & s->io[IO_INT_ENABLE];
	unsigned lines = 0;
	if (m->spg110) {
		// The SPG110 routes the same sources to other lines, with its sound on the FIQ
		lines |= (io & 0x0C00) ? 1u << 3 : 0;
		lines |= (io & 0x7300) ? 1u << 4 : 0;
		lines |= (io & 0x0070) ? 1u << 5 : 0;
		lines |= (io & 0x008B) ? 1u << 6 : 0;
		lines |= spg110Irq(s) ? 1 : 0;
		*fiq = spgSoundIrq(&s->sound);
		return lines;
	}
	lines |= (io & 0x0C00) ? 1u << 2 : 0;
	lines |= (io & 0x6100) || ((m->portChip & PLUG_CHIP_TOUCH) && spiInterrupt(s)) ? 1u << 3 : 0;
	lines |= (io & 0x1200) ? 1u << 5 : 0;
	lines |= (io & 0x0070) ? 1u << 6 : 0;
	lines |= (io & 0x008B) ? 1u << 7 : 0;
	lines |= spgSoundIrq(&s->sound) ? 1u << 4 : 0;
	bool const video = s->video[V_INT_STATUS] & s->video[V_INT_ENABLE];
	*fiq = (video && s->fiqSelect == 0) || spgSoundFiq(&s->sound);
	if (video && s->fiqSelect != 0) {
		lines |= 1;
	}
	return lines;
}

// A port's pins: the buffer driven out where the direction says output (inverted where its attribute is
// clear), the board's lines read in elsewhere, special function pins left out
// A key chip's answer to each query, and how long it stays busy after one (docs/notes/key-chip.md)
static uint8_t const keyAnswers[16] = { 4, 13, 10, 8, 7, 6, 11, 15, 2, 12, 5, 14, 3, 0, 1, 9 };
// A sequence chip's value before its first request and after each, and how long pin 0 must be high
// before a fall counts as a request (docs/notes/sequence-chip.md)
static uint8_t const sequenceValues[7] = { 0x20, 0x15, 0x20, 0x2A, 0x09, 0x20, 0x20 };
// A check chip's clock edges, from its first rise: those it takes the word's bytes on, the first with its answer, and
// all of them
enum { CHECK_LOW = 1, CHECK_HIGH, CHECK_ANSWER = 4, CHECK_EDGES };
// A 93C66's write or erase: 2 ms (its datasheet gives only a 5 ms maximum)
enum { MICROWIRE_BUSY = CLOCK / 500 };
enum { KEY_BUSY = CLOCK / 50000, SEQUENCE_HELD = CLOCK / 500000, CONTROLLER_TURN = CLOCK / 10000 };
enum { CONTROLLER_IDLE, CONTROLLER_REPLYING, CONTROLLER_SENT };

static uint16_t mousePins(const struct SpgState* s) {
	static uint8_t const phases[4] = { 0, 1, 3, 2 };
	return (uint16_t) (phases[s->keyboardQueue[0] & 3] << 8 | phases[s->keyboardQueue[1] & 3] << 10);
}

// Whether a port pin, numbered as in PlugPorts, is an output driving low
static bool drivenLow(const struct SpgState* s, unsigned pin) {
	uint16_t const* const r = &s->io[1 + 5 * ((pin - 1) / 16)];
	uint16_t const level = (uint16_t) (r[1] ^ (r[2] & ~r[3]));
	return (r[2] & ~level) >> (pin - 1) % 16 & 1;
}

static bool speechWave(const struct SpgState* s);
// Two pads' receiver (docs/notes/remotes.md): port A pins 8 and 9 both high rest it, each time pin 9 then rises or
// pin 8 falls is the next button's turn, and with pin 9 low that button pulls its pad's line low. It uses the key
// chip's fields: the two pins as last seen, and whose turn it is
#define shiftedPins keyQuery
// The guitar's (shredmjr): pin 8 rising is the first button's turn, and pin 9 rising the next one's.
#define shiftedTurn keyEdges

static void shiftedWritten(const struct Spg2xx* m, struct SpgState* s) {
	uint8_t const pins = (uint8_t) ((s->io[2] ^ (s->io[3] & ~s->io[4])) >> 8 & 3);
	if (pins == s->shiftedPins) {
		return;
	}
	uint8_t const risen = pins & ~s->shiftedPins;
	s->shiftedPins = pins;
	if (m->portChip & PLUG_CHIP_STRUMMED) {
		s->shiftedTurn = (uint8_t) (risen & 1 ? 0 : s->shiftedTurn + (risen >> 1));
	} else if (pins == 3) {
		s->shiftedTurn = 0xFF;
	} else if (pins == 2) {
		s->shiftedTurn++;
	}
}

static bool shiftedDown(const struct Spg2xx* m) {
	static uint16_t const order[8] = { PLUG_A, PLUG_B, PLUG_SELECT, PLUG_START, PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT };
	static uint16_t const guitar[8] = { PLUG_DOWN, PLUG_UP, PLUG_R, PLUG_X, PLUG_Y, PLUG_B, PLUG_A, PLUG_L };
	if (m->portChip & PLUG_CHIP_STRUMMED) {
		return m->s.shiftedTurn < 8 && (m->held & guitar[m->s.shiftedTurn]);
	}
	return m->s.shiftedPins < 2 && m->s.shiftedTurn < 8 && (m->held & order[m->s.shiftedTurn]);
}

static uint16_t portPins(struct Spg2xx* m, unsigned port) {
	uint16_t const* const r = &m->s.io[1 + 5 * port];
	uint16_t const buffer = r[1], dir = r[2], attr = r[3], special = r[4];
	uint16_t const out = (uint16_t) ((buffer ^ (dir & ~attr)) & ~special);
	// A pin the board leaves alone reads the chip's pull, up or down as the buffer bit says, unless the
	// attribute bit floats it (GPL162002A guide, section 5.3)
	uint16_t const driven = m->ports->driven[port];
	uint16_t in = (uint16_t) ((m->pins[port] & driven) | (~driven & ((buffer & ~attr) | (m->pins[port] & attr))));
	for (unsigned i = 0; i < 12; i++) {
		// A key on a grid pulls its pin low while the pin across it is driven low
		unsigned const row = m->ports->row[i];
		if (row && (m->held >> i & 1) && m->ports->port[i] == port && drivenLow(&m->s, row)) {
			in &= (uint16_t) ~m->ports->mask[i];
		}
	}
	for (unsigned i = 0; m->extra >> i; i++) {
		unsigned const pin = m->keys->pin[i];
		if ((m->extra >> i & 1) && pin && (pin - 1) / 16 == port && drivenLow(&m->s, m->keys->across[i])) {
			in &= (uint16_t) ~(1u << (pin - 1) % 16);
		}
	}
	const struct PlugBoard* const b = m->board;
	if (port == b->eepromPort && (b->flags & PLUG_BOARD_MICROWIRE)) {
		in = (uint16_t) ((in & ~(1u << b->eepromDo)) | (mwMemOut(&m->s.microwire, m->s.clock) ? 1u << b->eepromDo : 0));
	} else if (port == b->eepromPort && b->eeprom) {
		in = (uint16_t) ((in & ~(1u << b->eepromSda)) | (m->s.eeprom.out ? 1u << b->eepromSda : 0));
	}
	if (m->serialPort && port == m->serialPort - 1u) {
		in = (uint16_t) ((in & ~1u) | m->s.serialOut);
	}
	if ((m->portChip & PLUG_CHIP_MOUSE) && port == 0) {
		in = (uint16_t) ((in & ~0x0F00u) | mousePins(&m->s));
	}
	if ((m->portChip & PLUG_CHIP_KEYBOARD) && port == 2) {
		in = (uint16_t) ((in & ~3u) | m->s.keyboardClock | m->s.keyboardData << 1);
	}
	if ((m->portChip & PLUG_CHIP_REPLY) && port == 2) {
		in = (uint16_t) ((in & ~0x200u) | (m->s.replyOut >> m->s.replyBits & 1) << 9);
	}
	if ((m->portChip & PLUG_CHIP_SPEECH) && port == 2) {
		bool const bit = m->s.speechOut << m->s.speechBit & 0x8000;
		in = (uint16_t) ((in & ~0xC00u) | (speechWave(&m->s) ? 0x400 : 0) | (bit ? 0x800 : 0));
	}
	if ((m->portChip & PLUG_CHIP_CONTROLLERS) && port == 0) {
		struct SpgState* const s = &m->s;
		bool line = s->controllerSelected;
		if (s->controllerMode == CONTROLLER_REPLYING && s->clock >= s->controllerReady) {
			line = !s->controllerSelected;
		} else if (s->controllerMode == CONTROLLER_SENT) {
			line = false;
		}
		in = (uint16_t) ((in & ~1u) | line);
	}
	if ((m->portChip & (PLUG_CHIP_SHIFTED | PLUG_CHIP_STRUMMED)) && port == 0) {
		in = (uint16_t) ((in | 0x1C00) & ~(shiftedDown(m) ? 0x0400u : 0u));
	}
	if ((m->portChip & PLUG_CHIP_CONTROLLERS) && port == 1) {
		in = (uint16_t) ((in & ~0x3Fu) | 1);
	}
	if ((m->portChip & PLUG_CHIP_SEQUENCE) && port == 0) {
		unsigned const v = sequenceValues[m->s.sequenceStep];
		in = (uint16_t) ((in & ~0xF007u) | (v & 3) << 1 | (v << 10 & 0xF000));
	}
	if ((m->portChip & PLUG_CHIP_KEY) && port == 0) {
		struct SpgState* const s = &m->s;
		if (s->keyBusy && s->clock >= s->keyBusy) {
			s->keyBusy = 0;
			s->keyEdges = 0;
		}
		bool const busy = s->keyBusy != 0;
		in = (uint16_t) ((in & ~0x20u) | (busy ? 0x20u : 0));
		if (!busy && s->keyAsked && s->keyEdges >= 13) {
			in = (uint16_t) ((in & ~0xFu) | keyAnswers[s->keyQuery & 15]);
		} else if (!busy && !s->keyAsked && s->keyEdges >= 2 && s->keyEdges <= 5) {
			in = (uint16_t) ((in & ~0xFu) | (~m->keyPressed >> 4 * (s->keyEdges - 2) & 0xF));
		}
	}
	if ((m->portChip & PLUG_CHIP_CHECK) && port == 0 && !m->s.keyClock) {
		in |= 0x7F80;  // the second player's buttons, which nothing presses
	}
	if ((m->portChip & PLUG_CHIP_CHECK) && port == 0 && m->s.keyEdges >= CHECK_ANSWER) {
		unsigned const byte = m->s.keyEdges == CHECK_ANSWER ? m->s.replyOut & 0xFF : m->s.replyOut >> 8;
		in = (uint16_t) ((in & ~0x7F80u) | byte << 7);
	}
	if (m->pulse && port == m->pulse->port && m->s.pulseRunning) {
		struct SpgState* const s = &m->s;
		for (unsigned i = 0; i < 2 && m->pulse->halfMs[i]; i++) {
			uint64_t const half = (uint64_t) CLOCK * m->pulse->halfMs[i] / 1000;
			while (s->clock >= s->pulseNext[i]) {
				s->pulseLevel[i] = !s->pulseLevel[i];
				s->pulseNext[i] += half;
			}
			in = (uint16_t) ((in & ~(1u << m->pulse->out[i])) | (unsigned) s->pulseLevel[i] << m->pulse->out[i]);
		}
	}
	return (uint16_t) ((out & dir) | (in & ~dir));
}

// Where the board's bank lines move the ROM: a line on an output follows it, one on an input follows the
// chip's pull (or rests high), one left floating reads low. Flipping lines change at a rising edge.
static void bankUpdate(struct Spg2xx* m, bool reset) {
	const struct PlugBoard* const b = m->board;
	struct SpgState* const s = &m->s;
	s->bankWhole = s->bankUpper = 0;
	for (unsigned i = 0; i < b->bankLines; i++) {
		const struct PlugBankLine* const l = &b->bank[i];
		uint16_t const mask = (uint16_t) (1u << i);
		bool level = true;
		if (l->pin < 16) {
			uint16_t const* const r = &s->io[1 + 5 * l->port];
			uint16_t const buffer = r[1], dir = r[2], attr = r[3], special = r[4];
			uint16_t const bit = (uint16_t) (1u << l->pin);
			if (dir & ~special & bit) {
				level = (buffer ^ (dir & ~attr)) & bit;
			} else if ((l->flags & PLUG_LINE_KEPT) && !reset) {
				level = (s->bankLevels & mask) != 0;
			} else {
				// (a flipping line's flag is where it starts, and undriven it rests low, so its first rise counts)
				level = ((l->flags & PLUG_LINE_HIGH) && !(l->flags & PLUG_LINE_FLIP)) || (buffer & ~attr & bit);
			}
		}
		if (l->flags & (PLUG_LINE_LATCHED | PLUG_LINE_RAM)) {
			uint16_t const* const r = &s->io[1 + 5 * l->port];
			bool const open = (l->flags & PLUG_LINE_RAM)
			                      ? (s->cpu.r[UNSP_SR] & 0x3F) == 0 && s->cpu.r[UNSP_PC] < 0x2800
			                      : (r[2] & ~r[4] & 0xFF) == 0xFF && ((r[1] ^ (r[2] & ~r[3])) & 0xFF) == 0;
			if (reset) {
				level = (l->flags & PLUG_LINE_HIGH) != 0;
			} else if (!open) {
				level = (s->bankLevels & mask) != 0;
			}
			s->bankLevels = (uint16_t) ((s->bankLevels & ~mask) | (level ? mask : 0));
		}
		level ^= (l->flags & PLUG_LINE_TURNED) != 0;
		if (l->flags & PLUG_LINE_FLIP) {
			if (reset) {
				s->bankFlips = (uint16_t) ((s->bankFlips & ~mask) | ((l->flags & PLUG_LINE_HIGH) ? mask : 0));
			} else if (level && !(s->bankLevels & mask)) {
				s->bankFlips ^= mask;
			}
		}
		if (!(l->flags & (PLUG_LINE_LATCHED | PLUG_LINE_RAM))) {
			s->bankLevels = (uint16_t) ((s->bankLevels & ~mask) | (level ? mask : 0));
		}
		bool const on = (l->flags & PLUG_LINE_FLIP) ? (s->bankFlips & mask) != 0 : level;
		if (on) {
			*((l->flags & PLUG_LINE_UPPER) ? &s->bankUpper : &s->bankWhole) += (uint32_t) 1 << l->shift;
		}
	}
}

// A serial ID chip (docs/notes/serial-id.md): pin 2 selects it. Reading, each rising edge of pin 1 puts
// its next bit on pin 0, high bit of each byte first; writing (pin 3 high), the first edge starts it and
// each one after takes pin 0's bit.
static void serialWritten(struct Spg2xx* m) {
	struct SpgState* const s = &m->s;
	uint16_t const* const r = &s->io[5 * (m->serialPort - 1) + 1];
	uint16_t const level = (uint16_t) (r[1] ^ (r[2] & ~r[3]));
	bool const select = level & 4, clock = level & 2;
	if (select && !s->serialSelect) {
		s->serialEdges = 0;
	} else if (select && clock && !s->serialClock) {
		if (level & 8) {
			unsigned const bit = s->serialEdges - 1u;
			if (s->serialEdges && bit < 256) {
				uint8_t const mask = (uint8_t) (0x80 >> (bit & 7));
				s->serial[bit >> 3] = (uint8_t) ((level & 1) ? s->serial[bit >> 3] | mask : s->serial[bit >> 3] & ~mask);
			}
		} else {
			s->serialOut = s->serial[s->serialEdges >> 3 & 31] >> (7 - (s->serialEdges & 7)) & 1;
		}
		s->serialEdges++;
	}
	s->serialSelect = select;
	s->serialClock = clock;
}

// A key chip on port A (docs/notes/key-chip.md). Pin 6 low resets it and pin 5 low says it's ready.
// Once pin 4 falls, each edge of it moves the chip on. If pin 3 is high at the first rising edge, it puts
// out four nibbles of buttons on pins 0-3, one at each edge from that one. If it's low, the falling edges
// after the next four rising ones take pin 3's bit (low bit first), and the falling edge after that puts
// the answer on pins 0-3. The rising edge after either raises pin 5 for a moment.
static void keyWritten(struct Spg2xx* m) {
	struct SpgState* const s = &m->s;
	uint16_t const level = (uint16_t) (s->io[2] ^ (s->io[3] & ~s->io[4]));
	bool const clock = level & 0x10;
	if (!(level & 0x40) || (s->keyBusy && s->clock >= s->keyBusy)) {
		s->keyBusy = 0;
		s->keyEdges = 0;
	}
	if (!(level & 0x40)) {
		s->keyClock = clock;
		return;
	}
	if (clock == s->keyClock) {
		return;
	}
	s->keyClock = clock;
	if (s->keyBusy || (clock && s->keyEdges == 0)) {
		return;
	}
	if (s->keyEdges == 1) {
		s->keyAsked = !(level & 8);
	}
	s->keyEdges++;
	if (s->keyAsked && !clock && s->keyEdges >= 5 && s->keyEdges <= 11) {
		unsigned const bit = (s->keyEdges - 5u) / 2;
		s->keyQuery = (uint8_t) ((s->keyQuery & ~(1u << bit)) | (level >> 3 & 1) << bit);
	}
	if (s->keyEdges == (s->keyAsked ? 14 : 6)) {
		s->keyBusy = s->clock + KEY_BUSY;
	}
}

// A check chip (docs/notes/check-chip.md): while port B pin 4 is low, pin 6 clocks a word in from port A pins 7-14
// (low byte as it falls, high byte as it rises) and then the answer out the same way.
static uint16_t checkAnswer(uint16_t asked) {
	uint16_t const v = asked ^ 0x9999;
	return (uint16_t) (v << 3 | v >> 13);
}

static void checkWritten(struct SpgState* s) {
	uint16_t const* const a = &s->io[1];
	uint16_t const* const b = &s->io[6];
	uint16_t const level = (uint16_t) (b[1] ^ (b[2] & ~b[3]));
	bool const clock = !(level & 0x40);
	if (!(b[2] & 0x10) || (level & 0x10)) {
		s->keyEdges = 0;
	} else if (clock != s->keyClock && s->keyEdges < CHECK_EDGES && (!clock || s->keyEdges)) {
		uint8_t const byte = (uint8_t) ((a[1] ^ (a[2] & ~a[3])) >> 7);
		if (s->keyEdges == CHECK_LOW) {
			s->keyQuery = byte;
		} else if (s->keyEdges == CHECK_HIGH) {
			s->replyOut = checkAnswer((uint16_t) (byte << 8 | s->keyQuery));
		}
		s->keyEdges++;
	}
	s->keyClock = clock;
}

// A reply chip on port C (docs/notes/reply-chip.md): a change on C10 starts a word, each rising edge of
// C7 takes C8's bit, low bit first, and after 16 the reply to the word goes out on C9 the same way
static void replyWritten(struct SpgState* s) {
	uint16_t const* const r = &s->io[11];
	uint16_t const level = (uint16_t) (r[1] ^ (r[2] & ~r[3]));
	bool const clock = level >> 7 & 1, select = level >> 10 & 1;
	if (select != s->replySelect) {
		s->replyBits = 0;
		s->replyIn = 0;
	} else if (clock && !s->replyClock) {
		s->replyIn |= (uint16_t) ((level >> 8 & 1) << s->replyBits);
		if (++s->replyBits == 16) {
			s->replyOut = (uint16_t) ((((s->replyIn & 0xFF) + 0x49) ^ (s->replyIn >> 8)) << 8);
			s->replyBits = 0;
			s->replyIn = 0;
		}
	}
	s->replyClock = clock;
	s->replySelect = select;
}

// The speech chip's lines on port C (docs/notes/speech-chip.md): the program lets go of C11 and clocks the
// status in on it with C12, high bit first. C10 carries a square wave off the chip's clock.
static void speechWritten(struct SpgState* s) {
	uint16_t const* const r = &s->io[11];
	bool const clock = (r[1] ^ (r[2] & ~r[3])) >> 12 & 1, driven = r[2] >> 11 & 1;
	if (!driven && s->speechDriven) {
		s->speechOut = speechStatus(&s->speech);
		s->speechBit = 0;
	} else if (clock && !s->speechClock && s->speechBit < 15) {
		s->speechBit++;
	}
	s->speechClock = clock;
	s->speechDriven = driven;
}

static bool speechWave(const struct SpgState* s) {
	return s->clock / (4u * s->speech.divider + 4u) & 1;
}

// A PS/2 keyboard on port C (docs/notes/keyboard.md): C0 its clock and C1 its data, each pulled low by
// whichever side drives it. Its clock runs at 10 kHz, a tick each half.
enum { KEYBOARD_IDLE, KEYBOARD_TAKING, KEYBOARD_GAP, KEYBOARD_SENDING };

static bool keyboardHeld(const struct SpgState* s, unsigned pin) {
	uint16_t const* const r = &s->io[11];
	return (r[2] >> pin & 1) && !((r[1] ^ (r[2] & ~r[3])) >> pin & 1);
}

static void keyboardStart(struct SpgState* s, uint8_t mode) {
	s->keyboardMode = mode;
	s->keyboardHalf = 0;
	tickSet(s, SPG_TICK_KEYBOARD, 20000);
}

static void keyboardWritten(struct SpgState* s) {
	if (keyboardHeld(s, 0)) {
		// The game holding the clock stops a byte going out; it goes again later
		if (s->keyboardMode != KEYBOARD_IDLE) {
			s->tick[SPG_TICK_KEYBOARD].period = 0;
			s->keyboardMode = KEYBOARD_IDLE;
		}
		s->keyboardClock = s->keyboardData = true;
	} else if (s->keyboardMode == KEYBOARD_IDLE && keyboardHeld(s, 1)) {
		s->keyboardByte = 0;
		keyboardStart(s, KEYBOARD_TAKING);
	} else if (s->keyboardMode == KEYBOARD_IDLE && s->keyboardWaiting) {
		keyboardStart(s, KEYBOARD_GAP);
	}
}

static void keyboardReply(struct SpgState* s, uint8_t command) {
	static uint8_t const reset[] = { 0xFA, 0xAA }, id[] = { 0xFA, 0xAB, 0x83 }, echo[] = { 0xEE }, ack[] = { 0xFA };
	const uint8_t* bytes = ack;
	uint8_t n = 1;
	if (command == 0xFF) {
		bytes = reset, n = 2;
	} else if (command == 0xF2) {
		bytes = id, n = 3;
	} else if (command == 0xEE) {
		bytes = echo;
	}
	memcpy(s->keyboardQueue, bytes, n);
	s->keyboardWaiting = n;
}

static void keyboardTicked(struct SpgState* s) {
	unsigned const half = s->keyboardHalf++, bit = half / 2;
	bool const falling = !(half & 1);
	switch (s->keyboardMode) {
	case KEYBOARD_TAKING:
		// Twelve clocks: the start bit, 8 data bits, parity and stop read as each falls, then an
		// acknowledgement held low over the last
		s->keyboardClock = !falling;
		if (falling && bit < 11) {
			s->keyboardByte |= (uint16_t) (!keyboardHeld(s, 1) << bit);
		}
		if (falling && bit >= 10) {
			s->keyboardData = bit == 11;
		}
		if (half == 23) {
			keyboardReply(s, (uint8_t) (s->keyboardByte >> 1));
			keyboardStart(s, KEYBOARD_GAP);
		}
		break;
	case KEYBOARD_GAP:
		if (!s->keyboardWaiting) {
			s->tick[SPG_TICK_KEYBOARD].period = 0;
			s->keyboardMode = KEYBOARD_IDLE;
		} else if (half == 3) {
			// The start bit, then each bit as the clock falls, low first, odd parity and stop
			uint8_t const b = s->keyboardQueue[0];
			unsigned ones = 0;
			for (unsigned i = 0; i < 8; i++) {
				ones += b >> i & 1;
			}
			s->keyboardByte = (uint16_t) (b | !(ones & 1) << 8 | 1 << 9);
			s->keyboardData = false;
			keyboardStart(s, KEYBOARD_SENDING);
		}
		break;
	case KEYBOARD_SENDING:
		s->keyboardClock = !falling;
		if (falling) {
			s->keyboardData = s->keyboardByte >> bit & 1;
		}
		if (half == 19) {
			s->keyboardData = true;
			memmove(s->keyboardQueue, s->keyboardQueue + 1, sizeof s->keyboardQueue - 1);
			s->keyboardWaiting--;
			keyboardStart(s, KEYBOARD_GAP);
		}
		break;
	}
}

// The first of up to six controllers, each with an MCU behind a select pin (port A 8-13) and a line
// back (port A 0-5) that share the UART: selected with nothing to send it raises its line and takes a
// byte; holding a reply it raises its line unselected, and drops it and sends the reply once selected
// (docs/notes/poker-controllers.md)
static void controllerReply(struct SpgState* s, uint8_t v) {
	s->controllerMode = CONTROLLER_REPLYING;
	s->controllerReply = v;
	s->controllerReady = s->clock + CONTROLLER_TURN;
}

static void controllerWritten(struct SpgState* s) {
	uint16_t const* const r = &s->io[1];
	bool const selected = (r[1] ^ (r[2] & ~r[3])) & r[2] & 0x100;
	if (selected && !s->controllerSelected && s->controllerMode == CONTROLLER_REPLYING &&
	    s->clock >= s->controllerReady) {
		s->controllerMode = CONTROLLER_SENT;
		s->uartIn = s->controllerReply;
		s->io[IO_UART_STATUS] |= 0x80;
	} else if (!selected && s->controllerSelected && s->controllerMode == CONTROLLER_SENT) {
		s->controllerMode = CONTROLLER_IDLE;
		if (s->controllerLatch) {
			controllerReply(s, (uint8_t) (0x78 | s->controllerLatch));
			s->controllerLatch = 0;
		}
	}
	s->controllerSelected = selected;
}

static void controllerTook(struct SpgState* s, uint8_t v) {
	if (s->controllerSelected && s->controllerMode == CONTROLLER_IDLE && v == 0x3A) {
		controllerReply(s, v);
	}
}

// A touch panel on the SPI port (docs/notes/touch-panel.md). No board has it together with a keyboard or the
// controllers, whose fields and tick it uses: how far into its report it is, and the finger, down at X, Y
enum { TOUCH_ACROSS = 12, TOUCH_DOWN = 8, TOUCH_WORDS = 21, TOUCH_ASK = 0xF3, TOUCH_CELL = 16 };
#define touchAt keyboardWaiting
#define touchDown controllerSelected
#define touchX controllerReply
#define touchY controllerLatch

static uint16_t touchLine(const struct SpgState* s, unsigned cell, unsigned finger) {
	int const away = abs((int) (cell * TOUCH_CELL + TOUCH_CELL / 2) - (int) finger);
	return (uint16_t) (s->touchDown && away < 30 ? 60 - 2 * away : 0);
}

static uint8_t touchByte(struct SpgState* s, uint8_t v) {
	// The order the panel sends its lines in: rows with 0x40 on
	static uint8_t const order[TOUCH_WORDS - 1] = {
		0x44, 0x45, 0x46, 0x47, 0, 1, 2, 3, 0x40, 0x41, 0x42, 0x43, 11, 10, 9, 8, 4, 5, 6, 7
	};
	if (v == TOUCH_ASK) {
		s->touchAt = s->touchAt == 1 ? 2 : 1;
		return s->touchAt == 1 ? 0x40 : 0xC0;
	}
	unsigned const at = s->touchAt - 2u;
	if (at >= 2 * TOUCH_WORDS) {
		return 0;
	}
	s->touchAt++;
	unsigned const line = at / 2 < TOUCH_WORDS - 1 ? order[at / 2] : 0;
	uint16_t const word = at / 2 == TOUCH_WORDS - 1 ? 0xC0C0 : touchLine(s, line & 0x3F, (line & 0x40) ? s->touchY : s->touchX);
	return (uint8_t) ((at & 1) ? word >> 8 : word);
}

static void spiTicked(struct SpgState* s) {
	s->tick[SPG_TICK_KEYBOARD].period = 0;
	s->io[IO_SPI_RX] = touchByte(s, (uint8_t) s->io[IO_SPI_TX]);
	s->io[IO_SPI_MISC] |= 4;
	s->io[IO_SPI_RX_STATUS] |= 0x8000;
	s->io[IO_SPI_TX_STATUS] |= 0x8000;
}

// The panel follows a finger the stick moves: it lands in the middle and slides out, as the games read swipes. A
// press with no finger down lands where the stick points
static void touchMoved(struct SpgState* s, bool press, const int stick[2]) {
	enum { STEP = 16, MOVED = 4096 };
	if (!press && abs(stick[0]) < MOVED && abs(stick[1]) < MOVED) {
		s->touchDown = false;
		return;
	}
	int const middle[2] = { TOUCH_ACROSS * TOUCH_CELL / 2, TOUCH_DOWN * TOUCH_CELL / 2 };
	uint8_t* const at[2] = { &s->touchX, &s->touchY };
	for (unsigned i = 0; i < 2; i++) {
		int const to = middle[i] + stick[i] * (middle[i] - TOUCH_CELL / 2) / 32768;
		int const from = s->touchDown ? *at[i] : press ? to : middle[i];
		*at[i] = (uint8_t) (to > from + STEP ? from + STEP : to < from - STEP ? from - STEP : to);
	}
	if (!s->touchDown && !press) {
		s->touchX = (uint8_t) middle[0];
		s->touchY = (uint8_t) middle[1];
	}
	s->touchDown = true;
}

// A chip that hears spoken words, on the UART (docs/notes/voice.md). It uses the keyboard's fields and tick: the
// bytes still to come of a command, the reply being sent and how far, and whether it's listening
enum { VOICE_HZ = 500, VOICE_WORD = 0xC0, VOICE_OK = 0x90, VOICE_WORDS = 6 };
#define voiceTaking keyboardByte
#define voiceReply keyboardQueue
#define voiceLeft keyboardWaiting
#define voiceListening keyboardClock

static void voiceSend(struct SpgState* s, unsigned first, unsigned count) {
	memset(s->voiceReply, 0, sizeof s->voiceReply);
	s->voiceReply[0] = (uint8_t) first;
	s->voiceLeft = (uint8_t) count;
	tickSet(s, SPG_TICK_KEYBOARD, VOICE_HZ);
}

static void voiceTook(struct SpgState* s, uint8_t v) {
	if (s->voiceTaking) {
		s->voiceTaking--;
		if (!s->voiceTaking) {
			voiceSend(s, VOICE_OK, 1);
		}
		return;
	}
	s->voiceListening = v == 0x60 || v == 0xB0;
	switch (v) {
	case 0x60: case 0xB0:  // listen, for the words of the list named next
		s->voiceTaking = 1;
		break;
	case 0x80:
		s->voiceTaking = 2;
		break;
	case 0xA0:  // its clock
		s->voiceTaking = 3;
		break;
	case 0x50:
		voiceSend(s, 0xA0, 5);
		break;
	case 0x00:
		voiceSend(s, 0x70, 4);
		break;
	case 0xD0:
		voiceSend(s, 0xE0, 1);
		break;
	case 0xE0:  // stop listening
		s->voiceLeft = 0;
		break;
	default:
		voiceSend(s, VOICE_OK, 1);
	}
}

static void voiceTicked(struct SpgState* s) {
	if (!s->voiceLeft) {
		s->tick[SPG_TICK_KEYBOARD].period = 0;
		return;
	}
	s->io[IO_UART_RX] = s->voiceReply[0];
	s->voiceReply[0] = 0;
	s->voiceLeft--;
	s->io[IO_UART_STATUS] |= 1;
	s->io[IO_INT_STATUS] |= 0x0100;
}

static void voiceHeard(struct SpgState* s, uint16_t pressed) {
	static uint16_t const says[VOICE_WORDS] = { PLUG_A, PLUG_B, PLUG_X, PLUG_Y, PLUG_L, PLUG_R };
	for (unsigned i = 0; i < VOICE_WORDS && s->voiceListening && !s->voiceTaking && !s->voiceLeft; i++) {
		if (pressed & says[i]) {
			s->voiceListening = false;
			voiceSend(s, VOICE_WORD + i, 1);
		}
	}
}

// A remote's receiver, on the UART (docs/notes/remotes.md), whose FIFO interrupts once a packet's eight bytes are in.
// It uses the keyboard's fields and tick: the packet's buttons, tilt across and down, and the tilts' upper bits, and
// how many bytes are still to be read, REMOTE_COMING while they're on their way
enum { REMOTE_BYTES = 8, REMOTE_COMING = 0xFF };
#define remotePacket keyboardQueue
#define remoteLeft keyboardWaiting

static void remoteStarted(struct SpgState* s, uint16_t buttons, int x, int y) {
	static uint16_t const order[8] = { PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, PLUG_A, PLUG_B, PLUG_X, PLUG_Y };
	if (s->remoteLeft || !(s->io[IO_UART_CTRL] & 0x40)) {
		return;
	}
	s->remotePacket[0] = 0;
	for (unsigned i = 0; i < 8; i++) {
		s->remotePacket[0] |= (uint8_t) ((buttons & order[i]) ? 1u << i : 0);
	}
	x /= 64;
	y /= 64;
	s->remotePacket[1] = (uint8_t) x;
	s->remotePacket[2] = (uint8_t) y;
	s->remotePacket[3] = (uint8_t) ((y >> 8 & 3) << 2 | (x >> 8 & 3));
	s->remoteLeft = REMOTE_COMING;
	// The low byte's register takes all 16 bits at once: vii's own program writes no other
	unsigned const scale = ((s->io[IO_UART_BAUD + 1] & 0xFFu) << 8 | s->io[IO_UART_BAUD]) & 0xFFFF;
	tickSet(s, SPG_TICK_KEYBOARD, CLOCK / (16 * (0x10000 - scale)) / (10 * REMOTE_BYTES) + 1);
}

static void remoteTicked(struct SpgState* s) {
	s->tick[SPG_TICK_KEYBOARD].period = 0;
	s->remoteLeft = REMOTE_BYTES;
	s->io[IO_UART_STATUS] |= 0x81;
	s->io[IO_INT_STATUS] |= (s->io[IO_UART_CTRL] & 1) ? 0x0100 : 0;
}

static uint8_t remoteByte(struct SpgState* s) {
	if (!s->remoteLeft || s->remoteLeft == REMOTE_COMING) {
		return 0;
	}
	uint8_t const packet[REMOTE_BYTES] = {
		s->remotePacket[0], s->remotePacket[1], s->remotePacket[2], 0, 0, s->remotePacket[3], 0xFF, 0
	};
	uint8_t const v = packet[REMOTE_BYTES - s->remoteLeft];
	if (!--s->remoteLeft) {
		s->io[IO_UART_STATUS] &= (uint16_t) ~0x81;
	}
	return v;
}

// A cordless keyboard and its mouse, on the UART (docs/notes/keyboard.md), in packets of two bytes. It uses the other
// keyboard's fields and tick: the packet, how many of its bytes are still to come, the key last sent and the frames
// until a held one goes again
enum { DESK_HZ = 480, DESK_KEY = 0x300, DESK_MOVE = 0x400, DESK_AGAIN = 6, DESK_FASTEST = 6 };
#define deskPacket keyboardQueue
#define deskLeft keyboardWaiting
#define deskSent keyboardByte
#define deskAgain keyboardHalf

// The codes of its keys as Plug's typed ones, by where they are on the French keyboard, the German and the Spanish
static uint8_t const deskKeys[3][PLUG_KEYS] = {
#define DESK_LETTERS(a, m, q, w, y, z) \
	a, 53, 51, 36, 20, 37, 38, 39, 32, 40, 48, 47, m, 54, 31, 30, q, 21, 35, 22, 24, 52, w, 50, y, z, \
	14, 2, 3, 4, 5, 6, 7, 8, 16, 15
#define DESK_REST \
	[PLUG_KEY_MINUS] = 13, [PLUG_KEY_CARET] = 12, [PLUG_KEY_AT] = 29, [PLUG_KEY_BRACKET] = 28, \
	[PLUG_KEY_SPACE] = 70, [PLUG_KEY_ERASE] = 11, [PLUG_KEY_ENTER] = 9, [PLUG_KEY_HOME] = 63, \
	[PLUG_KEY_MODE] = 71, [PLUG_KEY_SMALL] = 64
	{ DESK_LETTERS(18, 46, 34, 49, 23, 19), DESK_REST, [PLUG_KEY_SEMICOLON] = 56, [PLUG_KEY_COLON] = 45,
	  [PLUG_KEY_COMMA] = 55, [PLUG_KEY_PERIOD] = 56, [PLUG_KEY_SLASH] = 44, [PLUG_KEY_RO] = 27 },
	{ DESK_LETTERS(34, 55, 18, 19, 49, 23), DESK_REST, [PLUG_KEY_SEMICOLON] = 46, [PLUG_KEY_COLON] = 27,
	  [PLUG_KEY_COMMA] = 56, [PLUG_KEY_PERIOD] = 45, [PLUG_KEY_SLASH] = 44 },
	{ DESK_LETTERS(34, 55, 18, 19, 23, 49), DESK_REST, [PLUG_KEY_SEMICOLON] = 46, [PLUG_KEY_COLON] = 27,
	  [PLUG_KEY_COMMA] = 56, [PLUG_KEY_PERIOD] = 45, [PLUG_KEY_SLASH] = 44 },
};

// The key held, with the flag that's clear while Shift is
static unsigned deskKey(const struct Spg2xx* m, uint16_t buttons) {
	// The arrows, the mouse's button, Esc, Help, the instructions, Backspace, Space, Enter and the main menu
	static uint8_t const pad[12] = { 26, 42, 43, 41, 64, 1, 69, 66, 11, 70, 9, 63 };
	unsigned const shift = (m->typed >> PLUG_KEY_SHIFT & 1) ? 0x100 : 0;
	for (unsigned i = 0; i < 12; i++) {
		if (buttons >> i & 1) {
			return pad[i] | shift;
		}
	}
	for (unsigned i = 0; i < PLUG_KEYS; i++) {
		if ((m->typed >> i & 1) && deskKeys[m->deskLayout][i]) {
			return deskKeys[m->deskLayout][i] | shift;
		}
	}
	return 0;
}

static void deskMoved(struct Spg2xx* m, uint16_t buttons, int x, int y) {
	struct SpgState* const s = &m->s;
	if (s->deskLeft || !(s->io[IO_UART_CTRL] & 0x40)) {
		return;
	}
	unsigned const key = deskKey(m, buttons);
	x = x * DESK_FASTEST / 32000;
	y = y * DESK_FASTEST / 32000;
	s->deskAgain -= s->deskAgain > 0;
	unsigned v;
	if (key != s->deskSent || (key && !s->deskAgain)) {
		v = DESK_KEY ^ key;
		s->deskSent = (uint16_t) key;
		s->deskAgain = DESK_AGAIN;
	} else if (x || y) {
		v = DESK_MOVE | (unsigned) (x & 31) << 5 | (unsigned) (y & 31);
	} else {
		return;
	}
	s->deskPacket[0] = (uint8_t) (0x20 | v >> 7);
	s->deskPacket[1] = (uint8_t) (0x80 | (v & 0x7F));
	s->deskLeft = 2;
	tickSet(s, SPG_TICK_KEYBOARD, DESK_HZ);
}

static void deskTicked(struct SpgState* s) {
	s->io[IO_UART_RX] = s->deskPacket[2 - s->deskLeft];
	s->io[IO_UART_STATUS] |= 1;
	s->io[IO_INT_STATUS] |= (s->io[IO_UART_CTRL] & 1) ? 0x0100 : 0;
	if (!--s->deskLeft) {
		s->tick[SPG_TICK_KEYBOARD].period = 0;
	}
}

// A camera (docs/notes/camera.md). The video chip compares its pictures and marks each 8x8 cell that changed, two to
// a word; the hand moving in front of it is the touch panel's finger
enum { V_MOTION_AT = 0x95, V_MOTION = 0x9D, MOTION_ACROSS = 40, MOTION_DOWN = 30, HAND = 3 };

static void spgWrite(struct Spg2xx* m, uint32_t a, uint16_t v);

static void motionMarked(struct Spg2xx* m) {
	struct SpgState* const s = &m->s;
	int const x = s->touchX * MOTION_ACROSS / (TOUCH_ACROSS * TOUCH_CELL);
	int const y = s->touchY * MOTION_DOWN / (TOUCH_DOWN * TOUCH_CELL);
	for (int i = 0; i < MOTION_ACROSS * MOTION_DOWN; i += 2) {
		int const down = i / MOTION_ACROSS - y, across = i % MOTION_ACROSS - x;
		bool const left = across * across + down * down < HAND * HAND;
		bool const right = (across + 1) * (across + 1) + down * down < HAND * HAND;
		spgWrite(m, s->video[V_MOTION_AT] + (unsigned) i / 2, s->touchDown ? (uint16_t) (left << 1 | right) : 0);
	}
}

// A pen on a touch panel (docs/notes/pen-panel.md): X on ADC channel 1 and Y on 0, both nothing while it's up. The
// stick slides it from where it was last, and it stays down a little after, as the game averages its place. A touch
// puts it there, then presses A once the game has read the place, however short the touch. touchX and touchY are from
// the middle, X halved with its odd pixel apart
#define touchStays keyboardHalf
#define touchOdd keyboardByte

static void penMoved(struct Spg2xx* m, uint16_t buttons, const int stick[2]) {
	enum { REST = 8192, TAP_PRESS = 16, TAP_END = 24, STAYS = 16 };
	struct SpgState* const s = &m->s;
	int at[2] = { 2 * (int8_t) s->touchX + s->touchOdd, (int8_t) s->touchY };
	int const most[2] = { SPG_WIDTH / 2 - 1, SPG_HEIGHT / 2 - 1 };
	bool const point = buttons & PLUG_POINT;
	if (point || s->touchAt) {
		s->touchAt = (uint8_t) (s->touchAt < TAP_END ? s->touchAt + 1 : point ? TAP_END : 0);
	}
	bool const slid = !s->touchAt && (abs(stick[0]) > REST || abs(stick[1]) > REST);
	for (unsigned i = 0; i < 2 && (point || slid); i++) {
		int const v = point ? stick[i] * most[i] / 32767 : at[i] + stick[i] * 4 / 32767;
		at[i] = v > most[i] ? most[i] : v < -most[i] ? -most[i] : v;
	}
	s->touchOdd = at[0] & 1;
	s->touchX = (uint8_t) ((at[0] - s->touchOdd) / 2);
	s->touchY = (uint8_t) at[1];
	if (s->touchAt && (s->touchAt >= TAP_PRESS) != ((buttons & PLUG_A) != 0)) {
		m->pins[m->ports->port[4]] ^= m->ports->mask[4];
	}
	s->touchStays = (uint8_t) (slid ? STAYS : s->touchStays ? s->touchStays - 1 : 0);
	s->touchDown = s->touchAt || s->touchStays;
	const struct PlugPen* const p = m->pen;
	int const x = SPG_WIDTH + 2 * at[0] + 1, y = SPG_HEIGHT + 2 * at[1] + 1; // in half pixels
	m->adc[1] = (uint16_t) (s->touchDown ? p->left + x * (p->right - p->left) / (2 * SPG_WIDTH) : 0);
	m->adc[0] = (uint16_t) (s->touchDown ? p->top + y * (p->bottom - p->top) / (2 * SPG_HEIGHT) : 0);
}

// A mouse the stick moves, on a board with a keyboard of its own (docs/notes/keyboard.md). It uses the other
// keyboard's fields and tick: each axis's phase, its speed and what's left toward its next step
enum { MOUSE_HZ = 240, MOUSE_STEP = 127 };

static void mouseMoved(struct SpgState* s, const int16_t stick[2]) {
	bool moving = false;
	for (unsigned i = 0; i < 2; i++) {
		int const v = stick[i] / 258;
		s->keyboardQueue[2 + i] = (uint8_t) (abs(v) < 16 ? 0 : v);
		moving |= s->keyboardQueue[2 + i] != 0;
	}
	if (!moving) {
		s->tick[SPG_TICK_KEYBOARD].period = 0;
	} else if (!s->tick[SPG_TICK_KEYBOARD].period) {
		tickSet(s, SPG_TICK_KEYBOARD, MOUSE_HZ);
	}
}

static void mouseTicked(struct SpgState* s) {
	for (unsigned i = 0; i < 2; i++) {
		int const v = (int8_t) s->keyboardQueue[2 + i];
		unsigned left = (s->keyboardByte >> 8 * i & 0xFF) + (unsigned) abs(v);
		if (left >= MOUSE_STEP) {
			left -= MOUSE_STEP;
			s->keyboardQueue[i] = (uint8_t) (s->keyboardQueue[i] + (v < 0 ? 3 : 1));
			s->io[IO_INT_STATUS] |= 0x0080;  // a pin on port A changed
		}
		s->keyboardByte = (uint16_t) ((s->keyboardByte & ~(0xFFu << 8 * i)) | (left & 0xFF) << 8 * i);
	}
}

static void portWritten(struct Spg2xx* m, unsigned port) {
	const struct PlugBoard* const b = m->board;
	if (m->serialPort && port == m->serialPort - 1u) {
		serialWritten(m);
	}
	if ((m->portChip & PLUG_CHIP_KEY) && port == 0) {
		keyWritten(m);
	}
	if ((m->portChip & (PLUG_CHIP_SHIFTED | PLUG_CHIP_STRUMMED)) && port == 0) {
		shiftedWritten(m, &m->s);
	}
	if ((m->portChip & PLUG_CHIP_CHECK) && port == 1) {
		checkWritten(&m->s);
	}
	if ((m->portChip & PLUG_CHIP_CONTROLLERS) && port == 0) {
		controllerWritten(&m->s);
	}
	if ((m->portChip & PLUG_CHIP_REPLY) && port == 2) {
		replyWritten(&m->s);
	}
	if ((m->portChip & PLUG_CHIP_SPEECH) && port == 2) {
		speechWritten(&m->s);
	}
	if ((m->portChip & PLUG_CHIP_KEYBOARD) && port == 2) {
		keyboardWritten(&m->s);
	}
	if ((m->portChip & PLUG_CHIP_SEQUENCE) && port == 0) {
		uint16_t const* const r = &m->s.io[1];
		bool const strobe = r[2] & (r[1] ^ ~r[3]) & 1;
		if (strobe && !m->s.sequenceStrobe) {
			m->s.sequenceRose = m->s.clock;
		} else if (!strobe && m->s.sequenceStrobe && m->s.clock - m->s.sequenceRose >= SEQUENCE_HELD &&
		           (r[2] & 0xF006) == 0xF006) {
			m->s.sequenceStep = (uint8_t) (m->s.sequenceStep % 6 + 1);
		}
		m->s.sequenceStrobe = strobe;
	}
	if (m->pulse && port == m->pulse->port) {
		uint16_t const* const r = &m->s.io[1 + 5 * port];
		bool const start = (r[1] ^ (r[2] & ~r[3])) >> m->pulse->start & 1;
		if (start != m->s.pulseStart && start != m->pulse->falling) {
			m->s.pulseRunning = true;
			for (unsigned i = 0; i < 2; i++) {
				m->s.pulseLevel[i] = false;
				m->s.pulseNext[i] = m->s.clock + (uint64_t) CLOCK * m->pulse->halfMs[i] / 1000;
			}
		}
		m->s.pulseStart = start;
	}
	if (b->bankLines) {
		bankUpdate(m, false);
	}
	if (port != b->eepromPort || !(b->eeprom || (b->flags & PLUG_BOARD_MICROWIRE))) {
		return;
	}
	uint16_t const* const r = &m->s.io[1 + 5 * port];
	uint16_t const buffer = r[1], dir = r[2], attr = r[3], special = r[4];
	uint16_t const out = (uint16_t) ((buffer ^ (dir & ~attr)) & ~special);
	uint16_t const driven = (uint16_t) (dir & ~special);
	if (b->flags & PLUG_BOARD_MICROWIRE) {
		struct MwMem* const e = &m->s.microwire;
		bool const cs = (driven >> b->eepromCs & 1) ? (out >> b->eepromCs & 1) : e->cs;
		bool const clk = (driven >> b->eepromScl & 1) ? (out >> b->eepromScl & 1) : e->clk;
		mwMemLines(e, cs, clk, out >> b->eepromSda & 1, m->s.clock, MICROWIRE_BUSY);
		return;
	}
	// A line the port doesn't drive keeps the level it was last driven to, as MAME has it
	bool const sda = (driven >> b->eepromSda & 1) ? (out >> b->eepromSda & 1) : m->s.eeprom.sda;
	bool const scl = (driven >> b->eepromScl & 1) ? (out >> b->eepromScl & 1) : m->s.eeprom.scl;
	i2cMemLines(&m->s.eeprom, scl, sda);
}

static uint16_t ioRead(struct Spg2xx* m, unsigned r) {
	struct SpgState* const s = &m->s;
	switch (r) {
	case 0x01: case 0x06: case 0x0B:
		s->io[r] = portPins(m, (r - 1) / 5);
		return s->io[r];
	case IO_TIMER_B_COUNT:
		return s->io[IO_TIMER_B];
	case IO_UART_STATUS:
		return (m->portChip & PLUG_CHIP_CONTROLLERS) ? (uint16_t) (s->io[r] | 0x40) : s->io[r];
	case IO_UART_RX:
		if (m->portChip & PLUG_CHIP_REMOTE) {
			return remoteByte(s);
		}
		if (!(m->portChip & PLUG_CHIP_CONTROLLERS)) {
			return s->io[r];
		}
		s->io[IO_UART_STATUS] &= (uint16_t) ~0x80;
		return s->uartIn;
	case IO_LINE:
		return s->line;
	case IO_NTSC_PAL:
		return pal(m);
	case IO_RANDOM: case IO_RANDOM + 1: {
		uint16_t const v = s->io[r];
		s->io[r] = (uint16_t) (((v << 1) | (((v >> 14) ^ (v >> 13)) & 1)) & 0x7FFF);
		return v;
	}
	case IO_SPI_MISC:
		if (!(m->portChip & PLUG_CHIP_TOUCH)) {
			return s->io[r];
		}
		// Busy while a byte goes out; a byte waiting until it is read; and room to send
		return (uint16_t) ((s->io[r] & 0x0300) | (s->tick[SPG_TICK_KEYBOARD].period ? 0x10 : 1) | 2 |
		                   ((s->io[r] & 4) ? 4 : 0));
	case IO_SPI_RX:
		if (m->portChip & PLUG_CHIP_TOUCH) {
			s->io[IO_SPI_MISC] &= (uint16_t) ~4;
		}
		return s->io[r];
	case IO_DS:
		return (uint16_t) (s->cpu.r[UNSP_SR] >> 10);
	}
	return s->io[r];
}

// TMB1's rate, by the timebase setup
static uint32_t timebase1(const struct SpgState* s) {
	static const uint16_t rates[2][4] = { { 8, 16, 32, 64 }, { 12000, 24000, 40000, 40000 } };
	return rates[s->io[IO_TIMEBASE] >> 4 & 1][s->io[IO_TIMEBASE] & 3];
}

// Timer A counts where its two sources meet. The first is always on with 5, which leaves the second's own rate
static void timerASource(struct SpgState* s) {
	static const uint16_t rates[8] = { 0, 0, 32768, 8192, 4096, 0, 0, 0 };
	static const uint16_t seconds[8] = { 2048, 1024, 256, 0, 4, 2, 0, 0 };
	unsigned const first = s->io[IO_TIMER_A_CTRL] & 7, second = s->io[IO_TIMER_A_CTRL] >> 3 & 7;
	tickSet(s, SPG_TICK_TIMER_A, first != 5 ? rates[first] : second == 3 ? timebase1(s) : seconds[second]);
}

static void timerBSource(struct SpgState* s) {
	static const uint16_t rates[8] = { 0, 0, 32768, 8192, 4096, 0, 0, 0 };
	tickSet(s, SPG_TICK_TIMER_B, (s->io[IO_TIMER_B_ON] & 1) ? rates[s->io[IO_TIMER_B_CTRL] & 7] : 0);
}

// Source ticks between timer A's steps, by its control bits 3-5 (0 for none)
static unsigned timerADivider(const struct SpgState* s) {
	static const uint16_t rates[8] = { 0, 0, 32768, 8192, 4096, 0, 0, 0 };
	unsigned const rate = rates[s->io[IO_TIMER_A_CTRL] & 7];
	if ((s->io[IO_TIMER_A_CTRL] & 7) == 5) {
		return 1;
	}
	switch (s->io[IO_TIMER_A_CTRL] >> 3 & 7) {
	case 0: return rate / 2048;
	case 1: return rate / 1024;
	case 2: return rate / 256;
	case 3: return timebase1(s) < rate ? rate / timebase1(s) : 1;
	case 4: return rate / 4;
	case 5: return rate / 2;
	case 6: return 1;
	}
	return 0;
}

// The ADC's control: bit 0 on, 2-3 the conversion's length (16 << n cycles), 4-5 the channel, 9 its
// interrupt, 10 a conversion 8000 times a second, 12 a conversion now, 13 ready (a 1 written while it's
// set acknowledges the interrupt)
static void adcControl(struct SpgState* s, uint16_t v) {
	uint16_t const old = s->io[IO_ADC_CTRL];
	struct SpgTick* const t = &s->tick[SPG_TICK_ADC];
	s->io[IO_ADC_CTRL] = v & (uint16_t) ~0x2000;
	if ((old & v) & 0x2000) {
		s->io[IO_INT_STATUS] &= (uint16_t) ~0x2000;
	}
	if (!(v & 1)) {
		t->period = 0;
		return;
	}
	s->io[IO_ADC_CTRL] |= 0x2000;
	if ((v & ~old) & 0x1000) {
		s->io[IO_ADC_CTRL] &= (uint16_t) ~0x3000;
		s->io[IO_ADC_DATA] &= 0x7FFF;
		t->period = (uint64_t) (16u << (v >> 2 & 3)) << 16;
		t->next = (s->clock << 16) + t->period;
	}
	if (v & 0x0400) {
		s->io[IO_ADC_DATA] &= 0x7FFF;
		tickSet(s, SPG_TICK_ADC, 8000);
	}
}

static void ioWrite(struct Spg2xx* m, unsigned r, uint16_t v) {
	struct SpgState* const s = &m->s;
	switch (r) {
	case 0x01: case 0x06: case 0x0B:
		// A data write goes to the buffer
		s->io[r + 1] = v;
		portWritten(m, (r - 1) / 5);
		return;
	case 0x02: case 0x03: case 0x04: case 0x05: case 0x07: case 0x08: case 0x09: case 0x0A: case 0x0C:
	case 0x0D: case 0x0E: case 0x0F:
		s->io[r] = v;
		portWritten(m, (r - 1) / 5);
		return;
	case IO_TIMEBASE: {
		static const uint32_t tmb2[2][4] = { { 128, 256, 512, 1024 }, { 105000, 210000, 420000, 840000 } };
		s->io[r] = v;
		tickSet(s, SPG_TICK_TMB1, timebase1(s));
		tickSet(s, SPG_TICK_TMB2, tmb2[v >> 4 & 1][v >> 2 & 3]);
		if ((s->io[IO_TIMER_A_CTRL] & 0x3F) == (3 << 3 | 5)) {
			timerASource(s);
		}
		return;
	}
	case IO_TIMEBASE + 1:
		s->div2k = s->div1k = s->div4 = 0;
		return;
	case IO_TIMER_A:
		s->io[r] = s->preloadA = v;
		return;
	case IO_TIMER_A_CTRL:
		s->io[r] = v;
		timerASource(s);
		return;
	case IO_TIMER_A_CLEAR:
		s->io[IO_INT_STATUS] &= (uint16_t) ~0x0800;
		return;
	case IO_TIMER_B:
		s->io[r] = s->preloadB = v;
		return;
	case IO_TIMER_B_CTRL:
		s->io[r] = v;
		if (s->io[IO_TIMER_B_ON] & 1) {
			timerBSource(s);
		}
		return;
	case IO_TIMER_B_ON:
		s->io[r] = v & 1;
		timerBSource(s);
		return;
	case IO_TIMER_B_CLEAR:
		s->io[IO_INT_STATUS] &= (uint16_t) ~0x0400;
		return;
	case IO_UART_STATUS:
		if (m->portChip & (PLUG_CHIP_REMOTE | PLUG_CHIP_DESK)) {
			s->io[r] &= (uint16_t) ~(v & 3);
			s->io[IO_INT_STATUS] &= (uint16_t) ~0x0100;
			return;
		}
		if (m->portChip & PLUG_CHIP_VOICE) {
			s->io[r] &= (uint16_t) ~(v & 3);
			return;
		}
		break;
	case IO_UART_TX:
		// The UART sends at once; only the controllers and the voice chip listen
		if (m->portChip & PLUG_CHIP_VOICE) {
			voiceTook(s, (uint8_t) v);
			return;
		}
		if (m->portChip & PLUG_CHIP_REMOTE) {
			s->io[IO_UART_STATUS] |= 2;  // the remote is sent an answer, which each byte's end is waited for
			return;
		}
		if (m->portChip & PLUG_CHIP_CONTROLLERS) {
			controllerTook(s, (uint8_t) v);
			return;
		}
		break;
	case IO_SPI_CTRL: case IO_SPI_TX_STATUS: case IO_SPI_TX: case IO_SPI_RX_STATUS: case IO_SPI_MISC:
		if (!(m->portChip & PLUG_CHIP_TOUCH)) {
			break;
		}
		if (r == IO_SPI_TX_STATUS || r == IO_SPI_RX_STATUS) {
			// Writing the flag clears it
			s->io[r] = (uint16_t) ((v & 0x40F0) | (s->io[r] & ~v & 0x8000));
		} else if (r == IO_SPI_MISC) {
			s->io[r] = (uint16_t) ((v & 0x0300) | (s->io[r] & 4));
		} else {
			s->io[r] = v;
			if (r == IO_SPI_TX && (s->io[IO_SPI_CTRL] & 0x8000)) {
				tickSet(s, SPG_TICK_KEYBOARD, CLOCK / (16u << (s->io[IO_SPI_CTRL] & 7)));
			}
		}
		return;
	case IO_SIO_SETUP:
		// The serial interface: bit 10 starts it, and it's ready (status bit 15) at once
		s->io[r] = v;
		s->io[IO_SIO_STATUS] = (v & 0x0400) ? 0x8000 : 0;
		if (v & 0x0400) {
			speechControl(&s->speech, s->io[IO_SIO_CONTROL]);
		}
		return;
	case IO_SIO_DATA:
		s->io[r] = v;
		if (m->portChip & PLUG_CHIP_SPEECH) {
			speechWord(&s->speech, v);
		}
		return;
	case IO_INT_STATUS:
		s->io[r] &= (uint16_t) ~v;
		return;
	case 0x58: {
		// The I2C block's command: a byte to or from a serial EEPROM, done at once
		unsigned const size = m->board->eeprom;
		unsigned const at = ((s->io[0x5B] & 6u) << 7 | (s->io[0x5C] & 0xFFu)) & (size ? size - 1 : 0);
		if (v & 0x40) {
			s->io[0x5E] = size ? s->eeprom.data[at] : 0xFF;
			if ((m->portChip & PLUG_CHIP_CAMERA) && (m->held & PLUG_START)) {
				s->io[0x5E] = 0;  // a hand over the lens: the camera's brightness readings are dark
			}
		} else if (size) {
			s->eeprom.data[at] = (uint8_t) s->io[0x5D];
		}
		s->io[r] = v;
		s->io[0x59] |= 1;
		return;
	}
	case 0x59:
		s->io[r] &= (uint16_t) ~v;
		return;
	case IO_ADC_CTRL:
		adcControl(s, v);
		return;
	case IO_ADC_PAD:
		s->io[r] = v;
		if (!(v >> (s->io[IO_ADC_CTRL] >> 4 & 3) & 1)) {
			s->tick[SPG_TICK_ADC].period = 0;
		}
		return;
	case IO_RANDOM: case IO_RANDOM + 1:
		s->io[r] = v & 0x7FFF;
		return;
	case IO_FIQ_SELECT:
		s->io[r] = v;
		s->fiqSelect = v & 7;
		return;
	case IO_DS:
		s->cpu.r[UNSP_SR] = (uint16_t) ((s->cpu.r[UNSP_SR] & 0x3FF) | (v & 0x3F) << 10);
		return;
	}
	s->io[r] = v;
}

static uint16_t spgRead(struct Spg2xx* m, uint32_t a);
static void spgWrite(struct Spg2xx* m, uint32_t a, uint16_t v);

static void videoWrite(struct Spg2xx* m, unsigned r, uint16_t v) {
	struct SpgState* const s = &m->s;
	switch (r) {
	case 0x10: case 0x16: v &= 0x1FF; break;
	case 0x11: case 0x17: v &= 0xFF; break;
	case 0x2A: v &= 3; break;
	case 0x30: v &= 0xFF; break;
	case 0x36: case 0x37: v &= 0x1FF; break;
	case 0x3E: case 0x3F: case V_LINE: return;
	case V_INT_ENABLE: v &= 7; break;
	case V_INT_STATUS:
		s->video[r] &= (uint16_t) ~v;
		return;
	case 0x70: v &= 0x3FFF; break;
	case 0x71: v &= 0x3FF; break;
	case 0x72: {
		// Sprite DMA from the first 16K words; anything past sprite RAM's end is dropped
		unsigned const n = (v & 0x3FF) ? (v & 0x3FF) : 0x400;
		for (unsigned i = 0; i < n; i++) {
			unsigned const to = s->video[0x71] + i;
			uint16_t const w = spgRead(m, s->video[0x70] + i);
			if (to < 0x400) {
				s->sprites[to] = w;
			}
		}
		s->video[r] = 0;
		if (s->video[V_INT_ENABLE] & 4) {
			s->video[V_INT_STATUS] |= 4;
		}
		return;
	}
	}
	s->video[r] = v;
}

// A flash board's chip: AMD's command set (Spansion S29GL064S data sheet), word mode. Programs and
// erases finish at once, so a status read already gives the data.
enum { FLASH_READ, FLASH_ID, FLASH_PROGRAM, FLASH_ERASE };

static uint16_t flashId(uint32_t a) {
	switch (a & 0xFF) {
	case 0x00: return 0x0001;
	case 0x01: return 0x227E;
	case 0x0E: return 0x220C;
	case 0x0F: return 0x2201;
	default: return 0;
	}
}

static void flashWrite(struct Spg2xx* m, uint32_t a, uint16_t v) {
	struct SpgState* const s = &m->s;
	a &= m->romMask;
	uint16_t const command = v & 0xFF, at = a & 0x7FF;
	if (s->flashMode == FLASH_PROGRAM) {
		m->flash[a] &= v;
		s->flashMode = FLASH_READ;
		return;
	}
	if (command == 0xF0) {
		s->flashMode = FLASH_READ;
		s->flashCycle = 0;
		return;
	}
	switch (s->flashCycle) {
	case 0:
		s->flashCycle = at == 0x555 && command == 0xAA;
		return;
	case 1:
		s->flashCycle = at == 0x2AA && command == 0x55 ? 2 : 0;
		return;
	}
	s->flashCycle = 0;
	if (s->flashMode == FLASH_ERASE) {
		s->flashMode = FLASH_READ;
		if (command == 0x10 && at == 0x555) {
			for (uint32_t i = 0; i <= m->romMask; i++) {
				m->flash[i] = 0xFFFF;
			}
		} else if (command == 0x30) {
			uint32_t const first = a & ~0x7FFFu; // 32K-word sectors
			for (uint32_t i = 0; i < 0x8000; i++) {
				m->flash[first + i] = 0xFFFF;
			}
		}
		return;
	}
	if (at != 0x555) {
		return;
	}
	s->flashMode = command == 0x90 ? FLASH_ID : command == 0xA0 ? FLASH_PROGRAM : command == 0x80 ? FLASH_ERASE : FLASH_READ;
}

// Where the beam is across the current line, 0-319
static unsigned dot(const struct Spg2xx* m) {
	const struct SpgState* const s = &m->s;
	uint64_t const begin = s->frameStart + lineStart(m, s->line), end = s->frameStart + lineStart(m, s->line + 1);
	uint64_t const d = s->clock > begin ? (s->clock - begin) * SPG_WIDTH / (end - begin) : 0;
	return d < SPG_WIDTH ? (unsigned) d : SPG_WIDTH - 1;
}

// The SPG110's registers and RAM below 0x4000: 4K words of RAM, video at 0x2000, sound at 0x3000 (eight
// channels and the controls at 0x3100) and the I/O block at 0x3200. The unused RAM past 4K holds what's
// written at 0x3080-0x30FF
static uint16_t spg110LowRead(struct Spg2xx* m, uint32_t a) {
	struct SpgState* const s = &m->s;
	if (a < 0x1000) {
		return s->ram[a];
	}
	switch (a >> 8) {
	case 0x20: return spg110Read(m, a & 0xFF, dot(m));
	case 0x21: return s->scroll[a & 0xFF];
	case 0x22: return s->hcomp[a & 0xFF];
	case 0x30: return (a & 0x80) ? s->ram[0x1000 + (a & 0x7F)] : spgSoundRead(m, a);
	case 0x31: return (a & 0xF0) ? 0 : spgSoundRead(m, 0x3400 + (a & 0x0F));
	case 0x32: return (a & 0xFF) < 0x30 ? ioRead(m, a & 0xFF) : 0;
	}
	return 0;
}

static void spg110LowWrite(struct Spg2xx* m, uint32_t a, uint16_t v) {
	struct SpgState* const s = &m->s;
	if (a < 0x1000) {
		s->ram[a] = v;
		return;
	}
	switch (a >> 8) {
	case 0x20: spg110Write(m, a & 0xFF, v); return;
	case 0x21: s->scroll[a & 0xFF] = v; return;
	case 0x22: s->hcomp[a & 0xFF] = v; return;
	case 0x30:
		if (a & 0x80) {
			s->ram[0x1000 + (a & 0x7F)] = v;
		} else {
			spgSoundWrite(m, a, v);
		}
		return;
	case 0x31:
		if (!(a & 0xF0)) {
			spgSoundWrite(m, 0x3400 + (a & 0x0F), v);
		}
		return;
	case 0x32:
		if ((a & 0xFF) < 0x30) {
			ioWrite(m, a & 0xFF, v);
		}
		return;
	}
}

static uint16_t spgRead(struct Spg2xx* m, uint32_t a) {
	struct SpgState* const s = &m->s;
	a &= 0x3FFFFF;
	if (a >= 0x4000) {
		if (a - m->board->ram < m->board->ramWords) {
			return m->ram[a - m->board->ram];
		}
		if (m->s.flashMode == FLASH_ID && a < m->board->rom) {
			return flashId(a);
		}
		if (m->board->bankLines) {
			uint32_t off = a & (m->board->rom - 1);
			uint32_t const half = m->board->rom >> 1;
			if (m->bankUpper && off >= half) {
				off = (off & (half - 1)) + m->s.bankUpper;
			}
			off += m->s.bankWhole;   // a ROM on two chips needn't be a power of two
			return m->rom[off < m->romWords ? off : off & m->romMask];
		}
		if (m->board->mirrored) {
			return m->rom[a & m->romMask];
		}
		return a < m->board->rom ? m->rom[a < m->romWords ? a : a & m->romMask] : 0;
	}
	if (m->spg110) {
		return spg110LowRead(m, a);
	}
	if (a < 0x2800) {
		return s->ram[a];
	}
	switch (a >> 8) {
	case 0x28:
		switch (a & 0xFF) {
		case V_LINE: return s->line;
		case 0x3E: case 0x3F: return 0;
		}
		return s->video[a & 0xFF];
	case 0x29: return s->scroll[a & 0xFF];
	case 0x2A: return s->hcomp[a & 0xFF];
	case 0x2B: return s->palette[a & 0xFF];
	case 0x2C: case 0x2D: case 0x2E: case 0x2F: return s->sprites[a & 0x3FF];
	case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
		return spgSoundRead(m, a);
	case 0x3D: return ioRead(m, a & 0xFF);
	case 0x3E:
		if ((a & 0xFF) < 4) {
			return (a & 3) == 2 ? 0 : s->dma[a & 3];
		}
		return 0;
	}
	return 0;
}

static void spgWrite(struct Spg2xx* m, uint32_t a, uint16_t v) {
	struct SpgState* const s = &m->s;
	a &= 0x3FFFFF;
	if (a >= 0x4000) {
		if (a - m->board->ram < m->board->ramWords) {
			m->ram[a - m->board->ram] = v;
		} else if (m->flash && a < m->board->rom) {
			flashWrite(m, a, v);
		}
		return;
	}
	if (m->spg110) {
		spg110LowWrite(m, a, v);
		return;
	}
	if (a < 0x2800) {
		s->ram[a] = v;
		return;
	}
	switch (a >> 8) {
	case 0x28: videoWrite(m, a & 0xFF, v); return;
	case 0x29: s->scroll[a & 0xFF] = v; return;
	case 0x2A: s->hcomp[a & 0xFF] = v; return;
	case 0x2B: s->palette[a & 0xFF] = v; return;
	case 0x2C: case 0x2D: case 0x2E: case 0x2F: s->sprites[a & 0x3FF] = v; return;
	case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
		spgSoundWrite(m, a, v);
		return;
	case 0x3D: ioWrite(m, a & 0xFF, v); return;
	case 0x3E:
		switch (a & 0xFF) {
		case 0: case 1: case 3:
			s->dma[a & 3] = v;
			return;
		case 2:
			// System DMA: a write of the length copies at once (lengths with the top two bits set are
			// ignored), into the first 16K words
			if (!(v & 0xC000)) {
				uint32_t from = (uint32_t) (s->dma[1] & 0x3F) << 16 | s->dma[0];
				uint16_t to = s->dma[3] & 0x3FFF;
				for (unsigned i = 0; i < v; i++) {
					spgWrite(m, (to + i) & 0x3FFF, spgRead(m, from + i));
				}
				from += v;
				s->dma[0] = (uint16_t) from;
				s->dma[1] = (from >> 16) & 0x3F;
				s->dma[3] = (uint16_t) ((to + v) & 0x3FFF);
			}
			return;
		}
	}
}

uint16_t spgBusRead(struct Spg2xx* m, uint32_t a) {
	return spgRead(m, a);
}

static unsigned spgIrq(struct Spg2xx* m) {
	bool fiq;
	return irqLines(m, &fiq);
}

static bool spgFiq(struct Spg2xx* m) {
	bool fiq;
	irqLines(m, &fiq);
	return fiq;
}

#define UNSP_NAME(x) spgCpu##x
#define UNSP_BUS struct Spg2xx
#define UNSP_READ(m, a) spgRead(m, a)
#define UNSP_WRITE(m, a, v) spgWrite(m, a, v)
#define UNSP_FIQ(m) spgFiq(m)
#define UNSP_IRQ(m) spgIrq(m)
// ISA 1.1: games jump across pages with the 22-bit GOTO and keep 1.1's cycle counts (docs/OPEN.md)
#define UNSP_ISA 11
#include "../unsp/unsp.inc"

// A periodic source fires
static void ticked(struct Spg2xx* m, unsigned which) {
	struct SpgState* const s = &m->s;
	switch (which) {
	case SPG_TICK_SOUND:
		spgSoundSample(m);
		break;
	case SPG_TICK_KEYBOARD:
		if (m->portChip & PLUG_CHIP_TOUCH) {
			spiTicked(s);
		} else if (m->portChip & PLUG_CHIP_MOUSE) {
			mouseTicked(s);
		} else if (m->portChip & PLUG_CHIP_VOICE) {
			voiceTicked(s);
		} else if (m->portChip & PLUG_CHIP_REMOTE) {
			remoteTicked(s);
		} else if (m->portChip & PLUG_CHIP_DESK) {
			deskTicked(s);
		} else {
			keyboardTicked(s);
		}
		break;
	case SPG_TICK_VIDEO_DMA:
		s->tick[which].period = 0;
		spg110DmaDone(s);
		break;
	case SPG_TICK_ADC:
		// A conversion done; only the 8000-a-second kind comes round again
		if (!(s->io[IO_ADC_CTRL] & 0x0400)) {
			s->tick[SPG_TICK_ADC].period = 0;
		}
		s->io[IO_ADC_DATA] = (uint16_t) (m->adc[s->io[IO_ADC_CTRL] >> 4 & 3] | 0x8000);
		if (m->pen && m->pen->sensed && !(s->io[IO_ADC_CTRL] & 0x30) && (s->io[7] & 4)) {
			s->io[IO_ADC_DATA] = s->touchDown ? 0x8000 : 0x8FFF;
		}
		s->io[IO_ADC_CTRL] |= 0x2000;
		if (s->io[IO_ADC_CTRL] & 0x0200) {
			s->io[IO_INT_STATUS] |= 0x2000;
		}
		break;
	case SPG_TICK_4096:
		s->io[IO_INT_STATUS] |= 0x0040;
		if (++s->div2k == 2) {
			s->div2k = 0;
			s->io[IO_INT_STATUS] |= 0x0020;
			if (++s->div1k == 2) {
				s->div1k = 0;
				s->io[IO_INT_STATUS] |= 0x0010;
				if (++s->div4 == 256) {
					s->div4 = 0;
					s->io[IO_INT_STATUS] |= 0x0008;
				}
			}
		}
		break;
	case SPG_TICK_TMB1:
	case SPG_TICK_TMB2:
		s->io[IO_INT_STATUS] |= (uint16_t) (1u << (which - SPG_TICK_TMB1));
		break;
	case SPG_TICK_TIMER_A: {
		unsigned const every = timerADivider(s);
		if (every && ++s->divider >= every) {
			s->divider = 0;
			if (++s->io[IO_TIMER_A] == 0) {
				s->io[IO_TIMER_A] = s->preloadA;
				s->io[IO_INT_STATUS] |= 0x0800;
			}
		}
		break;
	}
	case SPG_TICK_TIMER_B:
		if (++s->io[IO_TIMER_B] == 0) {
			s->io[IO_TIMER_B] = s->preloadB;
			s->io[IO_INT_STATUS] |= 0x0400;
		}
		break;
	}
}

void spgDmaTimer(struct Spg2xx* m, uint32_t hz) {
	tickSet(&m->s, SPG_TICK_VIDEO_DMA, hz);
}

// Runs the CPU to cycle `until` of the machine's clock, firing the periodic sources on the way
static void runTo(struct Spg2xx* m, uint64_t until) {
	struct SpgState* const s = &m->s;
	while (s->clock < until) {
		uint64_t next = until;
		for (unsigned i = 0; i < SPG_TICKS; i++) {
			if (s->tick[i].period) {
				uint64_t const at = (s->tick[i].next + 0xFFFF) >> 16;
				if (at < next) {
					next = at;
				}
			}
		}
		s->tickArmed = false;
		while (s->clock < next && !s->tickArmed) {
			s->clock += (uint64_t) spgCpuStep(m, &s->cpu);
		}
		for (unsigned i = 0; i < SPG_TICKS; i++) {
			struct SpgTick* const t = &s->tick[i];
			while (t->period && t->next <= s->clock << 16) {
				t->next += t->period;
				ticked(m, i);
			}
		}
	}
}

static uint16_t rgbMix(uint16_t under, uint16_t over, unsigned level) {
	uint16_t r = 0;
	for (unsigned shift = 0; shift < 15; shift += 5) {
		unsigned const a = under >> shift & 31, b = over >> shift & 31;
		r |= (uint16_t) ((((32 - level) * a + level * b) >> 5) << shift);
	}
	return r;
}

// A row of a tile or sprite: w pixels of bpp bits from the word at addr on, high byte first, top bit
// first, onto the line from x on (wrapping at wrap), through the palette from base
static void strip(struct Spg2xx* m, int x, unsigned w, uint32_t addr, unsigned bpp, bool flipX, unsigned base,
                  bool blend, unsigned wrap) {
	static const uint8_t levels[4] = { 8, 16, 24, 32 };
	unsigned const level = levels[m->s.video[0x2A] & 3];
	uint32_t bits = 0;
	unsigned have = 0;
	for (unsigned i = 0; i < w; i++) {
		if (have < bpp) {
			uint16_t const v = spgRead(m, addr++);
			bits = bits << 16 | (uint16_t) (v << 8 | v >> 8);
			have += 16;
		}
		have -= bpp;
		unsigned const pixel = bits >> have & ((1u << bpp) - 1);
		unsigned const at = (unsigned) (x + (int) (flipX ? w - 1 - i : i)) & wrap;
		if (at >= SPG_WIDTH) {
			continue;
		}
		uint16_t const rgb = m->s.palette[(base + pixel) & 0xFF];
		if (rgb & 0x8000) {
			continue;
		}
		uint16_t* const to = &m->lineBuffer[at];
		*to = blend && !(*to & 0x8000) ? rgbMix(*to, rgb, level) : rgb;
	}
}

// The palette's first entry for a palette bank at a colour depth: bank times 16 with the depth's bits clear
static unsigned paletteBase(unsigned attr, unsigned bpp) {
	return ((attr & 0x0F00) >> 4) >> bpp << bpp;
}

// Page 0 or 1 at one depth on one line
static void drawPage(struct Spg2xx* m, unsigned line, unsigned depth, unsigned page) {
	struct SpgState* const s = &m->s;
	uint16_t const* const r = &s->video[page ? 0x16 : 0x10];
	unsigned const attr = r[2], ctrl = r[3];
	if (!(ctrl & 8) || (attr >> 12 & 3) != depth) {
		return;
	}
	unsigned const bpp = ((attr & 3) + 1) * 2;
	uint32_t const graphics = (uint32_t) s->video[0x20 + page] * 0x40;
	if (ctrl & 1) {
		// Line map: each line's data from a table of addresses, a palette byte for each line
		unsigned const row = (line + r[1]) & 0xFF;
		uint16_t const low = spgRead(m, r[4] + row);
		uint16_t pal = spgRead(m, r[5] + row / 2);
		pal = (line & 1) ? pal >> 8 : pal & 0xFF;
		uint32_t const from = (uint32_t) pal << 16 | low;
		if (ctrl & 0x80) {
			for (unsigned x = 0; x < SPG_WIDTH; x++) {
				uint16_t const v = spgRead(m, from + x);
				if (!(v & 0x8000)) {
					m->lineBuffer[x] = v;
				}
			}
		} else {
			strip(m, 0, SPG_WIDTH, from, bpp, false, paletteBase(attr, bpp), false, 0x1FF);
		}
		return;
	}
	unsigned shown = line;
	if (ctrl & 0x40) {
		// Vertical compression: screen lines from the start line on step through the page's lines
		int step = s->video[0x1E] & 0xFF;
		step = step >= 0x80 ? step - 0x100 : step;
		int inc = s->video[0x1C] << 4, count = 0;
		int now = 0;
		bool found = false;
		for (unsigned i = s->video[0x1D]; i <= line; i++) {
			if (i == line) {
				found = now >= 0 && now < 256;
				break;
			}
			count += inc;
			while (count >= 0x200) {
				now++;
				inc += step;
				count -= 0x200;
			}
		}
		if (!found) {
			return;
		}
		shown = (unsigned) now;
	}
	unsigned const tileW = 8u << (attr >> 4 & 3), tileH = 8u << (attr >> 6 & 3);
	unsigned const across = 512 / tileW, wordsPerRow = bpp * tileW / 16, wordsPerTile = wordsPerRow * tileH;
	unsigned const y = (shown + r[1]) & 0xFF, tileRow = y / tileH, inTile = y % tileH;
	int xscroll = r[0];
	if (ctrl & 0x10) {
		xscroll += (int16_t) s->scroll[(shown + r[1]) & 0xFF];
	}
	int const first = xscroll >> (3 + (attr >> 4 & 3));
	for (unsigned col = 0; col <= SPG_WIDTH / tileW; col++) {
		unsigned const tx = (unsigned) (col + (unsigned) first) & (across - 1);
		unsigned const at = tx + across * tileRow;
		uint16_t const tile = spgRead(m, (ctrl & 4) ? r[4] : r[4] + at);
		if (!tile) {
			continue;
		}
		unsigned a = attr, blend = ctrl & 0x100;
		if (!(ctrl & 2)) {
			uint16_t e = spgRead(m, (ctrl & 4) ? r[5] : r[5] + at / 2);
			e = (tx & 1) ? e >> 8 : e & 0xFF;
			a = (a & ~0x0F0Cu) | (e >> 2 & 0x0C) | (e << 8 & 0x0F00);
			blend = e & 0x40;
		}
		unsigned const row = (a & 8) ? tileH - 1 - inTile : inTile;
		int const x = (int) (col * tileW) - (xscroll & (int) (tileW - 1));
		strip(m, x, tileW, graphics + wordsPerTile * tile + wordsPerRow * row, bpp, a & 4, paletteBase(a, bpp), blend,
		      0x1FF);
	}
}

static void drawSprites(struct Spg2xx* m, unsigned line, unsigned depth) {
	struct SpgState* const s = &m->s;
	if (!(s->video[V_SPRITE_CTRL] & 1)) {
		return;
	}
	uint32_t const graphics = (uint32_t) s->video[0x22] * 0x40;
	for (unsigned n = 0; n < m->sprites; n++) {
		uint16_t const* const sp = &s->sprites[4 * n];
		unsigned const attr = sp[3];
		if (!sp[0] || (attr >> 12 & 3) != depth) {
			continue;
		}
		unsigned const w = 8u << (attr >> 4 & 3), h = 8u << (attr >> 6 & 3);
		int x = (int16_t) sp[1], y = (int16_t) sp[2];
		if (!(s->video[V_SPRITE_CTRL] & 2)) {
			// From the centre of the screen, Y up
			x = 160 + x - (int) w / 2;
			y = 128 - y - (int) h / 2;
		}
		unsigned const row = (line - (unsigned) y) & 0x1FF;
		if (row >= h) {
			continue;
		}
		unsigned const bpp = ((attr & 3) + 1) * 2, wordsPerRow = bpp * w / 16;
		unsigned const r = (attr & 8) ? h - 1 - row : row;
		strip(m, x & 0x1FF, w, graphics + wordsPerRow * h * sp[0] + wordsPerRow * r, bpp, attr & 4, paletteBase(attr, bpp),
		      attr & 0x4000, 0x1FF);
	}
}

static uint32_t rgb888(const struct SpgState* s, uint16_t c) {
	int ch[3];
	for (int i = 0; i < 3; i++) {
		unsigned const v = c >> (10 - 5 * i) & 31;
		ch[i] = (int) (v << 3 | v >> 2);
	}
	unsigned const sat = s->video[0x3C] & 0xFF;
	if (sat != 0x20) {
		// Saturation: each channel moved from the grey of the same brightness, by (255 - sat) / 223
		int const luma = (ch[0] * 299 + ch[1] * 587 + ch[2] * 114) / 1000;
		for (int i = 0; i < 3; i++) {
			int v = luma + (ch[i] - luma) * (255 - (int) sat) / 223;
			ch[i] = v < 0 ? 0 : v > 255 ? 255 : v;
		}
	}
	unsigned const fade = s->video[0x30];
	for (int i = 0; i < 3; i++) {
		ch[i] = ch[i] > (int) fade ? ch[i] - (int) fade : 0;
	}
	return (uint32_t) ch[0] << 16 | (uint32_t) ch[1] << 8 | (uint32_t) ch[2];
}

static void drawLine(struct Spg2xx* m, unsigned line) {
	for (unsigned x = 0; x < SPG_WIDTH; x++) {
		m->lineBuffer[x] = 0x8000;
	}
	for (unsigned depth = 0; depth < 4; depth++) {
		drawPage(m, line, depth, 0);
		drawPage(m, line, depth, 1);
		drawSprites(m, line, depth);
	}
	uint32_t* const to = &m->picture[line * SPG_WIDTH];
	for (unsigned x = 0; x < SPG_WIDTH; x++) {
		uint16_t const c = m->lineBuffer[x];
		to[x] = rgb888(&m->s, (c & 0x8000) ? 0 : c);
	}
}

bool spgInit(struct Spg2xx* m, uint16_t* rom, uint32_t words, const struct PlugBoard* board,
             const struct PlugPorts* ports, uint8_t serialPort, const struct PlugPulse* pulse, uint32_t portChip,
             const struct PlugPen* pen, const struct PlugKeys* keys, bool spg110) {
	memset(m, 0, sizeof *m);
	m->spg110 = spg110;
	m->board = board;
	m->ports = ports;
	m->rom = rom;
	m->serialPort = serialPort;
	m->portChip = portChip;
	m->pulse = pulse;
	m->pen = pen;
	m->keys = keys;
	m->flash = (board->flags & PLUG_BOARD_FLASH) ? rom : NULL;
	// A mirrored window (a power of two) repeats through the map, and the ROM repeats through it; a
	// banked board's ROM goes on through its banks
	uint32_t const most = board->bankLines ? 0x8000000 : 0x400000;
	uint32_t size = 1;
	while (size * 2 <= words && size * 2 <= most) {
		size <<= 1;
	}
	if (board->mirrored && !board->bankLines && size > board->rom) {
		size = board->rom;
	}
	m->romMask = size - 1;
	m->romWords = words;
	m->sprites = board->sprites;
	for (unsigned i = 0; i < board->bankLines; i++) {
		m->bankUpper |= (board->bank[i].flags & PLUG_LINE_UPPER) != 0;
	}
	memcpy(m->pins, ports->idle, sizeof m->pins);
	// A wired channel rests at its middle, as a stick does, and a pedal at 0; one with nothing on it reads
	// full scale
	for (unsigned i = 0; i < 4; i++) {
		m->adc[i] = (board->pedals >> i & 1) ? 0 : (board->adc >> i & 1) ? 0x800 : 0xFFF;
	}
	// A new EEPROM comes erased
	memset(m->s.eeprom.data, 0xFF, sizeof m->s.eeprom.data);
	memset(m->s.microwire.data, 0xFF, sizeof m->s.microwire.data);
	memset(m->s.serial, 0xFF, sizeof m->s.serial);
	if (board->ramWords) {
		m->ram = calloc(board->ramWords, sizeof *m->ram);
		if (!m->ram) {
			return false;
		}
	}
	return true;
}

void spgFree(struct Spg2xx* m) {
	free(m->ram);
	m->ram = NULL;
}

void spgReset(struct Spg2xx* m) {
	struct SpgState* const s = &m->s;
	uint8_t eeprom[I2CMEM_MAX];
	memcpy(eeprom, s->eeprom.data, sizeof eeprom);
	uint8_t microwire[sizeof s->microwire.data];
	memcpy(microwire, s->microwire.data, sizeof microwire);
	uint8_t serial[sizeof s->serial];
	memcpy(serial, s->serial, sizeof serial);
	uint64_t const clock = s->clock;
	memset(s, 0, sizeof *s);
	// The poker boards read a controller's flag before they write it, which only works with RAM that
	// powers up other than zero; elsewhere RAM starts at zero, as MAME has it
	if (m->portChip & PLUG_CHIP_CONTROLLERS) {
		memset(s->ram, 0xFF, sizeof s->ram);
	}
	s->clock = clock;
	memcpy(s->eeprom.data, eeprom, sizeof eeprom);
	memcpy(s->microwire.data, microwire, sizeof microwire);
	mwMemReset(&s->microwire);
	memcpy(s->serial, serial, sizeof serial);
	i2cMemReset(&s->eeprom, m->board->eeprom ? m->board->eeprom : 512);
	s->video[0x36] = s->video[0x37] = 0x1FF;
	if (!m->spg110) {
		s->video[0x3C] = 0x20;
		s->video[V_SPRITE_CTRL] = 1;
	}
	s->io[IO_EXT_MEMORY] = 0x0028;
	s->io[IO_RANDOM] = 0x1418;
	s->io[IO_RANDOM + 1] = 0x1658;
	s->fiqSelect = 0xFF;
	s->keyboardClock = s->keyboardData = true;
	if (m->board->bankLines) {
		bankUpdate(m, true);
	}
	tickSet(s, SPG_TICK_4096, 4096);
	spgSoundReset(&s->sound);
	s->sound.spg110 = m->spg110;
	s->tick[SPG_TICK_SOUND].period = (uint64_t) SPG_SOUND_CYCLES << 16;
	s->tick[SPG_TICK_SOUND].next = (s->clock + SPG_SOUND_CYCLES) << 16;
	spgCpuReset(m, &s->cpu);
}

// The storybook's wheel, two switches on port A a quarter of a turn apart: up and down turn it while they're held
static uint16_t wheelTurned(struct SpgState* s, uint16_t buttons) {
	enum { WHEEL_FRAMES = 6 };
	if (!(buttons & (PLUG_UP | PLUG_DOWN))) {
		s->wheelWait = 0;
	} else if (s->wheelWait) {
		s->wheelWait--;
	} else {
		s->wheel = (s->wheel + ((buttons & PLUG_DOWN) ? 1 : 3)) & 3;
		s->wheelWait = WHEEL_FRAMES - 1;
	}
	static uint16_t const places[4] = { 0, 0x2000, 0x6000, 0x4000 };
	return places[s->wheel];
}

// And its switch on port C pin 2, which has the program ask whether to go on with the TV or without: L or R slides it
static uint16_t switchSlid(struct SpgState* s, uint16_t buttons) {
	bool const held = buttons & (PLUG_L | PLUG_R);
	s->slidOver ^= held && !s->slideHeld;
	s->slideHeld = held;
	return s->slidOver ? 4 : 0;
}

// The exercise bike (docs/notes/bike.md). The handlebar closes one of five contacts on port A pins 0 to 4, or two between
// them. The pedals, turned forward by R and back by L, pass a sensor on pin 5 and then one on pin 6: each pulls C0 low as
// well and interrupts
enum { POWER_HELD = 1, POWER_OFF = 2 };

static void bikeSwitched(struct Spg2xx* m, uint16_t pressed) {
	// Port B pin 5 holds the bike's power on: once a program has raised it, letting it fall is switching off.
	// Any button switches it on again
	struct SpgState* const s = &m->s;
	uint16_t const* const b = &s->io[6];
	if (s->power == POWER_OFF) {
		if (pressed) {
			spgReset(m);
		}
	} else if (b[2] & b[3] & 0x20) {
		s->power = (b[1] & 0x20) ? POWER_HELD : s->power == POWER_HELD ? POWER_OFF : 0;
	}
}

static void bikeRidden(struct Spg2xx* m, uint16_t buttons, int steer) {
	enum { PEDAL_TURN = 24 };
	struct SpgState* const s = &m->s;
	unsigned const at = (unsigned) (steer + 32768 + 4096) / 8192;
	m->adc[2] = 0;  // the handlebar's cable is in: it grounds port B pin 6
	m->pins[0] ^= (uint16_t) (1u << at / 2 | 1u << (at + 1) / 2);
	if (buttons & (PLUG_L | PLUG_R)) {
		s->crank = (uint8_t) ((s->crank + ((buttons & PLUG_R) ? 1 : PEDAL_TURN - 1)) % PEDAL_TURN);
		if (s->crank == 0 || s->crank == PEDAL_TURN / 4) {
			m->pins[0] ^= s->crank ? 0x40 : 0x20;
			m->pins[2] ^= 1;
			s->io[IO_INT_STATUS] |= 0x0200;
		}
	}
}

void spgButtons(struct Spg2xx* m, uint16_t buttons, const int16_t stick[2]) {
	memcpy(m->pins, m->ports->idle, sizeof m->pins);
	m->extra = 0;
	if (m->keys && (buttons & (PLUG_L2 | PLUG_R2))) {
		m->extra = (buttons & 0xFFFu) << ((buttons & PLUG_L2) ? 0 : 12);
		buttons &= (uint16_t) ~0xFFFu;
	}
	static uint16_t const keyButtons[8] = { PLUG_RIGHT, PLUG_LEFT, PLUG_DOWN, PLUG_UP, PLUG_A, PLUG_X, PLUG_B, PLUG_START };
	if (m->portChip & PLUG_CHIP_CONTROLLERS) {
		uint16_t const pressed = (uint16_t) (buttons & ~m->held);
		m->s.controllerLatch |= (uint8_t) (((pressed & PLUG_A) ? 1 : 0) | ((pressed & (PLUG_B | PLUG_START)) ? 2 : 0));
		if (m->s.controllerLatch && m->s.controllerMode == CONTROLLER_IDLE) {
			controllerReply(&m->s, (uint8_t) (0x78 | m->s.controllerLatch));
			m->s.controllerLatch = 0;
		}
	}
	if (m->portChip & PLUG_CHIP_VOICE) {
		voiceHeard(&m->s, (uint16_t) (buttons & ~m->held));
	}
	if (m->portChip & PLUG_CHIP_BIKE) {
		bikeSwitched(m, (uint16_t) (buttons & ~m->held));
	}
	m->held = buttons;
	m->keyPressed = 0;
	for (unsigned i = 0; i < 8; i++) {
		m->keyPressed |= (uint16_t) ((buttons & keyButtons[i]) ? 1u << i : 0);
	}
	for (unsigned i = 0; i < 12 && !(m->portChip & (PLUG_CHIP_SHIFTED | PLUG_CHIP_STRUMMED | PLUG_CHIP_REMOTE)); i++) {
		if ((buttons >> i & 1) && m->ports->port[i] < 3 && !m->ports->row[i]) {
			m->pins[m->ports->port[i]] ^= m->ports->mask[i];
		}
	}
	if (m->portChip & PLUG_CHIP_SPEECH) {
		m->pins[0] ^= wheelTurned(&m->s, buttons);
		m->pins[2] ^= switchSlid(&m->s, buttons);
	}
	if (m->portChip & PLUG_CHIP_REMOTE) {
		remoteStarted(&m->s, buttons, stick[0], stick[1]);
	}
	if (m->portChip & PLUG_CHIP_BIKE) {
		bikeRidden(m, buttons, stick[0]);
	}
	// The D-pad, held, pushes the stick all the way over
	int const x = (buttons & PLUG_LEFT) ? -32768 : (buttons & PLUG_RIGHT) ? 32767 : stick[0];
	int const y = (buttons & PLUG_UP) ? -32768 : (buttons & PLUG_DOWN) ? 32767 : stick[1];
	if (m->portChip & PLUG_CHIP_MOUSE) {
		mouseMoved(&m->s, stick);
	}
	if (m->portChip & PLUG_CHIP_DESK) {
		deskMoved(m, buttons, stick[0], stick[1]);
	}
	if (m->portChip & (PLUG_CHIP_TOUCH | PLUG_CHIP_CAMERA)) {
		touchMoved(&m->s, buttons & PLUG_A, (int const[2]) { x, y });
	}
	const struct PlugBoard* const b = m->board;
	for (unsigned i = 0; i < 4; i++) {
		if ((b->stickX | b->stickY) >> i & 1) {
			unsigned const v = (unsigned) (0x800 + ((b->stickX >> i & 1) ? x : y) / 16);
			m->adc[i] = (uint16_t) ((b->stickTurned >> i & 1) ? 0xFFF - v : v);
		}
		if (b->pedals >> i & 1) {
			// A pedal or plunger follows the stick (or the D-pad) pulled down
			m->adc[i] = (uint16_t) (y > 0 ? (uint32_t) y * b->pedalMost / 32767 : 0);
		}
	}
	if (m->pen) {
		// The D-pad moves the pen too, unless the unit has arrows of its own
		bool const arrows = m->ports->port[0] < 3 && !(buttons & PLUG_POINT);
		penMoved(m, buttons, arrows ? (int const[2]) { stick[0], stick[1] } : (int const[2]) { x, y });
	}

}

size_t spgRunFrame(struct Spg2xx* m, uint32_t* picture, int16_t* sound, size_t soundMax) {
	struct SpgState* const s = &m->s;
	m->picture = picture;
	m->sound = sound;
	m->soundMax = soundMax;
	m->soundFrames = 0;
	uint64_t const start = s->clock;
	s->frameStart = start;
	for (unsigned line = 0; line < lines(m); line++) {
		s->line = (uint16_t) line;
		if (m->spg110) {
			// Blank's flag rises as the vertical blank starts and falls as it ends; the screen position's
			// rises at its dot
			if (line == 0 || line == SPG_HEIGHT) {
				spg110Blank(s, line == SPG_HEIGHT);
			}
			uint64_t const begin = start + lineStart(m, line), end = start + lineStart(m, line + 1);
			if (line == s->video[0x36] && s->video[0x36] < SPG_HEIGHT && s->video[0x37] < SPG_WIDTH) {
				runTo(m, begin + (end - begin) * s->video[0x37] / SPG_WIDTH);
				spg110Position(s);
			}
			runTo(m, end);
			if (line < SPG_HEIGHT) {
				spg110DrawLine(m, line);
			}
			continue;
		}
		if (line == SPG_HEIGHT && (m->portChip & PLUG_CHIP_CAMERA) && (s->video[V_MOTION] & 1)) {
			motionMarked(m);
		}
		if (line == 0) {
			s->video[V_INT_STATUS] &= (uint16_t) ~1;
		} else if (line == SPG_HEIGHT && (s->video[V_INT_ENABLE] & 1)) {
			s->video[V_INT_STATUS] |= 1;
		}
		uint64_t const begin = start + lineStart(m, line), end = start + lineStart(m, line + 1);
		if (line == s->video[0x36] && s->video[0x37] < 160) {
			// The screen position interrupt, at its dot (counted in pairs across the line). The vertical blank
			// starts as the last line's picture ends, a fifth of a line before the next line's first dot. Its
			// handler can move the position in that time
			runTo(m, begin + (end - begin) * s->video[0x37] * 2 / SPG_WIDTH + (line == SPG_HEIGHT ? (end - begin) / 5 : 0));
			if ((s->video[V_INT_ENABLE] & 2) && (line != SPG_HEIGHT || s->video[0x36] == SPG_HEIGHT)) {
				s->video[V_INT_STATUS] |= 2;
			}
		}
		runTo(m, end);
		if (line < SPG_HEIGHT) {
			drawLine(m, line);
		}
	}
	if (s->power == POWER_OFF) {
		for (unsigned i = 0; i < SPG_WIDTH * SPG_HEIGHT; i++) {
			picture[i] = rgb888(s, 0);
		}
		memset(sound, 0, m->soundFrames * 2 * sizeof *sound);
	}
	return m->soundFrames;
}

void spgLoaded(struct Spg2xx* m) {
	struct SpgState* const s = &m->s;
	spgCpuLoaded(&s->cpu);
	i2cMemLoaded(&s->eeprom);
	mwMemLoaded(&s->microwire);
	spgSoundLoaded(&s->sound);
	s->sound.spg110 = m->spg110;
	if (s->line >= lines(m)) {
		s->line = 0;
	}
	for (unsigned i = 0; i < SPG_TICKS; i++) {
		// A crafted state's tick far behind the clock would fire for ever
		uint64_t const now = s->clock << 16;
		if (s->tick[i].period && s->tick[i].period < (uint64_t) 16 << 16) {
			s->tick[i].period = 0;
		}
		if (s->tick[i].period && s->tick[i].next + ((uint64_t) CLOCK << 16) < now) {
			s->tick[i].next = now + s->tick[i].period;
		}
	}
}
