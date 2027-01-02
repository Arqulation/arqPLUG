/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "cmjit.h"
#include "a9/machine.h"
#include "../pollux/jit-internal.h"
#include "gparm.h"
#include "../pcf8563.h"
#include "arm.h"
#include "../plug.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The interrupt sources the timers raise
static const uint8_t timerIrq[6] = { 25, 17, 10, 9, 0, 0 };   // (E and F: none known)

static inline void irqSet(struct GpArm* m, unsigned source, bool on) {
	if (!source) return;
	uint32_t const bit = 1u << (32 - source);
	m->s.irqLines = on ? m->s.irqLines | bit : m->s.irqLines & ~bit;
}

static uint32_t* regAt(struct GpArm* m, uint32_t a);

uint32_t gpArmPortOut(struct GpArm* m, unsigned port) {
	return *regAt(m, 0xC0000004 + port * 32);
}

// The DMA unit's are source 24: a channel done (every one interrupts; the controller masks)
static inline void dmaIrqUpdate(struct GpArm* m) {
	irqSet(m, 24, (*regAt(m, 0xD03001FC) & m->s.dmaIrqOn) != 0);
}

// The DAC's interrupts: channel A's FIFO empty is source 31, B's is 30 (with their enables, bit 14)
static inline void dacIrqUpdate(struct GpArm* m) {
	for (unsigned c = 0; c < 2; c++) {
		uint32_t const ctrl = *regAt(m, 0xC00D0000 + c * 0x20);
		irqSet(m, 31 - c, (ctrl & 0xC000) == 0xC000);
	}
}

// The display's interrupts are source 27
static inline void tvIrqUpdate(struct GpArm* m) {
	irqSet(m, 27, (m->s.tvIrq & m->s.tvIrqOn) != 0);
}

void gpArmPinIrqUpdate(struct GpArm* m) {
	uint32_t const c = *regAt(m, 0xD0100020);
	irqSet(m, 6, (c & c >> 6 & 3) != 0);
}

// The sound unit's: its beat counter is FIQ source 2, its channels' FIQs source 4
static void fiqUpdate(struct GpArm* m) {
	m->s.fiqLines = (gpArmSoundBeat(m) ? 1u << 2 : 0) | (gpArmSoundFiq(m) ? 1u : 0);
}

static inline bool fiqLine(struct GpArm* m) {
	return !m->s.irqOff && (m->s.fiqLines & ~m->s.fiqMask & 0xF);
}

static inline bool irqLine(struct GpArm* m) {
	return !m->s.irqOff && (m->s.irqLines & ~m->s.irqMask);
}

// The real-time clock at C0040000, interrupt source 1: control (+0x50) bit 15 runs it, bit 8 its scheduler
// (bits 0-2: 16 to 2048 beats a second), bit 9 its clock; +0x54 the interrupts raised (written 1 to
// clear) and +0x58 those let through: bit 0 the half second, 1 the second, 2 the minute, 3 the hour, 4 the
// day, 8 the scheduler's
static void rtcIrqUpdate(struct GpArm* m) {
	irqSet(m, 1, (m->s.rtcStatus & *regAt(m, 0xC0040058)) != 0);
}

// The time bases A to C at C0030000, interrupt source 2: bit 13 runs one, 14 lets it interrupt, 15 is its
// flag (written 1 to clear); bits 0-1 the rate: A 1 to 4 beats a second (1 to 3), B 8 to 64, C 128 to 1024
static void timeBaseIrqUpdate(struct GpArm* m) {
	bool on = false;
	for (unsigned i = 0; i < 3; i++) on = on || (*regAt(m, 0xC0030000 + 4 * i) & 0xC000) == 0xC000;
	irqSet(m, 2, on);
}

static void timeBaseBeat(struct GpArm* m) {
	static const uint16_t every[3] = { 4096, 256, 16 };   // beats of the 2048 Hz clock at rate 0
	bool raised = false;
	for (unsigned i = 0; i < 3; i++) {
		uint32_t* const r = regAt(m, 0xC0030000 + 4 * i);
		if (!(*r & 0x2000) || (m->s.rtcBeats & ((every[i] >> (*r & 3)) - 1u))) continue;
		*r |= 0x8000;
		raised = true;
	}
	if (raised) timeBaseIrqUpdate(m);
}

// The clock on its own supply, a second further. Its registers are reached one at a time through C0090000 on
static void daySecond(struct GpArm* m) {
	uint8_t* const r = m->s.dayReg;
	r[9] |= 2;
	if (++r[0] < 60) return;
	r[0] = 0;
	r[9] |= 4;
	if (++r[1] < 60) return;
	r[1] = 0;
	r[9] |= 8;
	if (++r[2] < 24) return;
	r[2] = 0;
	if (!++r[3]) r[4] = (uint8_t) ((r[4] + 1) & 15);
}

static void rtcBeat(struct GpArm* m) {
	m->s.cm.clock += 16;
	if (!(++m->s.dayPart & 2047)) daySecond(m);
	if (m->oldNand && !(++m->s.clockPart & 2047)) ds1337Second(m->s.clock.data);
	if (m->clockChip) {   // nothing drives the clock inside
		if (!(++m->s.clockPart & 2047)) pcf8563Second(m->s.clock.data);
		return;
	}
	uint32_t const beats = ++m->s.rtcBeats;
	timeBaseBeat(m);
	uint32_t const ctrl = *regAt(m, 0xC0040050);
	if (!(ctrl & 0x8000)) return;
	if ((ctrl & 0x100) && !(beats & ((128u >> (ctrl & 7)) - 1))) m->s.rtcStatus |= 0x100;
	if ((ctrl & 0x200) && !(beats & 1023)) {
		m->s.rtcStatus |= 1;
		if (!(beats & 2047)) {
			static const uint8_t ends[3] = { 60, 60, 24 };
			m->s.rtcStatus |= 2;
			for (unsigned i = 0; i < 3; i++) {
				uint32_t* const r = regAt(m, 0xC0040000 + 4 * i);
				if (++*r < ends[i]) break;
				*r = 0;
				m->s.rtcStatus |= 4u << i;
			}
		}
	}
	rtcIrqUpdate(m);
}

// The timers' clock sources: control bits 0-3 pick source A (0 and 1 are the bus clock, 96 MHz, over 2 and
// 256) and 4-6 source B, which counts when A is held on. In Hz.
static uint32_t timerRate(uint32_t c) {
	static uint32_t const a[] = { 96000000 / 2, 96000000 / 256, 32768, 8192, 4096 };
	static uint32_t const b[] = { 2048, 1024, 256 };
	if ((c & 15) < 5) return a[c & 15];
	return (c & 15) == 5 && (c >> 4 & 7) < 3 ? b[c >> 4 & 7] : 0;
}

// Control bit 13 runs a timer, bit 14 lets it interrupt, bit 15 is its flag (written 1 to clear). One counts
// up from its preload and, past 0xFFFF, starts again from there and raises its flag.
static void timersRun(struct GpArm* m, uint32_t cycles) {
	struct GpArmState* const s = &m->s;
	for (unsigned t = 0; t < 6; t++) {
		uint32_t const c = s->timerControl[t];
		if (!(c & 0x2000)) continue;
		uint32_t ticks;
		if ((c & 15) < 2) {
			uint32_t const div = c & 1 ? 256 : 2;
			s->timerPart[t] += cycles;
			ticks = s->timerPart[t] / div;
			s->timerPart[t] %= div;
		} else {
			s->timerPart[t] += cycles * timerRate(c);   // (at most 32 cycles at 32768 Hz)
			ticks = s->timerPart[t] / 96000000;
			s->timerPart[t] %= 96000000;
		}
		while (ticks) {
			uint32_t const room = 0x10000 - s->timerCount[t];
			if (ticks < room) {
				s->timerCount[t] += ticks;
				break;
			}
			ticks -= room;
			s->timerCount[t] = s->timerPreload[t];
			s->timerControl[t] |= 0x8000;
			s->timerOverflows[t]++;
		}
		irqSet(m, timerIrq[t], (s->timerControl[t] & 0xC000) == 0xC000);
	}
}

// The register a peripheral address keeps its last write in
static uint32_t* regAt(struct GpArm* m, uint32_t a) {
	a &= ~3u;
	uint32_t const key = a | 1;   // never 0, so a free slot is 0
	unsigned i = (a * 2654435761u) >> 20;
	for (unsigned n = 0; n < 4096; n++, i = (i + 1) & 4095) {
		if (m->s.regAddr[i] == key) return &m->s.regValue[i];
		if (m->s.regAddr[i] == 0) {
			m->s.regAddr[i] = key;
			return &m->s.regValue[i];
		}
	}
	static uint32_t spare;
	return &spare;
}

uint32_t* gpArmReg(struct GpArm* m, uint32_t a) {
	return regAt(m, a);
}

void gpArmIrq(struct GpArm* m, unsigned source, bool on) {
	irqSet(m, source, on);
}

// Erases the flash from a, n bytes on, with the write latch set (it then drops)
static void spiErase(struct GpArm* m, uint32_t a, uint32_t n) {
	if (!m->s.spiWel || !m->spi) return;
	a &= ~(n - 1);
	if (a < m->spiSize) memset(m->spi + a, 0xFF, a + n <= m->spiSize ? n : m->spiSize - a);
	m->s.spiWel = false;
}

// The motion sensor on the second SPI port: a register's number in bits 1 to 6 with bit 7 for a write, then its data.
// 6 to 8 are the pull along each axis, 64 to a g, and 0x16 the mode. It lies flat until the stick tilts it
static uint8_t tiltByte(struct GpArm* m, uint8_t out) {
	struct GpArmState* const s = &m->s;
	s->tiltData = !s->tiltData;
	if (s->tiltData) {
		s->tiltCmd = out;
		return 0xFF;
	}
	unsigned const r = s->tiltCmd >> 1 & 31;
	if (s->tiltCmd & 0x80) {
		s->tiltReg[r] = out;
		return 0xFF;
	}
	if (r < 6 || r > 8) return s->tiltReg[r];
	// A real one is never quite still: the last bit flickers. Programs take one that never changes for dead.
	// The pattern's place is kept in register 6, whose own value is never read
	uint8_t* const noise = &s->tiltReg[6];
	*noise = *noise ? (uint8_t) (*noise >> 1 ^ (*noise & 1 ? 0xB8 : 0)) : 0x5A;
	return (uint8_t) ((r == 8 ? 64 : m->tilt[r - 6] / 512) - (*noise & 1));
}

// The SPI flash: a byte out, a byte back. Commands: 03 read, 0B fast read (a dummy byte after the
// address), 9F its ID, 05 its status (never busy, bit 1 the write latch), AB and 90 its ID the old ways,
// 06 and 04 set and clear the write latch, 02 programs a page (bits only cleared, wrapping in its 256
// bytes), 20, 52 and D8 erase 4, 32 and 64 KB, 60 and C7 all of it; others are taken and ignored
static uint8_t spiByte(struct GpArm* m, uint8_t out) {
	struct GpArmState* const s = &m->s;
	uint32_t const n = s->spiCount++;
	if (n == 0) {
		s->spiCmd = out;
		s->spiAddr = 0;
		if (m->debug) fprintf(stderr, "gp: spi command %02x\n", out);
		switch (out) {
		case 0x06: s->spiWel = true; break;
		case 0x04: s->spiWel = false; break;
		case 0x60: case 0xC7: spiErase(m, 0, m->spiSize); break;
		default: break;
		}
		return 0xFF;
	}
	if (m->debug && n == 5) fprintf(stderr, "gp: spi %02x at %06x\n", s->spiCmd, s->spiAddr);
	switch (s->spiCmd) {
	case 0x02:
		if (n <= 3) {
			s->spiAddr = s->spiAddr << 8 | out;
			return 0xFF;
		}
		if (s->spiWel && m->spi) {
			uint32_t const at = ((s->spiAddr & ~0xFFu) | ((s->spiAddr + n - 4) & 0xFF)) & (m->spiSize - 1);
			m->spi[at] &= out;
		}
		return 0xFF;
	case 0x20: case 0x52: case 0xD8:
		if (n <= 3) s->spiAddr = s->spiAddr << 8 | out;
		if (n == 3) spiErase(m, s->spiAddr, s->spiCmd == 0x20 ? 0x1000 : s->spiCmd == 0x52 ? 0x8000 : 0x10000);
		return 0xFF;
	case 0x03: case 0x0B:
		if (n <= 3) {
			s->spiAddr = s->spiAddr << 8 | out;
			return 0xFF;
		}
		if (s->spiCmd == 0x0B && n == 4) return 0xFF;
		{
			uint32_t const at = s->spiAddr++ & (m->spiSize - 1);
			return m->spi && at < m->spiSize ? m->spi[at] : 0xFF;
		}
	case 0x9F: {
		static const uint8_t id[3] = { 0xC2, 0x20, 0x17 };
		return n <= 3 ? id[n - 1] : 0xFF;
	}
	case 0x05: return s->spiWel ? 2 : 0;
	case 0xAB: case 0x90: return n >= 4 ? (n & 1 ? 0xC2 : 0x16) : 0xFF;
	default: return 0xFF;
	}
}

static uint32_t busRead(struct GpArm* m, uint32_t a, int size);
static uint32_t cmSystemRead(struct GpArm* m, uint32_t a, int size);
static void cmLine(struct GpArm* m, unsigned irq, bool on);
static uint8_t cmClockGet(struct GpArm* m, unsigned at);
static uint8_t cmRadio(struct GpArm* m, uint8_t v);
static bool cmRadioReady(const struct GpArm* m);
static void cmClockPut(struct GpArm* m, unsigned at, uint8_t v);
static void cmSystemWrite(struct GpArm* m, uint32_t a, uint32_t v, int size);
static void busWrite(struct GpArm* m, uint32_t a, uint32_t v, int size);

static inline bool dacPort(uint32_t a) {
	return a == 0xC00D0004 || a == 0xC00D0024;
}

// A channel's buffer done: its flag and interrupt, and a double-buffered one on to the buffer it was
// given while it ran, or else stopped
static void dmaDone(struct GpArm* m, unsigned ch) {
	uint32_t const bit = 1u << ch;
	m->s.dmaIrqOn |= bit;
	*regAt(m, 0xD03001FC) |= bit;
	if (m->s.dmaNext & bit) {
		m->s.dmaNext &= ~bit;
		m->s.dmaSrc[ch] = m->s.dmaNextSrc[ch];
		m->s.dmaLeft[ch] = m->s.dmaNextCount[ch];
	} else {
		m->s.dmaBusy &= ~bit;
		*regAt(m, 0xD0300000 + ch * 0x40) &= ~3u;
	}
	dmaIrqUpdate(m);
}

// The DAC's FIFO topped up from the channel feeding it, as far as it has room
static void dacFeed(struct GpArm* m, unsigned c) {
	uint32_t const port = 0xC00D0004 + c * 0x20;
	for (unsigned ch = 0; ch < 8 && m->s.dacFill[c] < 16; ch++) {
		if (!(m->s.dmaBusy & (1u << ch)) || m->s.dmaDst[ch] != port) continue;
		while (m->s.dacFill[c] < 16 && (m->s.dmaBusy & (1u << ch))) {
			if (!m->s.dmaLeft[ch]) {
				dmaDone(m, ch);
				continue;
			}
			m->s.dacFifo[c][m->s.dacFill[c]++] = (int16_t) busRead(m, m->s.dmaSrc[ch], 2);
			m->s.dmaSrc[ch] += 2;
			if (!--m->s.dmaLeft[ch]) dmaDone(m, ch);
		}
	}
}

// The DMA unit at D0300000: channels 0x40 apart (+0 control: bit 0 starts, 2 paced by a device, 4 and
// 5 count down, 6 and 7 hold the address, 12-13 the size (8, 16 or 32 bits), 15 double-buffered;
// +4 source; +8 destination; +C count), done bits in +1FC (bit n for channel n, written 1 to clear).
// The SPI port's transmit data is at C0080008 and its receive data at C0080010: a channel that feeds
// the one and a channel that drains the other run together, a byte at a time, as the port shifts.
// A channel feeding the DAC runs as the DAC takes its samples; others are done at once.
// Where n bytes are when all of them are in the SDRAM in one piece, else NULL
static uint8_t* sdramPiece(struct GpArm* m, uint32_t a, uint64_t n) {
	uint32_t const at = a & (GPARM_SDRAM - 1);
	return GPARM_IN_SDRAM(a) && n && at + n <= GPARM_SDRAM ? m->sdram + at : NULL;
}

static void dmaStart(struct GpArm* m, unsigned ch) {
	uint32_t* const st = regAt(m, 0xD03001FC);
	uint32_t* const c = regAt(m, 0xD0300000 + ch * 0x40);
	uint32_t const ctrl = *c;
	uint32_t src = *regAt(m, 0xD0300004 + ch * 0x40), dst = *regAt(m, 0xD0300008 + ch * 0x40);
	uint32_t const count = *regAt(m, 0xD030000C + ch * 0x40);
	if (m->cortex && (dst & ~0x20u) == 0xC00E0004) dst -= 0x10000;   // the DAC
	if (m->debug) fprintf(stderr, "gp: dma%u %08x -> %08x x%u ctrl %08x\n", ch, src, dst, count, ctrl);
	if (dst == 0xC0080008) {   // feeding the SPI port: the channel draining it runs alongside
		int rx = -1;
		for (unsigned k = 0; k < 8; k++) {
			if (k != ch && (*regAt(m, 0xD0300000 + k * 0x40) & 1) && *regAt(m, 0xD0300004 + k * 0x40) == 0xC0080010) rx = (int) k;
		}
		uint32_t const rdst = rx >= 0 ? *regAt(m, 0xD0300008 + (unsigned) rx * 0x40) : 0;
		uint32_t const rcount = rx >= 0 ? *regAt(m, 0xD030000C + (unsigned) rx * 0x40) : 0;
		uint32_t const n = count > rcount ? count : rcount;
		for (uint32_t i = 0; i < n; i++) {
			uint8_t const in = spiByte(m, i < count ? (uint8_t) busRead(m, src + i, 1) : 0xFF);
			if (i < rcount) busWrite(m, rdst + i, in, 1);
		}
		if (rx >= 0) {
			uint32_t* const rc = regAt(m, 0xD0300000 + (unsigned) rx * 0x40);
			m->s.dmaIrqOn |= 1u << rx;
			*rc &= ~1u;
			*st |= 1u << rx;
		}
	} else if (src == 0xC0080010) {
		return;   // waits for the channel that feeds the port
	} else if (dacPort(dst)) {
		m->s.dmaSrc[ch] = src;
		m->s.dmaDst[ch] = dst;
		m->s.dmaLeft[ch] = count;
		m->s.dmaBusy |= 1u << ch;
		m->s.dmaNext &= ~(1u << ch);
		*c |= 2;
		dacFeed(m, (dst >> 5) & 1);
		return;
	} else if (*regAt(m, 0xD0300010 + ch * 0x40) && (ctrl >> 12 & 3) == 1) {
		// A sprite copy: count halfwords, rows of the sprite size (+0x10) at one end and rows of the
		// line length (+1F0) at the other, the frame buffer's end the destination unless misc (+0x18)
		// bit 13 makes it the source; with misc bit 12 the transparent pattern (+0x14) is skipped
		uint32_t const w = *regAt(m, 0xD0300010 + ch * 0x40), line = *regAt(m, 0xD03001F0);
		uint32_t const misc = *regAt(m, 0xD0300018 + ch * 0x40), clear = *regAt(m, 0xD0300014 + ch * 0x40) & 0xFFFF;
		bool const toSprite = misc & 0x2000, skip = misc & 0x1000;
		for (uint32_t i = 0; i < count; i++) {
			uint32_t const row = i / w, col = i % w;
			uint32_t const s = toSprite ? src + 2 * (row * line + col) : src + 2 * i;
			uint32_t const d = toSprite ? dst + 2 * i : dst + 2 * (row * line + col);
			uint32_t const v = busRead(m, s, 2);
			if (!skip || v != clear) busWrite(m, d, v, 2);
		}
	} else {
		unsigned const size = 1u << ((ctrl >> 12 & 3) < 3 ? (ctrl >> 12 & 3) : 2);
		int const srcStep = (ctrl & 0x80) ? 0 : (ctrl & 0x20) ? -(int) size : (int) size;
		int const dstStep = (ctrl & 0x40) ? 0 : (ctrl & 0x10) ? -(int) size : (int) size;
		uint64_t const bytes = (uint64_t) count * size;
		bool const onward = srcStep > 0 && dstStep > 0 && !((src | dst) & (size - 1));
		uint8_t const* const from = onward ? sdramPiece(m, src, bytes) : NULL;
		uint8_t* const to = onward ? sdramPiece(m, dst, bytes) : NULL;
		bool const whole = from && to && (from + bytes <= to || to + bytes <= from);
		if (whole) {
			memcpy(to, from, bytes);
			gpArmWrote(m, dst, (uint32_t) bytes);
		}
		for (uint32_t i = 0; i < count && !whole; i++) {
			busWrite(m, dst, busRead(m, src, (int) size), (int) size);
			src += (uint32_t) srcStep;
			dst += (uint32_t) dstStep;
		}
	}
	m->s.dmaIrqOn |= 1u << ch;
	*c &= ~1u;
	*st |= 1u << ch;
	dmaIrqUpdate(m);
}

// The DAC's clock: a sample from each channel's FIFO for every two of timer E's overflows
static void dacRun(struct GpArm* m) {
	struct GpArmState* const s = &m->s;
	while (s->timerOverflows[4] - s->dacTicks >= 2) {
		s->dacTicks += 2;
		uint32_t const ctrlA = *regAt(m, 0xC00D0000);
		for (unsigned c = 0; c < 2; c++) {
			uint32_t* const ctrl = regAt(m, 0xC00D0000 + c * 0x20);
			if (!(*ctrl & 0x2000)) continue;
			if (s->dacFill[c]) {
				bool const sign = (c == 1 && (*ctrl & 0x800)) ? (ctrlA & 0x800) : c == 0 ? (ctrlA & 0x800) : true;
				int16_t const v = s->dacFifo[c][0];
				s->dacOut[c] = sign ? v : (int16_t) (v ^ 0x8000);
				memmove(s->dacFifo[c], s->dacFifo[c] + 1, --s->dacFill[c] * sizeof s->dacFifo[c][0]);
			}
			dacFeed(m, c);
			if (m->cortex && !c) {   // both sides' samples in turn through the one FIFO, or one for both
				if (*regAt(m, 0xC00D0020) & 0x400) {
					s->dacOut[1] = s->dacOut[0];
				} else if (s->dacFill[0]) {
					int16_t const v = s->dacFifo[0][0];
					s->dacOut[1] = (ctrlA & 0x800) ? v : (int16_t) (v ^ 0x8000);
					memmove(s->dacFifo[0], s->dacFifo[0] + 1, --s->dacFill[0] * sizeof s->dacFifo[0][0]);
					dacFeed(m, 0);
				}
			}
			if (!s->dacFill[c]) *ctrl |= 0x8000;   // empty
		}
		dacIrqUpdate(m);
	}
}

// The picture unit's DMA: n+1 words from SDRAM into its own RAM (palettes, sprites), done at once
static void ppuDma(struct GpArm* m, uint32_t n) {
	uint32_t const src = m->s.ppu[0x1C0 / 4], dst = m->s.ppu[0x1C4 / 4] & 0x7FFC;
	if (m->debug) fprintf(stderr, "gp: ppu dma %08x -> %04x x%u\n", src, dst, n + 1);
	for (uint32_t i = 0; i <= (n & 0xFFF) && dst + 4 * i < 0x8000; i++) m->s.ppu[dst / 4 + i] = busRead(m, src + 4 * i, 4);
	m->s.tvIrq |= 4;
	tvIrqUpdate(m);
}

static uint32_t ppuRead(struct GpArm* m, uint32_t a) {
	uint32_t const off = a & 0x7FFC;
	switch (off) {
	case 0x18C: return m->s.tvIrq;
	case 0x188: return m->s.tvIrqOn;
	case 0x0E0: return m->s.line;
	case 0x1F0: return (m->s.ppu[off / 4] & ~0xA001u) | 0xA000 | (m->s.ppuBusy ? 1 : 0);   // TV and panel updated
	case 0x320: case 0x324: case 0x328: case 0x32C: case 0x330:
		return gpArmSpriteWords(m, (off - 0x320) / 4);
	default: return m->s.ppu[off / 4];
	}
}

static void ppuWrite(struct GpArm* m, uint32_t a, uint32_t v, int size) {
	uint32_t const off = a & 0x7FFC;
	uint32_t* const r = &m->s.ppu[off / 4];
	if (size < 4) {
		unsigned const shift = (a & 3) * 8;
		uint32_t const mask = (size == 2 ? 0xFFFFu : 0xFFu) << shift;
		v = (*r & ~mask) | (v << shift & mask);
	}
	// The later chip's palette memory is twice its window here, palette control bit 2 picking the half. What takes its
	// colours from the second half isn't known: nothing has been seen to fill it
	if (m->cortex && (off & 0x7000) == 0x1000 && (m->s.ppu[0xE8 / 4] & 4)) {
		if (m->debug && v) fprintf(stderr, "gp: second palette half %04x = %08x\n", off, v);
		return;
	}
	switch (off) {
	case 0x188: m->s.tvIrqOn = v; tvIrqUpdate(m); break;
	case 0x18C: m->s.tvIrq &= ~v; tvIrqUpdate(m); break;
	case 0x140: *r = v; gpArmPanelControl(m, v); break;
	case 0x1E0:   // the TV's frame, and the panel's unless the two are kept apart (MISC bit 1)
		*r = v;
		if (!(m->s.ppu[0x1F8 / 4] & 2)) m->s.ppu[0x33C / 4] = v;
		break;
	case 0x1C8: *r = v; ppuDma(m, v); *r = 0; break;   // (done at once: the count back at 0)
	case 0x1F0:
		*r = (*r & 0x4000) | (v & ~0x4000u);   // (bit 14: the field last drawn)
		if (v & 1) {   // a frame drawn into the buffer at FBO
			gpArmPpuDraw(m);
			m->s.ppuBusy = 100000;
		}
		break;
	default: *r = v; break;
	}
}

// The NAND chip's ID, from the dump's size: 1, 2 or 4 Gbit with 2048-byte pages, or 4 Gbit with 4096-byte ones
static uint8_t nandId(const struct GpArm* m, unsigned i) {
	static const uint8_t small[6] = { 0x98, 0xF1, 0x80, 0x15, 0x72, 0x16 }, big[6] = { 0x01, 0xDA, 0x90, 0x95, 0x44, 0x00 };
	static const uint8_t huge[6] = { 0xEC, 0xDC, 0x10, 0x95, 0x54, 0x00 }, wide[6] = { 0x98, 0xDC, 0x90, 0x26, 0x76, 0x16 };
	static const uint8_t twoLevel[6] = { 0xEC, 0xD5, 0x14, 0xB6, 0x74, 0x00 };   // 16 Gbit, two bits a cell
	uint64_t const pages = m->nandSize / (m->nandPage + m->nandSpare);
	uint8_t const* const id = m->nandPage == 4096 ? (m->nandSpare == 128 ? twoLevel : wide) : pages <= 65536 ? small : pages <= 131072 ? big : huge;
	return i < 6 ? id[i] : 0;
}

// A page of the chip as it stands: from the dump, or from the pool if its block was written; NULL if erased
static uint8_t* nandPageAt(struct GpArm* m, uint32_t row) {
	uint32_t const stride = m->nandPage + m->nandSpare, block = row / 64;
	if (!m->nand || block >= GPARM_NAND_BLOCKS || ((size_t) row + 1) * stride > m->nandSize) return NULL;
	uint8_t const slot = m->s.nandSlot[block];
	if (slot == 0xFF) return NULL;
	if (slot) return m->nandPool + ((slot - 1u) * 64 + row % 64) * stride;
	return (uint8_t*) m->nand + (size_t) row * stride;
}

// The same as the program should see it, the dump's flipped bits put right
static uint8_t const* nandPageRead(struct GpArm* m, uint32_t row) {
	uint8_t const* const page = nandPageAt(m, row);
	if (!page || !m->ecc || m->s.nandSlot[row / 64]) return page;
	if (m->eccRow != row) {
		memcpy(m->eccPage, page, m->nandPage + m->nandSpare);
		unsigned const n = nandEccCorrect(m->ecc, m->eccPage);
		if (n && m->debug) fprintf(stderr, "gp: nand page %u: %u bits put right\n", row, n);
		m->eccRow = row;
	}
	return m->eccPage;
}

// The flash as the unit's save: the SPI flash, the pool, then a mark and each block's place in it
static char const nandMark[16] = "arqPLUG flash 1";

static void nandPlace(struct GpArm* m, uint32_t block, uint8_t slot) {
	uint8_t* const map = m->nandPool + m->nandPoolSize;
	m->s.nandSlot[block] = slot;
	memcpy(map, nandMark, sizeof nandMark);
	map[sizeof nandMark + block] = slot;
}

static void nandRecall(struct GpArm* m) {
	m->flashRecalled = true;
	if (!m->nandPool || memcmp(m->nandPool + m->nandPoolSize, nandMark, sizeof nandMark)) return;
	bool used[GPARM_NAND_POOL] = { false };
	memcpy(m->s.nandSlot, m->nandPool + m->nandPoolSize + sizeof nandMark, GPARM_NAND_BLOCKS);
	for (unsigned i = 0; i < GPARM_NAND_BLOCKS; i++) {
		uint8_t const slot = m->s.nandSlot[i];
		if (!slot || slot == 0xFF) continue;
		if (slot > GPARM_NAND_POOL || used[slot - 1]) m->s.nandSlot[i] = 0xFF;
		else used[slot - 1] = true;
	}
}

// A place in the pool no block has, from 1; 0 if there's none
static uint8_t nandFree(const struct GpArm* m) {
	bool used[256] = { false };
	for (unsigned i = 0; i < GPARM_NAND_BLOCKS; i++) used[m->s.nandSlot[i]] = true;
	for (unsigned i = 1; i <= GPARM_NAND_POOL; i++) if (!used[i]) return (uint8_t) i;
	return 0;
}

static void nandEraseHalf(struct GpArm* m, uint32_t row) {
	uint32_t const block = row / 64;
	m->s.nandFailed = false;
	if (m->nandPool && block < GPARM_NAND_BLOCKS) nandPlace(m, block, 0xFF);
}

// A block is 64 pages, or 128 on the chip with two bits a cell
static void nandErase(struct GpArm* m, uint32_t row) {
	bool const twice = m->nandPage == 4096 && m->nandSpare == 128;
	if (twice) nandEraseHalf(m, row | 64);
	nandEraseHalf(m, twice ? row & ~64u : row);
}

// The page buffer into the chip: bits only go from 1 to 0
static void nandProgram(struct GpArm* m, uint32_t row) {
	uint32_t const stride = m->nandPage + m->nandSpare, block = row / 64;
	m->s.nandFailed = true;
	if (!m->nand || block >= GPARM_NAND_BLOCKS || ((size_t) row + 1) * stride > m->nandSize) return;
	uint8_t slot = m->s.nandSlot[block];
	if (!slot || slot == 0xFF) {
		uint8_t const place = nandFree(m);
		if (!place) {
			if (m->debug) fprintf(stderr, "gp: nand pool full, block %u not written\n", block);
			return;
		}
		uint8_t* const to = m->nandPool + (place - 1u) * 64 * stride;
		if (slot) memset(to, 0xFF, 64 * stride);
		else memcpy(to, m->nand + (size_t) block * 64 * stride, 64 * stride);
		slot = place;
		nandPlace(m, block, place);
	}
	uint8_t* const page = m->nandPool + ((slot - 1u) * 64 + row % 64) * stride;
	for (uint32_t i = 0; i < stride; i++) page[i] &= m->s.nandBuffer[i];
	m->s.nandFailed = false;
}

static void nandPut(struct GpArm* m, uint8_t v) {
	if (m->s.nandCol < GPARM_NAND_STRIDE) m->s.nandBuffer[m->s.nandCol] = v;
	m->s.nandCol++;
}

static uint8_t nandByte(struct GpArm* m) {
	switch (m->s.nandMode) {
	case 1: return nandId(m, m->s.nandCol++);
	case 2: {
		uint8_t const* const page = nandPageRead(m, m->s.nandRow);
		uint32_t const col = m->s.nandCol++;
		return page && col < m->nandPage + m->nandSpare ? page[col] : 0xFF;
	}
	case 3: return m->s.nandFailed ? 0xE1 : 0xE0;   // ready, not write protected
	default: return 0xFF;
	}
}

static void nandCommand(struct GpArm* m, uint8_t c) {
	uint32_t const lo = *regAt(m, 0xD0900148), hi = *regAt(m, 0xD090014C);
	switch (c) {
	case 0xFF: m->s.nandMode = 0; break;
	case 0x90: m->s.nandMode = 1; m->s.nandCol = 0; break;
	case 0x70: m->s.nandMode = 3; break;
	case 0x30:   // a page read: the column in the low register, the page in the high one
		m->s.nandCol = lo & 0xFFFF;
		m->s.nandRow = hi;
		m->s.nandMode = 2;
		break;
	case 0x80:   // a page program: the same address, then the bytes
		m->s.nandCol = lo & 0xFFFF;
		m->s.nandRow = hi;
		m->s.nandMode = 4;
		memset(m->s.nandBuffer, 0xFF, sizeof m->s.nandBuffer);
		break;
	case 0x85: m->s.nandCol = lo & 0xFFFF; m->s.nandMode = 4; break;   // random data in
	case 0x35: {   // a page read into the buffer, for a copy
		uint8_t const* const page = nandPageRead(m, hi);
		memset(m->s.nandBuffer, 0xFF, sizeof m->s.nandBuffer);
		if (page) memcpy(m->s.nandBuffer, page, m->nandPage + m->nandSpare);
		m->s.nandCol = lo & 0xFFFF;
		m->s.nandRow = hi;
		m->s.nandMode = 2;
		break;
	}
	case 0x10:
		if (m->s.nandCmd == 0x85) m->s.nandRow = hi;
		nandProgram(m, m->s.nandRow);
		break;
	case 0xD0:   // an erase: the page in the low register
		if (m->s.nandCmd == 0x60) nandErase(m, (lo & 0xFFFF) | hi << 16);
		break;
	case 0xE0: m->s.nandCol = lo & 0xFFFF; m->s.nandMode = 2; break;   // random data out
	default: break;
	}
	m->s.nandCmd = c;
}

// The key encoder's code for the buttons held: 0 for none, then its eight keys, the pairs that aren't in the same
// row of the table below, and the threes and fours with a direction each way. Of what it has no code for, the most it has
static unsigned keyCode(uint16_t held) {
	static uint16_t const keys[8] = { PLUG_UP, PLUG_DOWN, PLUG_LEFT, PLUG_RIGHT, PLUG_B, PLUG_R, PLUG_A, PLUG_L };
	unsigned code = 0, found = 0;
#define KEY_CODE(mask) do { unsigned const k = (mask); code++; if ((held & k) == k) found = code; } while (0)
	for (unsigned i = 0; i < 8; i++) KEY_CODE(keys[i]);
	for (unsigned i = 0; i < 8; i++)
		for (unsigned j = (i | 1) + 1; j < 8; j++) KEY_CODE(keys[i] | keys[j]);
	for (unsigned i = 0; i < 16; i++) KEY_CODE(keys[i >> 3] | keys[2 + (i >> 2 & 1)] | keys[4 + (i & 3)]);
	for (unsigned i = 0; i < 4; i++) KEY_CODE(keys[i >> 1] | keys[2] | keys[4] | keys[6 + (i & 1)]);
#undef KEY_CODE
	return found;
}

// The maths unit's divider: 0xF60040A0 by 0xF60040A4, the quotient at 0xF60040AC and what is left at 0xF60040B0. The
// format at 0xF60040A8 is 4 for a signed quotient with 16 fraction bits, and 6 or 7 for whole numbers, signed or
// not. Nothing says what dividing by 0 gives; the largest number lets the programs' clamps work
static uint32_t divided(struct GpArm* m, bool rest) {
	uint32_t const a = *regAt(m, 0xF60040A0), b = *regAt(m, 0xF60040A4), format = *regAt(m, 0xF60040A8);
	bool const whole = format & 2, plain = format & 1;
	int64_t const n = (plain ? (int64_t) a : (int32_t) a) * (whole ? 1 : 65536), d = plain ? (int64_t) b : (int32_t) b;
	if (!d) return rest ? a : n < 0 ? 0x80000000u : 0x7FFFFFFFu;
	return (uint32_t) (rest ? n % d : n / d);
}

// Whether the debug log takes this access: with GPARM_FEW=n only the first n from a place to an address
static bool logged(const struct GpArm* m, uint32_t a) {
	static uint8_t seen[1 << 16];
	static int few = -1;
	if (!m->debug) return false;
	if (few < 0) few = getenv("GPARM_FEW") ? atoi(getenv("GPARM_FEW")) : 0;
	uint8_t* const at = &seen[(a * 2654435761u ^ m->s.cpu.r[15] * 40503u) >> 8 & 0xFFFF];
	return !few || (*at < few && ++*at);
}

static uint32_t ioRead(struct GpArm* m, uint32_t a, int size) {
	if (m->cortex && a >> 28 == 0xE) return cmSystemRead(m, a, size);
	if (m->cortex && (a & 0xFFFFFFC0) == 0xC00E0000) a -= 0x10000;   // its DAC's place
	else if (m->cortex && (a & 0xFFFFFFC0) == 0xC00D0000) a += 0x10000;
	if (a == 0xF60040AC || a == 0xF60040B0) return divided(m, a == 0xF60040B0);
	if ((a & 0xFFFFE000) == 0xD0400000) return gpArmSoundGet(m, a & 0x1FFF);
	if ((a & 0xFFFF8000) == 0xD0500000) {
		uint32_t const v = ppuRead(m, a) >> ((a & 3) * 8);
		if (logged(m, a) && (a & 0x7FFF) < 0x1000) fprintf(stderr, "gp: io read%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
		return v;
	}
	uint32_t v = *regAt(m, a);
	if (a >= 0xC0020000 && a < 0xC00200C0) {
		unsigned const t = (a >> 5) & 7;
		switch (a & 0x1F) {
		case 0x00: v = m->s.timerControl[t]; break;
		case 0x08: v = m->s.timerPreload[t]; break;
		case 0x10: v = m->s.timerCount[t]; break;
		default: break;
		}
	}
	if (a >= 0xC0000000 && a < 0xC0000100 && (a & 0x1F) == 0) {
		// A port's pins: outputs read back what they drive, inputs with nothing on them their pull,
		// which the data register chooses (as on the SPG2xx)
		v = *regAt(m, a + 4);
		if (a == 0xC0000040 && !m->s.sensor.out) v &= ~0x40u;   // the motion sensor holding its data line low
		else if (a == 0xC0000040 && m->s.sensor.phase != SENSOR_IDLE && !(*regAt(m, 0xC0000048) & 0x40)) v |= 0x40;
		if (a == 0xC0000040 && m->nand && (!m->s.eeprom.out || !m->s.clock.out || (!m->s.camera.out && !m->cameraBeside))) v &= ~m->busData;   // the settings chip, clock chip or camera holding the data line low
		else if (a == 0xC0000040 && m->nand && (m->s.eeprom.phase || m->s.clock.phase || (m->s.camera.phase && !m->cameraBeside)) && !(*regAt(m, 0xC0000048) & m->busData)) v |= m->busData;
		if (m->cortex && a == 0xC0000020) {   // port B: a TV is plugged in, and its data line
			v |= 0x100;
			if (!(*regAt(m, 0xC0000028) & 0x20)) v = m->s.cm.tv.out ? v | 0x20 : v & ~0x20u;
		}
		if (m->cortex && a == 0xC0000060) {   // a packet has come
			uint32_t const pin = m->nandPage == 4096 ? 0x200 : 0x4000;
			v = cmRadioReady(m) ? v | pin : v & ~pin;
		}
		if (m->oldNand && a == 0xC0000060 && !(*regAt(m, 0xC0000068) & 0x8000)) {   // its clock chip on pins 14 and 15
			if (!m->s.clock.out) v &= ~0x8000u;
			else if (m->s.clock.phase) v |= 0x8000;
		}
		if (m->oldNand && m->pen && a == 0xC00000A0) v = (m->buttons & PLUG_A) ? v & ~0x20u : v | 0x20;   // low while the panel's touched
		if (m->oldNand && a == 0xC00000C0) v |= 2;   // the motion sensor always has a reading ready
		if (m->cameraBeside && a == 0xC00000C0 && !(*regAt(m, 0xC00000C8) & 0x8000)) {
			if (!m->s.camera.out) v &= ~0x8000u;
			else if (m->s.camera.phase) v |= 0x8000;
		}
		if (m->nand && (m->s.powerKey || ((m->buttons & PLUG_START) && !(m->pins && m->pins->pin[10])))) {   // the power key, low when held, on some boards:
			if (a == 0xC0000040) v &= ~0x400u;   // on port C
			if (a == 0xC00000A0) v &= ~4u;       // on port F
		}
		if (a == 0xC00000A0 && m->pen && m->pen->sensed) {   // port F: the home key on pin 5, low when held, and the pen on pin 6, high when down
			uint32_t const in = ~*regAt(m, 0xC00000A8);
			v = (v & ~(in & 0x40)) | (in & 0x20);
			if (m->buttons & PLUG_B) v &= ~(in & 0x20);
			if (m->buttons & PLUG_A) v |= in & 0x40;
		}
		if (m->lockChip && (a == 0xC0000040 || a == 0xC00000A0) && !(*regAt(m, 0xC0000048) & 0xE)) {
			// The lock chip's answers, three bits on port C from pin 1 and three on port F from pin 6. The program
			// keeps the second, to its random question, but does nothing with it. After them it's the key encoder
			static uint8_t const answers[] = { 21, 0, 42, 50, 1 };
			unsigned const asked = m->s.lockStep;
			unsigned const n = asked && asked <= 5 ? answers[asked - 1] : keyCode(m->buttons);
			v = a == 0xC0000040 ? (v & ~0xEu) | (n & 7) << 1 : (v & ~0x1C0u) | n >> 3 << 6;
		}
		if (m->pins && a <= 0xC00000E0) {
			uint32_t const in = ~*regAt(m, a + 8);
			for (unsigned i = 0; i < 12; i++) {
				unsigned const pin = m->pins->pin[i] - 1u;
				if (!m->pins->pin[i] || pin / 16 != (a >> 5 & 7) || !(m->buttons >> i & 1)) continue;
				uint32_t const bit = in & 1u << (pin & 15);
				unsigned const across = m->pins->across[i] - 1u;
				if (!m->pins->across[i]) v ^= bit;
				else if (*regAt(m, 0xC0000008 + across / 16 * 32) >> (across & 15) & 1) {   // at the level of the one across, if it's driven
					v = (*regAt(m, 0xC0000004 + across / 16 * 32) >> (across & 15) & 1) ? v | bit : v & ~bit;
				}
			}
			if (m->pins->mouse) v = gpArmMouseRead(m, a >> 5 & 7, v, in);
			if (m->pins->chip == 6) {   // a touch panel in the key grid: G10, G14 and G15 across it, B8 to B11 down it
				static uint8_t const columns[] = { 10, 14, 15 };
				uint32_t const column = 1u << columns[m->cell[0] / 2], row = 0x100u << m->cell[1] / 2;
				if (a == 0xC0000020 && (m->buttons & PLUG_A) && (in & row) && (*regAt(m, 0xC00000C8) & ~*regAt(m, 0xC00000C4) & column)) v &= ~row;
			} else if (m->pins->chip) {
				v = gpArmKeyPinsRead(m, a >> 5 & 7, v, in);
			}
			if (m->pins->chip == 5) v = gpArmTouchRead(m, a >> 5 & 7, v);
		}
		if (a == 0xC0000060 && m->handheld && !(m->pins && m->pins->across[0])) {   // the keys, low when held: three, and on pin 12 the power key (without a key grid)
			v |= 0x1700;
			if (m->buttons & PLUG_A) v &= ~0x100u;
			if (m->buttons & PLUG_B) v &= ~0x200u;
			if (m->buttons & PLUG_X) v &= ~0x400u;
			if ((m->buttons & PLUG_START) || m->s.powerKey) v &= ~0x1000u;
		}
	}
	switch (a) {
	case 0xC0050010: if (m->cortex) v |= 1; break;   // its clock's port: done at once
	case 0xC0050014: if (m->cortex) v = cmClockGet(m, *regAt(m, 0xC0050004) & 0xFF); break;
	case 0xD0900000: v &= ~1u; break;   // NAND DMA: done at once
	case 0xD0900140: v |= 0x8000; break;   // the NAND chip ready
	case 0xD0900150: v = nandByte(m); break;
	case 0xD0900160: v = 0; break;   // BCH: no errors (the dumps are clean)
	case 0xD07012D8: v = gpArmJpegSize(m, false); break;
	case 0xD07012E0: v = gpArmJpegSize(m, true); break;
	case 0xD000003C: v = 0xFFFFFFFF; break;   // (a status the boot code waits on: ready)
	case 0xD0100000: v = m->s.irqLines; break;   // the IRQ sources raised, masked or not
	case 0xD0100004: v = m->s.fiqLines; break;
	case 0xD0100028: {   // the IRQ source to serve: the lowest numbered of those raised and let through
		uint32_t const p = m->s.irqLines & ~m->s.irqMask;
		v = p ? (uint32_t) __builtin_clz(p) + 1 : 0;
		break;
	}
	case 0xD010002C: {   // the FIQ source to serve
		uint32_t const p = m->s.fiqLines & ~m->s.fiqMask & 0xF;
		v = p ? (uint32_t) __builtin_clz(p) - 27 : 0;
		break;
	}
	case 0xD0100034: v = m->s.fiqMask; break;
	case 0xD020011C: if (m->cortex) v = (v & ~0x100u) | (v & 0x10) << 4; break;   // the SDRAM looks after itself: as soon as it's told to
	case 0xD0200190: if (m->cortex) v &= ~1u; break;
	case 0xD02001CC: if (m->cortex) v = 0x1010; break;
	case 0xC0040054: v = m->s.rtcStatus; break;
	case 0xC004005C: v = 0; break;   // the clock's registers written: never busy
	case 0xC00A0004: case 0xC00A0010:
		if (m->cortex && a == 0xC00A0010) *regAt(m, 0xC00A000C) &= ~7u;   // the radio's byte taken
		if (m->card) v = sdRegRead(m->card, a & 0x1F);
		break;
	case 0xC00A0014:
		if (m->card) {
			v = sdRegRead(m->card, a & 0x1F);
			break;
		}
		// fall through
	case 0xC00B0014: v = 0x03CC; break;   // SD controllers: no card; every wait ends at once, timed out
	case 0xC00C0004: v = m->s.adcCtrl; break;
	case 0xC00C0008: v = m->s.adcData; break;
	case 0xC00D0008: case 0xC00D0028: v = (v & ~0x8000u) | (m->s.dacFill[(a >> 5) & 1] >= 16 ? 0x8000 : 0); break;
	case 0xC00D002C: v &= ~0x100u; break;   // (the reference is ready: not muted)
	case 0xC009000C: if (m->oldNand) v = (v & ~7u) | m->s.tiltFill; break;
	case 0xC0090004: v = 0; break;   // the clock on its own supply is never busy
	case 0xC0090010:
		if (m->oldNand) {
			v = m->s.tiltFill ? m->s.tiltFifo[0] : 0xFF;
			if (m->s.tiltFill) memmove(m->s.tiltFifo, m->s.tiltFifo + 1, --m->s.tiltFill);
		} else {
			v = m->s.dayReg[*regAt(m, 0xC0090008) >> 3 & 15];
		}
		break;
	case 0xC0060010: v = 0; break;   // the debug port's status: bit 5, busy sending
	case 0xD0100030: v = m->s.irqMask; break;
	case 0xC008000C: v = (v & ~7u) | m->s.spiFill; break;   // the receive FIFO's fill
	case 0xC0080010:
		v = m->s.spiFill ? m->s.spiFifo[0] : 0xFF;
		if (m->s.spiFill) memmove(m->s.spiFifo, m->s.spiFifo + 1, --m->s.spiFill);
		break;
	default: break;
	}
	if (logged(m, a)) fprintf(stderr, "gp: io read%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
	if (m->debug && a >= 0xC0000000 && a < 0xC0000100 && !(a & 0x1F)) {   // who reads a port, and for which pin
		uint32_t const* const r = m->s.cpu.r;
		fprintf(stderr, "gp: port %c at %08x from %08x r %x %x %x %x %x\n", 'A' + (int) (a >> 5 & 7), r[15], r[14], r[0], r[1], r[2], r[3], r[12]);
	}
	return v;
}

// The clock on its own supply
static void clockWrite(struct GpArm* m, uint32_t a, uint32_t v) {
	if (a == 0xC0090000 && (v & 1) && (*regAt(m, 0xC0090008) & 1)) {   // one of its registers written, a set bit clearing one of its status
		unsigned const at = *regAt(m, 0xC0090008) >> 3 & 15;
		uint8_t const w = (uint8_t) *regAt(m, 0xC009000C);
		m->s.dayReg[at] = at == 9 ? (uint8_t) (m->s.dayReg[9] & ~w) : w;
	}
	*regAt(m, a) = v;
}

static void ioWrite(struct GpArm* m, uint32_t a, uint32_t v, int size) {
	if (m->cortex && a >> 28 == 0xE) {
		cmSystemWrite(m, a, v, size);
		return;
	}
	if (m->cortex && (a & 0xFFFFFFC0) == 0xC00E0000) a -= 0x10000;   // its DAC's place
	else if (m->cortex && (a & 0xFFFFFFC0) == 0xC00D0000) a += 0x10000;
	if (logged(m, a) && ((a & 0xFFFF8000) != 0xD0500000 || (a & 0x7FFF) < 0x1000)) fprintf(stderr, "gp: io write%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
	if ((a & 0xFFFF8000) == 0xD0500000) {
		ppuWrite(m, a, v, size);
		return;
	}
	if ((a & 0xFFFFE000) == 0xD0400000) {
		gpArmSoundPut(m, a & 0x1FFF, v);
		fiqUpdate(m);
		return;
	}
	uint32_t* const r = regAt(m, a);
	if (a >= 0xC0020000 && a < 0xC00200C0) {
		unsigned const t = (a >> 5) & 7;
		switch (a & 0x1F) {
		case 0x00:
			m->s.timerControl[t] = (v & ~0x8000u) | (m->s.timerControl[t] & 0x8000 & ~v);
			if ((v & 0x2000) && !(*r & 0x2000)) m->s.timerCount[t] = m->s.timerPreload[t];
			if ((v ^ *r) & 0x7F) m->s.timerPart[t] = 0;   // another clock source: its parts are of another size
			irqSet(m, timerIrq[t], (m->s.timerControl[t] & 0xC000) == 0xC000);
			break;
		case 0x08: m->s.timerPreload[t] = (uint16_t) v; break;
		case 0x10: m->s.timerCount[t] = v & 0xFFFF; break;
		default: break;
		}
		*r = v;
		return;
	}
	if (!m->cortex && (a & 0xFFFFFFE0) == 0xC00A0000) {   // the SD card controller: a command and a stop are done at once
		if (m->card) sdRegWrite(m->card, a & 0x1F, v);
		*r = a == 0xC00A0008 ? v & ~0xC0u : v;
		return;
	}
	if (m->oldNand && a == 0xC0090008) {
		uint8_t const in = tiltByte(m, (uint8_t) v);
		if (m->s.tiltFill < 7) m->s.tiltFifo[m->s.tiltFill++] = in;
		return;
	}
	if (m->oldNand && a == 0xC0000024 && (v & 0x2000)) m->s.tiltData = false;   // its chip select
	if (!m->oldNand && (a & 0xFFFFFFF3) == 0xC0090000) {
		clockWrite(m, a, v);
		return;
	}
	if (a == 0xC0060000 && m->debug) {   // the debug port: a byte out, shown a line at a time
		char const ch = (char) v;
		if (ch == '\n' || ch == '\r' || m->s.uartFill >= sizeof m->s.uart - 1) {
			if (m->s.uartFill) fprintf(stderr, "gp: uart %.*s\n", (int) m->s.uartFill, m->s.uart);
			m->s.uartFill = 0;
		}
		if (ch != '\n' && ch != '\r') m->s.uart[m->s.uartFill++] = ch;
	}
	if (a >= 0xC0030000 && a <= 0xC0030008) {
		*r = (v & ~0x8000u) | (*r & 0x8000 & ~v);
		timeBaseIrqUpdate(m);
		return;
	}
	if (a == 0xC0040054) {
		m->s.rtcStatus &= ~v;
		rtcIrqUpdate(m);
		return;
	}
	if (a == 0xC0040050 || a == 0xC0040058) {
		*r = v;
		rtcIrqUpdate(m);
		return;
	}
	if (a == 0xD0000030 && v == 0x5005) m->s.cpu.halted = true;   // asleep till an interrupt
	if (a == 0xD0100030) m->s.irqMask = v;
	if (a == 0xD0100034) m->s.fiqMask = v;
	if (a == 0xD0100038) m->s.irqOff = v & 1;
	if (a == 0xD03001FC) {
		*r &= ~v;
		dmaIrqUpdate(m);
		return;
	}
	if (a == 0xC00D0000 || a == 0xC00D0020) {   // DAC control: bit 15 (FIFO empty) written 1 to clear
		*r = (v & ~0x8000u) | (*r & 0x8000 & ~v);
		dacIrqUpdate(m);
		return;
	}
	if (a == 0xC00D0004 || a == 0xC00D0024) {   // a sample into the FIFO
		unsigned const c = (a >> 5) & 1;
		if (m->s.dacFill[c] < 16) m->s.dacFifo[c][m->s.dacFill[c]++] = (int16_t) v;
		*regAt(m, 0xC00D0000 + c * 0x20) &= ~0x8000u;
		dacIrqUpdate(m);
		*r = v;
		return;
	}
	if ((a == 0xC00D0008 || a == 0xC00D0028) && (v & 0x100)) m->s.dacFill[(a >> 5) & 1] = 0;   // FIFO reset
	// The SDRAM's timing being found: a start puts a pattern at the address in D0200194, and the program moves the delay
	// (D0200140 bits 8-11, bit 11 half a step) until it no longer reads back, then goes halfway. Here it doesn't from 4 on
	if (m->cortex && ((a == 0xD0200190 && (v & 1)) || (a == 0xD0200140 && m->s.cm.tuning) || a == 0xD0000010)) {
		m->s.cm.tuning = a != 0xD0000010;
		if (m->s.cm.tuning) {
			uint32_t const at = *regAt(m, 0xD0200194), late = a == 0xD0200140 && (v & 0x400) ? ~0u : 0;
			busWrite(m, at, 0x55AAAA55 ^ late, 4);
			busWrite(m, at + 4, 0x99666699 ^ late, 4);
		}
	}
	if (a == 0xC00C0004) {   // the ADC's manual conversion: bits 0-2 the channel, 6 starts, 14 interrupts
		uint32_t c = (m->s.adcCtrl & ~0x4007u) | (v & 0x4007);
		if (v & 0x8000) c &= ~0x8000u;   // done, written 1 to clear
		if (v & 0x40) {
			m->s.adcData = m->adc[v & 7];
			c |= 0x8080;   // done, ready
		}
		m->s.adcCtrl = c;
		irqSet(m, 29, (c & 0xC000) == 0xC000);
		*r = v;
		return;
	}
	// The de-flicker unit, at the error corrector's address on the chips that have it; told apart by its
	// interrupt enable (bit 11; bit 8 starts it, bits 0 and 1 are the frame's size). It smooths a finished frame for the TV: here only copied
	if (a == 0xD0800000 && (v & 0xFFFF0900) == 0x900) {
		uint32_t const from = *regAt(m, 0xD0800004), to = *regAt(m, 0xD0800008);
		uint32_t const n = (v & 2) ? 720 * 480 * 2 : (v & 1) ? 640 * 480 * 2 : 320 * 240 * 2;
		for (uint32_t i = 0; from != to && i < n; i += 4) busWrite(m, to + i, busRead(m, from + i, 4), 4);
		*r = v & ~0x100u;
		*regAt(m, 0xD080007C) |= 1;
		irqSet(m, 12, true);
		return;
	}
	if ((a & 0xFFFFF000) == 0xD0702000 || a == 0xD0600000 || a == 0xD060007C) {   // the JPEG decoder, the scaler
		uint32_t const was = *r;
		*r = v;
		gpArmJpegWrite(m, a, v, was);
		return;
	}
	// The two pins' interrupts: bits 0 and 1 turn them on, 4 and 5 are the edge, 6 and 7 that it came (written 1 to
	// clear)
	if (a == 0xD0100020) {
		*r = (v & ~0xC0u) | (*r & ~v & 0xC0);
		gpArmPinIrqUpdate(m);
		return;
	}
	if (a == 0xD080007C) {   // its interrupt status: written 1 to clear
		*r &= ~v;
		irqSet(m, 12, *r & 1);
		return;
	}
	if (a == 0xD0800000 && (v & 1) && m->nand) {
		// The newer error correction engine, started on a page in memory: done at once, with no errors.
		// Its report's bit 28 says every byte is 0; bits 4 and 24 that the page is erased, its parity too
		uint32_t const from = *regAt(m, 0xD0800004), parity = *regAt(m, 0xD0800008), n = ((v >> 16 & 0xF) + 1) * 512;
		bool zero = true, erased = true;
		for (uint32_t i = 0; i < n && (zero || erased); i++) {
			uint32_t const b = busRead(m, from + i, 1) & 0xFF;
			zero = zero && b == 0;
			erased = erased && b == 0xFF;
		}
		for (uint32_t i = 0; i < 16 && erased; i++) erased = (busRead(m, parity + i, 1) & 0xFF) == 0xFF;
		*r = v & ~1u;
		*regAt(m, 0xD080000C) = 1;
		*regAt(m, 0xD0800018) = zero ? 0x10000001 : erased ? 0x01000011 : 1;
		*regAt(m, 0xD0800024) = 0;
		return;
	}
	if (a == 0xD080000C) {   // its interrupt status: written 1 to clear
		*r &= ~v;
		return;
	}
	if (a == 0xD0800010) {   // its reset: over at once
		*r = 0;
		return;
	}
	if (a == 0xD0900144) {
		*r = v;
		nandCommand(m, (uint8_t) v);
		return;
	}
	// A write's address comes after its command
	if (a == 0xD0900148 && m->s.nandMode == 4) m->s.nandCol = v & 0xFFFF;
	if (a == 0xD090014C && m->s.nandMode == 4) m->s.nandRow = v;
	if (a == 0xD0900150 && m->nand && m->s.nandMode == 4) nandPut(m, (uint8_t) v);
	if (m->cortex && a == 0xD0900000 && (v & 9)) {   // bit 2 lets its interrupt through, bit 3 says it's done (written 1 to clear)
		*r = (v & ~9u) | (v & 1) << 3;
		cmLine(m, 47, (v & 5) == 5);
	}
	// The radio let go, and reset: port D's pins 10 and 15, or on the board with 4096-byte flash pages port C's 8 and 7
	bool const second = m->nandPage == 4096;
	if (m->cortex && a == (second ? 0xC0000044 : 0xC0000064)) {
		if (v & (second ? 0x100 : 0x400)) m->s.cm.radioCount = 0;
		if (!(v & (second ? 0x80 : 0x8000))) m->s.cm.padKnown = m->s.cm.padCalled = false;
	}
	if (m->cortex && a == 0xC00A0008) {
		*regAt(m, 0xC00A0010) = cmRadio(m, (uint8_t) v);
		*regAt(m, 0xC00A000C) = (*regAt(m, 0xC00A000C) & ~7u) | 1;
	}
	if (m->cortex && a == 0xC005000C && (v & 1)) cmClockPut(m, *regAt(m, 0xC0050004) & 0xFF, (uint8_t) *regAt(m, 0xC0050008));
	if (a == 0xD0900000 && (v & 1) && m->nand) {   // NAND DMA: the length's bytes from the chip into memory, or with bit 1 back
		uint32_t const to = *regAt(m, 0xD0900004), n = *regAt(m, 0xD0900008) & 0xFFFF;
		uint8_t* const whole = !(v & 2) && m->s.nandMode == 2 ? sdramPiece(m, to, n) : NULL;
		if (whole) {   // a page's bytes, and nothing past its end
			uint8_t const* const page = nandPageRead(m, m->s.nandRow);
			uint32_t const col = m->s.nandCol, end = m->nandPage + m->nandSpare;
			uint32_t const there = !page || col >= end ? 0 : n < end - col ? n : end - col;
			if (there) memcpy(whole, page + col, there);
			memset(whole + there, 0xFF, n - there);
			m->s.nandCol += n;
			gpArmWrote(m, to, n);
		}
		for (uint32_t i = 0; i < n && !whole; i++) {
			if (v & 2) nandPut(m, (uint8_t) busRead(m, to + i, 1));
			else busWrite(m, to + i, nandByte(m), 1);
		}
		*r = v & ~1u;
		return;
	}
	if (a == 0xC00000A4) {
		if (!(v & 2) && (*r & 2)) m->s.spiCount = 0;   // the flash selected: a new command
		if ((v & 2) && !(*r & 2) && m->s.spiCmd == 0x02 && m->s.spiCount > 4) m->s.spiWel = false;   // a page programmed
		*r = v;
		if (m->pins && m->pins->mouse) gpArmMousePins(m);
		return;
	}
	if (m->lockChip && a == 0xC00000C4 && (*r & ~v & 0x8000)) m->s.lockStep++;   // pin 15 of port G asks
	*r = v;
	if (m->nand && (a == 0xC0000040 || a == 0xC0000044 || a == 0xC0000048)) {   // the settings chip's bus: pin 1 the data, pin 2 the clock, or turned round
		uint32_t const pins = *regAt(m, 0xC0000044) | ~*regAt(m, 0xC0000048);   // high unless driven low
		i2cMemLines(&m->s.eeprom, pins & m->busClock, pins & m->busData);
		if (m->clockChip) i2cChipLines(&m->s.clock, 0xA2, pins & m->busClock, pins & m->busData);
		if (m->camera && !m->cameraBeside) gpArmCameraLines(m, pins & m->busClock, pins & m->busData);
	}
	if (m->cameraBeside && a == 0xC00000C4 && (*regAt(m, 0xC00000C8) & 0x4000)) {   // pin 14 of port G holds the unit's power on
		if (v & 0x4000) m->s.powerHeld = true;
		else if (m->s.powerHeld) m->s.powerCut = true;
	}
	if (m->cortex && a >= 0xC0000024 && a < 0xC000002C) {
		uint32_t const lines = *regAt(m, 0xC0000024) | ~*regAt(m, 0xC0000028);
		i2cMemLines(&m->s.cm.tv, lines & 0x10, lines & 0x20);
	}
	if (m->oldNand && a >= 0xC0000064 && a < 0xC000006C) {
		uint32_t const lines = *regAt(m, 0xC0000064) | ~*regAt(m, 0xC0000068);
		i2cChipLines(&m->s.clock, 0xD0, lines & 0x4000, lines & 0x8000);
	}
	if (m->cameraBeside && a >= 0xC00000C0 && a < 0xC00000EC) {
		uint32_t const data = *regAt(m, 0xC00000C4) | ~*regAt(m, 0xC00000C8), clock = *regAt(m, 0xC00000E4) | ~*regAt(m, 0xC00000E8);
		gpArmCameraLines(m, clock & 0x40, data & 0x8000);
	}
	if (m->pins && m->pins->mouse && a == 0xC0000024) gpArmMousePins(m);
	if (m->pins && m->pins->chip >= 3 && m->pins->chip < 6 && a >= 0xC0000004 && a < 0xC0000100 && (a & 31) == 4) gpArmKeyPinsLines(m);
	if (m->pins && m->pins->chip == 5 && (a == 0xC0000024 || a == 0xC0000028)) {
		uint32_t const pins = *regAt(m, 0xC0000024) | ~*regAt(m, 0xC0000028);   // high unless driven low
		gpArmTouchLines(m, pins & 0x20, pins & 0x40);
	}
	if (m->pins && ((m->pins->chip && m->pins->chip < 3) || m->pins->chip == 7) && !gpArmKeyPinsPicked(m)) m->s.keyPins.bits = 0;
	if (a == 0xC0000044 || a == 0xC0000048) gpArmSensorPins(m, *regAt(m, 0xC0000044), *regAt(m, 0xC0000048));
	if (a == 0xC0080008) {   // a byte out of the SPI port, its answer into the FIFO
		uint8_t const in = gpArmKeyPinsPicked(m) ? gpArmKeyPinsByte(m, (uint8_t) v) : spiByte(m, (uint8_t) v);
		if (m->s.spiFill < 7) m->s.spiFifo[m->s.spiFill++] = in;
	}
	if ((a & 0xFFFFFE3F) == 0xD0300000) {
		unsigned const ch = (a >> 6) & 7;
		if (v & 0x200) {   // reset: stopped
			m->s.dmaBusy &= ~(1u << ch);
			m->s.dmaNext &= ~(1u << ch);
			*r = v & ~0x203u;
		} else if ((v & 1) && !(m->s.dmaBusy & (1u << ch))) {
			dmaStart(m, ch);
		}
	}
	if ((a & 0xFFFFFE3F) == 0xD030000C && (m->s.dmaBusy & (1u << ((a >> 6) & 7)))) {   // the next buffer
		unsigned const ch = (a >> 6) & 7;
		m->s.dmaNextSrc[ch] = *regAt(m, 0xD0300004 + ch * 0x40);
		m->s.dmaNextCount[ch] = v;
		m->s.dmaNext |= 1u << ch;
	}
}

// Memory: SDRAM from 0 (32 MB, the most any set uses, mirrored up to 0x10000000) and again from 0x20000000, internal
// RAM at 0xF8000000
static uint8_t* memAt(struct GpArm* m, uint32_t a) {
	if (m->cortex && a >> 28 == 8) return m->sdram + (a & (GPARM_SDRAM - 1));   // past the cache
	if (m->cortex && a - 0x1FFF0000 < 0x20000) return m->s.iram + (a & (GPARM_IRAM - 1));   // its own RAM lies across 20000000
	if (GPARM_IN_SDRAM(a)) return m->sdram + (a & (GPARM_SDRAM - 1));
	if ((a & 0xFFF00000) == 0xF8000000) return m->s.iram + (a & (GPARM_IRAM - 1));
	return NULL;
}

uint8_t* gpArmMemory(struct GpArm* m, uint32_t a) {
	return memAt(m, a);
}

void gpArmWrote(struct GpArm* m, uint32_t a, uint32_t size) {
	if (!size) return;
	a &= GPARM_SDRAM - 1;
	if (m->codePages) {
		uint32_t const end = a + size > GPARM_SDRAM ? GPARM_SDRAM : a + size;
		for (uint32_t at = a; at < end; at = (at | 0xFFF) + 1) {
			if (m->codePages[at >> 12]) plxJitWrote(m, at, ((at | 0xFFF) + 1 < end ? (at | 0xFFF) + 1 : end) - at);
		}
	}
	if (!m->codeLines) return;
	for (uint32_t line = a >> 8; line <= (a + size - 1) >> 8 && line < GPARM_SDRAM >> 8; line++) {
		if (m->codeLines[line]) {
			cmJitWrote(m, a, size);
			return;
		}
	}
}

static void cmCatchUp(struct GpArm* m);

static uint32_t busRead(struct GpArm* m, uint32_t a, int size) {
	a &= ~(uint32_t) (size - 1);
	uint8_t* const p = memAt(m, a);
	if (!p) {
		if (m->ahead) cmCatchUp(m);
		return ioRead(m, a, size);
	}
	if (size == 4) {
		uint32_t v;
		memcpy(&v, p, 4);
		return v;
	}
	if (size == 2) {
		uint16_t v;
		memcpy(&v, p, 2);
		return v;
	}
	return *p;
}

static void busWrite(struct GpArm* m, uint32_t a, uint32_t v, int size) {
	a &= ~(uint32_t) (size - 1);
	uint8_t* const p = memAt(m, a);
	if (!p) {
		if (m->ahead) cmCatchUp(m);
		ioWrite(m, a, v, size);
		return;
	}
	if (size == 4) {
		uint32_t const w = v;
		memcpy(p, &w, 4);
	} else if (size == 2) {
		uint16_t const h = (uint16_t) v;
		memcpy(p, &h, 2);
	} else {
		*p = (uint8_t) v;
	}
	uint32_t const at = gpArmPlace(m, p);
	if (m->codeLines && m->codeLines[at >> 8]) cmJitWrote(m, at, (uint32_t) size);
	if (m->codePages && at < GPARM_SDRAM && m->codePages[at >> 12]) plxJitWrote(m, at, (uint32_t) size);
}

static bool cp15Read(struct GpArm* m, uint32_t opcode, uint32_t* value) {
	if ((opcode >> 8 & 0xF) != 15) return false;
	unsigned const crn = opcode >> 16 & 0xF, op2 = opcode >> 5 & 7;
	switch (crn) {
	case 0: *value = op2 == 1 ? 0x1D152152 : 0x41069265; break;   // ARM926EJ-S; its caches
	case 1: *value = m->s.control; break;
	case 2: *value = m->s.ttb; break;
	case 3: *value = m->s.dac; break;
	default: *value = 0; break;
	}
	if (m->debug) fprintf(stderr, "gp: mrc p15 c%u op2 %u = %08x at %08x\n", crn, op2, *value, m->s.cpu.r[15]);
	return true;
}

static bool cp15Write(struct GpArm* m, uint32_t opcode, uint32_t value) {
	if ((opcode >> 8 & 0xF) != 15) return false;
	unsigned const crn = opcode >> 16 & 0xF, crm = opcode & 0xF, op2 = opcode >> 5 & 7;
	if (m->debug && crn != 7) fprintf(stderr, "gp: mcr p15 c%u c%u op2 %u = %08x at %08x\n", crn, crm, op2, value, m->s.cpu.r[15]);
	switch (crn) {
	case 1: m->s.control = value; break;
	case 2: m->s.ttb = value; break;
	case 3: m->s.dac = value; break;
	case 7:
		if (crm == 0 && op2 == 4) m->s.cpu.halted = true;   // wait for an interrupt
		break;
	default: break;
	}
	return true;
}

// Code is nearly always in the SDRAM
static inline uint32_t codeRead(struct GpArm* m, uint32_t a, int size) {
	if (__builtin_expect(!GPARM_IN_SDRAM(a), 0)) return busRead(m, a, size);
	uint8_t const* const p = m->sdram + (a & (GPARM_SDRAM - 1) & ~(uint32_t) (size - 1));
	if (size == 2) {
		uint16_t v;
		memcpy(&v, p, 2);
		return v;
	}
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

enum { GPARM_DECODED = 1 << 15 };
static struct Inst decoded[GPARM_DECODED];   // instructions as last decoded, by address

#define ARM_V5TE 1
#define ARM_DECODED(m, address) (&decoded[(address) >> 1 & (GPARM_DECODED - 1)])
#define ARM_COPROCESSOR 1
#define ARM_CTX struct GpArm*
#define ARM_CPU_TYPE struct GpArmCpu
#define ARM_CPU(m) (&(m)->s.cpu)
#define ARM(name) gparm_##name
#define ARM_READ(m, address, size, seq) busRead(m, address, size)
#define ARM_WRITE(m, address, value, size, seq) busWrite(m, address, value, size)
#define ARM_FETCH(m, address, thumb) codeRead(m, address, (thumb) ? 2 : 4)
#define ARM_IDLE(m) ((void) 0)
#define ARM_CODE16(m, address) codeRead(m, address, 2)
#define ARM_CODE32(m, address) codeRead(m, address, 4)
#define ARM_JUMPED(m, pc) ((void) 0)
#define ARM_FETCH_NEEDED(m, pc, thumb) true
#define ARM_BLOCK_ADDRESS(m, address) ((address) & ~3u)
#define ARM_IRQ_LINE(m) irqLine(m)
#define ARM_IRQ_TAKEN(m, pc) ((void) 0)
#define ARM_STEP_HOOK(m) ((void) 0)
#define ARM_STEP_TRAP(m, pc) ((void) 0)
#define ARM_VECTOR_BASE(m) (((m)->s.control & (1u << 13)) ? 0xFFFF0000u : 0)
#define ARM_CP_READ cp15Read
#define ARM_CP_WRITE cp15Write
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "arm-psr.inc"
#include "arm-flags.inc"
#include "arm-decode.inc"
#include "arm-step.inc"
#include "arm-run.inc"
#pragma GCC diagnostic pop

// The code of the dump's pages, if nandecc.c knows it: most of the written ones among 256 spread over it match.
// Some boards have another on their first pages
#include "cortexm.inc"
#include "a9jit.inc"

static void nandEccFind(struct GpArm* m) {
	uint32_t const stride = m->nandPage + m->nandSpare, rows = m->nandSize / stride;
	m->eccRow = ~0u;
	m->ecc = malloc(sizeof *m->ecc);
	if (!m->ecc) return;
	for (unsigned kind = 0; kind < NAND_ECC_KINDS; kind++) {
		nandEccInit(m->ecc, (enum NandEccKind) kind);
		if (stride < nandEccBytes(m->ecc) || m->nandPage != nandEccPage(m->ecc)) continue;
		unsigned clean = 0, tried = 0;
		for (uint32_t i = 0; i < 256; i++) {
			uint8_t const* const page = m->nand + (size_t) (rows / 256 * i) * stride;
			if (page[0] == 0xFF && !memcmp(page, page + 1, 511)) continue;
			tried++;
			clean += nandEccClean(m->ecc, page);
		}
		if (clean * 2 > tried) {
			if (m->debug) fprintf(stderr, "gp: nand pages with error correction %u\n", kind);
			return;
		}
	}
	free(m->ecc);
	m->ecc = NULL;
}

bool gpArmInit(struct GpArm* m, const uint8_t* spi, uint32_t spiSize, const uint8_t* nand, uint32_t nandSize, bool clockChip, bool busTurned,
               bool card, bool onItsSide, bool turnLeft, bool cell, bool lockChip, bool framePulse, bool camera, const struct PlugPen* pen, const struct PlugPins* pins) {
	memset(m, 0, sizeof *m);
	m->clockChip = clockChip;
	m->pen = pen;
	m->pins = pins;
	m->typing = pins && pins->typing ? &plugTyping[pins->typing] : NULL;
	m->lockChip = lockChip;
	m->framePulse = framePulse;
	m->camera = camera;
	if (card && !(m->card = calloc(1, sizeof *m->card))) return false;
	m->turnLeft = turnLeft;
	if (!(m->shown = calloc(1, sizeof *m->shown))) return false;
	if ((onItsSide || turnLeft) && !(m->turned = malloc(PLUG_MAX_WIDTH * PLUG_MAX_HEIGHT * sizeof *m->turned))) return false;
	m->busData = busTurned ? 4 : 2;
	m->busClock = busTurned ? 2 : 4;
	m->sdram = calloc(1, GPARM_SDRAM);
	if (!m->sdram) return false;
	m->nand = nand;
	m->nandSize = nandSize;
	m->debug = getenv("GPARM_DEBUG") != NULL;
	memset(decoded, 0xFF, sizeof decoded);
	// 2048-byte pages with 64 or 128 spare bytes: whichever makes a power of two of pages
	m->nandPage = 2048;
	m->nandSpare = 64;
	if (nandSize % 2176 == 0 && !((nandSize / 2176) & (nandSize / 2176 - 1))) m->nandSpare = 128;
	// or 4096 with 256: the boot header's seventh byte has a page's kilobytes
	if (nand && nandSize % 4352 == 0 && !memcmp(nand, "NAND", 4) && nand[6] == 4) {
		m->nandPage = 4096;
		m->nandSpare = 256;
	}
	// or 4096 with 128, on a board with the older boot header. Chips with 2048 and 64 have that too, and their sizes divide
	// by 4224 as well, but the header's copy is three pages on
	m->oldNand = nand && nandSize > 0x4000 && nandSize % 4224 == 0 && !memcmp(nand, "PGandnandn", 10) && nand[0x203] == 0xE5 &&
	             memcmp(nand + 3 * 2112, "PGandnandn", 10);
	if (m->oldNand) {
		m->nandPage = 4096;
		m->nandSpare = 128;
	}
	m->cortex = nand && cmFirstStage(m) != 0;
	if (nand) {
		m->nandPoolSize = GPARM_NAND_POOL * 64 * (m->nandPage + m->nandSpare);
	}
	m->flashSize = spiSize + (nand ? m->nandPoolSize + sizeof nandMark + GPARM_NAND_BLOCKS : 0);
	m->flash = calloc(1, m->flashSize ? m->flashSize : 1);
	if (!m->flash) return false;
	if (spiSize) {
		m->spi = m->flash;
		m->spiSize = spiSize;
		memcpy(m->spi, spi, spiSize);
	}
	if (nand) {
		m->nandPool = m->flash + spiSize;
		nandEccFind(m);
	}
	if (!m->debug) m->cortex ? (void) cmJitCreate(m) : a9Create(m);
	m->width = 320;
	m->height = 240;
	for (unsigned i = 0; i < 8; i++) m->adc[i] = 0xFFC0;   // no key down
	if (cell) m->adc[4] = 2000 * 65535u / 3300 & 0xFFC0, m->adc[5] = 1800 * 65535u / 3300 & 0xFFC0;   // 4.0 V, halved
	return true;
}

void gpArmFree(struct GpArm* m) {
	cmJitDestroy(m);
	plxJitDestroy(m);
	free(m->pages);
	free(m->sdram);
	free(m->flash);
	free(m->ecc);
	free(m->card);
	free(m->turned);
	free(m->shown);
	m->shown = NULL;
	m->turned = NULL;
	m->card = NULL;
	m->flash = m->spi = m->nandPool = NULL;
	m->ecc = NULL;
	m->sdram = NULL;
}

// The boot ROM's work, as the boot code finds it: an SPI flash's program, after its 128-byte header,
// in SDRAM at 0, and the CPU in supervisor mode at 0
void gpArmReset(struct GpArm* m) {
	m->shown->picture = NULL;
	cmJitFlush(m);
	a9Flush(m);
	memset(&m->s, 0, sizeof m->s);
	memset(m->sdram, 0, GPARM_SDRAM);
	nandRecall(m);   // the flash keeps what was written
	m->flashRecalled = false;
	if (m->card) sdReset(m->card);
	i2cMemReset(&m->s.eeprom, 256);
	memset(m->s.eeprom.data, 0xFF, sizeof m->s.eeprom.data);   // blank: no set has a dump of one
	i2cMemReset(&m->s.clock, 256);
	gpArmCameraReset(m);
	m->s.clock.data[2] = 0x80;   // just powered: the first of January 2000, not to be trusted
	m->s.clock.data[5] = m->s.clock.data[7] = 1;
	m->s.clock.data[6] = 6;
	if (m->oldNand) {   // the other clock chip: the first of January 2009, a Thursday
		static uint8_t const start[9] = { 0, 0, 0, 5, 1, 1, 9 };
		memcpy(m->s.clock.data, start, sizeof start);
	}
	uint32_t start = 0;
	if (m->spi && m->spiSize > 0x1000 && !memcmp(m->spi, "GPNV", 4)) {
		// The later chips' header: the first stage after 0x800 bytes of it, its size at 0x10 and where it
		// goes and starts at 0x20
		uint32_t n = 0;
		for (unsigned i = 0; i < 4; i++) {
			n |= (uint32_t) m->spi[0x10 + i] << (8 * i);
			start |= (uint32_t) m->spi[0x20 + i] << (8 * i);
		}
		if (n > m->spiSize - 0x800) n = m->spiSize - 0x800;
		if (start >= GPARM_SDRAM) start = 0;
		if (n > GPARM_SDRAM - start) n = GPARM_SDRAM - start;
		memcpy(m->sdram + start, m->spi + 0x800, n);
		m->handheld = true;
		m->s.powerKey = 90;
		*regAt(m, 0xC0080000) = 0x8000;   // the boot ROM leaves the flash's port on, which is how the stage knows
	} else if (m->spi && m->spiSize > 0x80) {
		uint32_t const n = m->spiSize - 0x80 < GPARM_SDRAM ? m->spiSize - 0x80 : GPARM_SDRAM;
		memcpy(m->sdram, m->spi + 0x80, n);
		// The header sets the memory up: the SDRAM controller's registers from D0200040 on, two to a word from
		// 0x1C (the first one's low three bits are the size, which a first stage reads back), then up to 11
		// registers and their values, to an address of 0
		if (!memcmp(m->spi, "PGps", 4)) {
			uint32_t w[32];
			for (unsigned i = 0; i < 32; i++) w[i] = m->spi[4 * i] | m->spi[4 * i + 1] << 8 | m->spi[4 * i + 2] << 16 | (uint32_t) m->spi[4 * i + 3] << 24;
			for (unsigned i = 0; i < 5; i++) *regAt(m, 0xD0200040 + 4 * i) = i & 1 ? w[7 + i / 2] >> 16 : w[7 + i / 2] & 0xFFFF;
			for (unsigned i = 10; i + 1 < 32 && (w[i] >> 28 == 0xC || w[i] >> 28 == 0xD); i += 2) *regAt(m, w[i]) = w[i + 1];
		}
	} else if (m->oldNand) {
		// The older header. From 0x200 on it carries the boot ROM's own error correction, which goes to the address at
		// 0x14; the program starts at the block at 0x20 and runs from 0. Both have 2048 bytes to a page, then their
		// correction code, whatever the chip's pages are
		uint32_t const stride = m->nandPage + m->nandSpare;
		uint32_t to = 0;
		m->s.powerKey = 150;
		for (unsigned i = 0; i < 4; i++) to |= (uint32_t) m->nand[0x14 + i] << (8 * i);
		for (unsigned pg = 0; pg < 16; pg++) {
			uint8_t const* const p = m->nand + (size_t) pg * stride;
			if (pg && !memcmp(p, "PGandnandn", 10)) break;
			for (uint32_t i = pg ? 0 : 0x200; i < 2048; i++) m->sdram[to++ & (GPARM_SDRAM - 1)] = p[i];
		}
		unsigned const pages = m->nandPage == 4096 ? 128 : 64;
		size_t const from = (size_t) m->nand[0x20] * pages * stride;
		for (unsigned pg = 0; pg < pages && from + (pg + 1) * stride <= m->nandSize; pg++) memcpy(m->sdram + pg * 2048, m->nand + from + pg * stride, 2048);
	} else if (m->nand) {
		// A NAND board: the first block of the first 64 to begin with the ARM vectors (ldr pc, [pc, #24]),
		// the first stage, copied without its spare bytes to 0 as the boot ROM would; the stage reads the
		// rest itself. Two blocks, as the copies are spaced on some boards
		unsigned const stride = m->nandPage + m->nandSpare, block = 64 * stride;
		m->s.powerKey = m->pins && m->pins->chip == 2 ? 240 : 150;   // long enough for all of them
		for (unsigned b = 0; b < 64 && (b + 1) * block <= m->nandSize; b++) {
			uint8_t const* const p = m->nand + b * block;
			if (!(p[0] == 0x18 && p[1] == 0xF0 && p[2] == 0x9F && p[3] == 0xE5 && p[16] == 0x18)) continue;
			for (unsigned pg = 0; pg < 128 && (size_t) b * block + (pg + 1) * stride <= m->nandSize; pg++)
				memcpy(m->sdram + pg * m->nandPage, nandPageRead(m, b * 64 + pg), m->nandPage);
			if (m->debug) fprintf(stderr, "gp: nand first stage at block %u\n", b);
			break;
		}
	}
	if (m->cortex) {
		unsigned const stride = m->nandPage + m->nandSpare, count = m->nand[0x10] | m->nand[0x11] << 8, b = cmFirstStage(m);
		start = (uint32_t) m->nand[(size_t) b * 64 * stride + 6] << 16;
		for (unsigned pg = 0; pg < count && pg < 512; pg++) memcpy(m->sdram + start + pg * m->nandPage, nandPageRead(m, b * 64 + pg), m->nandPage);
		if (m->debug) fprintf(stderr, "gp: nand first stage at block %u, %u pages to %08x\n", b, count, start);
		cmReset(m, start);
		cmTv(m);
		*regAt(m, 0xD0200194) = GPARM_SDRAM - 0x100;   // (where isn't known: the program puts back what was there)
		gpArmSoundReset(m);
		gpArmSensorReset(m);
		return;
	}
	struct GpArmCpu* const c = &m->s.cpu;
	c->mode = MODE_SUPERVISOR;
	c->cpsr = MODE_SUPERVISOR | PSR_I | PSR_F;
	c->r[15] = start + 4;
	gpArmSoundReset(m);
	gpArmSensorReset(m);
	gparm_stepReset(m);
}

// The program has switched the unit off: on again at once, with the flash, the settings chip and the clock as they were
static void switchedOn(struct GpArm* m) {
	struct I2cMem const eeprom = m->s.eeprom, clock = m->s.clock;
	uint8_t day[16];
	memcpy(day, m->s.dayReg, sizeof day);
	gpArmReset(m);
	m->s.eeprom = eeprom;
	m->s.clock = clock;
	memcpy(m->s.dayReg, day, sizeof day);
}

// A pad's A presses the panel where the stick points, as a touch does; with the pen up both channels read nothing
void gpArmButtons(struct GpArm* m, uint16_t buttons, const int16_t stick[2]) {
	m->buttons = buttons;
	m->s.keyPins.idle++;
	if (m->pins && m->pins->chip == 5) gpArmTouchFrame(m);
	for (int i = 0; i < 2; i++) m->tilt[i] = (buttons & PLUG_A) ? 0 : stick[i];
	if (m->pins && m->pins->mouse) gpArmMouseMove(m, stick);
	// (one unit's own limits, X along the long side: down the picture where that's upright)
	m->touched[0] = (uint16_t) (142 + (stick[m->turned ? 1 : 0] + 32768) * 3860ll / 65536);
	m->touched[1] = (uint16_t) (572 + (stick[m->turned ? 0 : 1] + 32768) * 3163ll / 65536);
	m->cell[0] = (uint8_t) ((stick[0] + 32768) * 6 / 65536);
	m->cell[1] = (uint8_t) ((stick[1] + 32768) * 8 / 65536);
	if (m->pins && m->pins->chip == 2) m->adc[3] = (buttons & PLUG_A) ? 0x5900 : 0xFFC0;   // the mouse's button (its wheel moves it a little too)
	const struct PlugPen* const p = m->pen;
	if (!p) return;
	bool const down = buttons & PLUG_A;
	if (m->oldNand && down && !m->penDown) {   // the panel's line falls
		*regAt(m, 0xD0100020) |= 0x40;
		gpArmPinIrqUpdate(m);
	}
	m->penDown = down;
	int16_t const turned[2] = { m->turnLeft ? ~stick[1] : stick[1], m->turnLeft ? stick[0] : ~stick[0] };
	if (m->turned) stick = turned;
	m->adc[p->swapped] = (uint16_t) (down ? p->left + (int64_t) (stick[0] + 32768) * (p->right - p->left) / 65536 : 0);
	m->adc[!p->swapped] = (uint16_t) (down ? p->top + (int64_t) (stick[1] + 32768) * (p->bottom - p->top) / 65536 : 0);
}

// The registers and the top of the stack, for GPARM_STOP
static void logStop(struct GpArm* m) {
	fprintf(stderr, "gp: stop frame %u step %llu cpsr %08x regs", m->frames, (unsigned long long) m->steps, m->s.cpu.cpsr);
	for (int r = 0; r < 16; r++) fprintf(stderr, " %08x", m->s.cpu.r[r]);
	fprintf(stderr, "\ngp: stack");
	for (uint32_t r = 0; r < 40; r++) fprintf(stderr, " %08x", busRead(m, m->s.cpu.r[13] + 4 * r, 4));
	fprintf(stderr, "\n");
}

// A frame of a 96 MHz bus at 60 frames a second, taking an instruction as two bus cycles (the CPU at twice the bus clock, an
// instruction a CPU cycle), in parts of 32
enum { SLICES = 1600000 / 32, PICTURE_END = (480 * SLICES + 524) / 525 };

// What goes on beside the CPU, for as many parts of a frame: more than one only as cmQuiet has it
static void passed(struct GpArm* m, unsigned slices) {
	uint32_t const cycles = slices * 32;
	m->slice += slices;
	if (m->cortex) cmTick(m, cycles);
	timersRun(m, cycles);
	if (m->s.timerOverflows[4] != m->s.dacTicks) dacRun(m);
	m->s.soundPart += cycles * 3;
	if (m->s.soundPart >= 4096) {   // the sound unit's sample, 70312.5 a second
		m->s.soundPart -= 4096;
		m->s.dacStereo = *regAt(m, 0xC00D0020) & 0x2000;
		gpArmSoundSample(m);
		fiqUpdate(m);
	}
	m->s.rtcPart += cycles;
	if (m->s.rtcPart >= 96000000 / 2048) {
		m->s.rtcPart -= 96000000 / 2048;
		rtcBeat(m);
	}
	if (m->s.jpeg.busy | m->s.jpeg.scaling) gpArmJpegRun(m, cycles);
	if (m->s.ppuBusy) {   // the frame drawn: the picture unit's frame end (interrupt 0)
		m->s.ppuBusy = m->s.ppuBusy > cycles ? m->s.ppuBusy - cycles : 0;
		if (!m->s.ppuBusy) {
			m->s.tvIrq |= 1;
			tvIrqUpdate(m);
		}
	}
	// 525 lines a frame: the TV's and the panel's blanking (interrupts 11 and 13) at the first line
	// past the picture, and in line mode the picture unit's frame end with them
	uint32_t const line = (m->slice - 1) * 525 / SLICES;
	if (line != m->s.line) {
		m->s.line = line;
		if (line == 480) {
			// (each only with its output on: a program with both handlers would hand the other a buffer it keeps)
			m->s.tvIrq |= (m->s.ppu[0xF0 / 4] & 1 ? 0x800 : 0) | (m->cortex && (m->s.ppu[0x2C0 / 4] & 1) ? 0x80000 : 0) | (m->s.ppu[0x140 / 4] & 1 ? 0x2000 : 0)
			            | (m->s.ppu[0x1FC / 4] & 0x80 ? 0 : 1);
			if (m->camera && gpArmCameraFrame(m)) m->s.tvIrq |= 0x40;
			tvIrqUpdate(m);
			if (m->framePulse && (m->s.ppu[0x140 / 4] & 1)) {
				*regAt(m, 0xD0100020) |= 0x40;
				gpArmPinIrqUpdate(m);
			}
		}
	}
}

static inline uint32_t sooner(uint32_t most, uint64_t cycles) {
	uint64_t const parts = (cycles + 31) / 32;
	return parts >= most ? most : parts ? (uint32_t) parts : 1;
}

// The parts of the frame till something may happen that the CPU or its memory would notice, the one it happens in with them (or
// fewer): each counter runs on by itself till then
static uint32_t cmQuiet(const struct GpArm* m) {
	const struct GpArmState* const s = &m->s;
	uint32_t n = SLICES - m->slice;
	if (m->slice <= PICTURE_END && PICTURE_END + 1 - m->slice < n) n = PICTURE_END + 1 - m->slice;
	if (s->jpeg.busy | s->jpeg.scaling) return 1;
	n = sooner(n, (4096 - s->soundPart + 2) / 3);
	n = sooner(n, 96000000 / 2048 - s->rtcPart);
	if (s->ppuBusy) n = sooner(n, s->ppuBusy);
	if ((s->cm.tickControl & 1) && s->cm.tickReload) n = sooner(n, s->cm.tickControl & 4 ? (uint64_t) s->cm.tick + 1 : (uint64_t) s->cm.tick * 2929);
	for (unsigned t = 0; t < 6; t++) {
		uint32_t const c = s->timerControl[t], room = 0x10000 - s->timerCount[t];
		if (!(c & 0x2000)) continue;
		// (one with its flag up already and no interrupt goes round unnoticed; timer E is the DAC's clock)
		if (t != 4 && (c & 0xC000) == 0x8000) continue;
		if ((c & 15) < 2) {
			n = sooner(n, (uint64_t) room * (c & 1 ? 256 : 2) - s->timerPart[t]);
		} else if (timerRate(c)) {
			n = sooner(n, ((uint64_t) room * 96000000 - s->timerPart[t] + timerRate(c) - 1) / timerRate(c));
		}
	}
	return n;
}

// The CPU is about to look at or change the chip: everything else goes on to where it has come. What it does may bring the next
// thing nearer, so it stops at the end of its part of the frame
static void cmCatchUp(struct GpArm* m) {
	int32_t const done = m->ahead - m->left, whole = done > 0 ? (done - 1) / 32 : 0;
	m->ahead = 0;
	if (whole) passed(m, (unsigned) whole);
	m->ahead = 32;
	m->left = 32 - (done - whole * 32);
	m->caughtUp = true;
}

// An FIQ: the core's exception entry, F set too
static void fiqTake(struct GpArm* m) {
	bool const thumb = m->s.cpu.cpsr & PSR_T;
	gparm_stepException(m, MODE_FIQ, 0x1C, m->s.cpu.r[15] - (thumb ? 2 : 4) + 4);
	m->s.cpu.cpsr |= PSR_F;
	m->s.cpu.irqMasked = true;
}

static void cmFrame(struct GpArm* m) {
	while (m->slice < SLICES) {
		m->ahead = m->left = (int32_t) cmQuiet(m) * 32;
		cmRun(m);
		int32_t const all = m->ahead, done = all - m->left;
		m->ahead = 0;
		passed(m, (unsigned) (m->left && done && done / 32 + 1 < all / 32 ? done / 32 + 1 : all / 32));   // (halted: no more in this part)
	}
}

// The ARM926's frame goes by the same way: compiled code while no interrupt is to be taken, or an instruction at a time
static void armFrame(struct GpArm* m) {
	struct GpArmCpu* const cpu = &m->s.cpu;
	while (m->slice < SLICES) {
		m->ahead = m->left = (int32_t) cmQuiet(m) * 32;
		int32_t wait = 0;   // instructions the interpreter is to run before compiled code is worth asking for again
		while (m->left > 0) {
			if (cpu->halted) {
				if (!irqLine(m) && !fiqLine(m)) break;
				cpu->halted = false;
			}
			if (fiqLine(m) && !(cpu->cpsr & PSR_F)) fiqTake(m);
			if (m->jit && wait <= 0 && cpu->irqMasked == !!(cpu->cpsr & PSR_I) && (cpu->irqMasked || !irqLine(m))) {
				wait = plxJitRun(m);
				if (m->left <= 0) break;
			}
			wait--;
			m->left--;
			m->caughtUp = false;
			gparm_stepInstruction(m);
			if (m->caughtUp) {   // (not only to the end of this part: what it did is done, so what comes next is known)
				int32_t const part = m->ahead - m->left;
				m->ahead = (int32_t) cmQuiet(m) * 32;
				m->left = m->ahead - part;
				wait = 0;
			}
		}
		int32_t const all = m->ahead, done = all - m->left;
		m->ahead = 0;
		m->steps += (unsigned) done;
		passed(m, (unsigned) (m->left && done && done / 32 + 1 < all / 32 ? done / 32 + 1 : all / 32));   // (halted: no more in this part)
	}
}

size_t gpArmRunFrame(struct GpArm* m, uint32_t* picture, int16_t* sound, size_t max) {
	if (!m->flashRecalled) nandRecall(m);   // the frontend has put its save there since the unit was made
	static unsigned long long traceFrom = ~0ull, traceTo = 0;
	if (m->debug && traceFrom == ~0ull && getenv("GPARM_TRACE")) {
		traceFrom = strtoull(getenv("GPARM_TRACE"), NULL, 0);
		char const* const n = strchr(getenv("GPARM_TRACE"), ':');
		traceTo = traceFrom + (n ? strtoull(n + 1, NULL, 0) : 1000);
	}
	static uint32_t* hist;
	static int histFrames;
	static uint32_t stopAt = ~0u, stops;   // GPARM_STOP=address: the registers and stack each time it gets there
	if (m->debug && stopAt == ~0u) stopAt = getenv("GPARM_STOP") ? (uint32_t) strtoul(getenv("GPARM_STOP"), NULL, 0) + 4 : 0;
	if (m->debug && !hist && getenv("GPARM_HIST")) hist = calloc(1 << 20, sizeof *hist);
	if (hist && ++histFrames % 30 == 0) {
		fprintf(stderr, "gp: hist");
		for (int k = 0; k < 40; k++) {
			uint32_t best = 0, at = 0;
			for (uint32_t j = 0; j < (1u << 20); j++) if (hist[j] > best) { best = hist[j]; at = j; }
			if (!best) break;
			fprintf(stderr, " %05x0:%u", at, best);
			hist[at] = 0;
		}
		fprintf(stderr, "\n");
		memset(hist, 0, (1u << 20) * sizeof *hist);
	}
	m->sound = sound;
	m->soundFrames = 0;
	m->soundMax = max;
	m->slice = 0;
	if (!m->debug) m->cortex ? cmFrame(m) : armFrame(m);
	while (m->slice < SLICES) {
		for (int k = 0; k < 32; k++) {
			if (m->cortex) {
				if (m->s.irqLines != m->s.cm.sources) cmSources(m);
				if (m->s.cm.look) cmInterrupts(m);
				if (m->s.cpu.halted) break;
				if (m->steps >= traceFrom && m->steps < traceTo) fprintf(stderr, "gp: t %llu %08x %08x r0 %08x r1 %08x r2 %08x r3 %08x sp %08x lr %08x\n", (unsigned long long) m->steps, m->s.cpu.r[15], m->s.cpu.cpsr, m->s.cpu.r[0], m->s.cpu.r[1], m->s.cpu.r[2], m->s.cpu.r[3], m->s.cpu.r[13], m->s.cpu.r[14]);
				if (m->s.cpu.r[15] + 4 == stopAt && stops < 40) {
					stops++;
					logStop(m);
				}
				if (hist) hist[(m->s.cpu.r[15] >> 4) & 0xFFFFF]++;
				cmStep(m);
				m->steps++;
				continue;
			}
			if (m->s.cpu.halted) {
				if (irqLine(m) || fiqLine(m)) m->s.cpu.halted = false;
				else break;
			}
			if (fiqLine(m) && !(m->s.cpu.cpsr & PSR_F)) fiqTake(m);
			if (m->steps >= traceFrom && m->steps < traceTo) fprintf(stderr, "gp: t %llu %08x %08x r0 %08x r1 %08x r2 %08x r3 %08x sp %08x lr %08x\n", (unsigned long long) m->steps, m->s.cpu.r[15], m->s.cpu.cpsr, m->s.cpu.r[0], m->s.cpu.r[1], m->s.cpu.r[2], m->s.cpu.r[3], m->s.cpu.r[13], m->s.cpu.r[14]);
			if (m->s.cpu.r[15] == stopAt && stops < 8) {
				stops++;
				logStop(m);
			}
			if (hist) hist[(m->s.cpu.r[15] >> 4) & 0xFFFFF]++;
			gparm_stepInstruction(m);
			m->steps++;
		}
		passed(m, 1);
	}
	if (m->debug) {
		fprintf(stderr, "gp: frame at %08x cpsr %08x steps %llu\n", m->s.cpu.r[15], m->s.cpu.cpsr, (unsigned long long) m->steps);
		fprintf(stderr, "gp: regs");
		for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", m->s.cpu.r[i]);
		fprintf(stderr, " control %08x ttb %08x\n", m->s.control, m->s.ttb);
	}
	m->frames++;
	if (m->debug && m->frames % 600 == 0) {
		uint32_t top = GPARM_SDRAM;
		while (top && !m->sdram[top - 1]) top--;
		fprintf(stderr, "gp: ram used to %08x\n", top);
	}
	if (m->s.powerKey) m->s.powerKey--;
	if (m->s.powerCut) switchedOn(m);
	if (m->debug) {
		char const* const dump = getenv("GPARM_DUMP");
		char const* const at = getenv("GPARM_DUMP_AT");
		FILE* const f = dump && (!at || m->frames == strtoul(at, NULL, 0)) ? fopen(dump, "wb") : NULL;
		if (f) {
			fwrite(m->sdram, 1, 32 << 20, f);
			fwrite(m->s.iram, 1, GPARM_IRAM, f);
			fwrite(m->s.regAddr, 1, sizeof m->s.regAddr, f);
			fwrite(m->s.regValue, 1, sizeof m->s.regValue, f);
			fwrite(m->s.ppu, 1, sizeof m->s.ppu, f);
			fclose(f);
		}
	}
	if ((m->s.ppu[0x140 / 4] & 0xF1) == 0xC1) gpArmPanelStream(m);
	gpArmPicture(m, picture);
	if (m->turned && m->width <= PLUG_MAX_HEIGHT) {   // a quarter turn to the right, or to the left
		unsigned const w = m->width, h = m->height;
		memcpy(m->turned, picture, (size_t) w * h * sizeof *picture);
		for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++) picture[m->turnLeft ? (w - 1 - x) * h + y : x * h + h - 1 - y] = m->turned[y * w + x];
		m->width = h;
		m->height = w;
	}
	return m->soundFrames;
}

void gpArmLoading(struct GpArm* m, const uint8_t* sdram) { plxJitLoading(m, sdram); }

void gpArmLoaded(struct GpArm* m) {
	cmJitFlush(m);
	// A crafted state's fills and places brought into range
	struct GpArmState* const s = &m->s;
	if (s->spiFill > 7) s->spiFill = 7;
	if (s->tiltFill > 7) s->tiltFill = 7;
	if (s->cm.padRead > 13) s->cm.padRead = 13;
	if (m->nandPool) for (unsigned i = 0; i < GPARM_NAND_BLOCKS; i++) nandPlace(m, i, s->nandSlot[i] > GPARM_NAND_POOL ? 0xFF : s->nandSlot[i]);
	m->flashRecalled = true;
	for (unsigned c = 0; c < 2; c++) if (s->dacFill[c] > 16) s->dacFill[c] = 16;
	if (s->uartFill >= sizeof s->uart) s->uartFill = 0;
	s->sensor.device &= 1;
	s->mouse.bits &= 15;
	s->keyPins.bits &= 15;
	i2cMemLoaded(&s->eeprom);
	i2cMemLoaded(&s->clock);
	i2cMemLoaded(&s->cm.tv);
	i2cMemLoaded(&s->camera);
	if (m->card) sdLoaded(m->card);
	if (s->panel.shownX + s->panel.shownW > GPARM_PANEL || s->panel.shownY + s->panel.shownH > GPARM_PANEL) s->panel.shownW = 0;
	gpArmSoundLoaded(m);
	gparm_stepReset(m);
}
