/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gparm.h"
#include "arm.h"
#include "../plug.h"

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

// The timers run from the bus clock (96 MHz) halved, or divided by 256 when control bit 0 is set; bit
// 13 runs one, bit 14 lets it interrupt, bit 15 is its flag (written 1 to clear). One counts up from
// its preload and, past 0xFFFF, starts again from there and raises its flag.
static void timersRun(struct GpArm* m, uint32_t cycles) {
	struct GpArmState* const s = &m->s;
	for (unsigned t = 0; t < 6; t++) {
		uint32_t const c = s->timerControl[t];
		if (!(c & 0x2000)) continue;
		uint32_t const div = c & 1 ? 256 : 2;
		s->timerPart[t] += cycles;
		uint32_t ticks = s->timerPart[t] / div;
		s->timerPart[t] %= div;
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

// Erases the flash from a, n bytes on, with the write latch set (it then drops)
static void spiErase(struct GpArm* m, uint32_t a, uint32_t n) {
	if (!m->s.spiWel || !m->spi) return;
	a &= ~(n - 1);
	if (a < m->spiSize) memset(m->spi + a, 0xFF, a + n <= m->spiSize ? n : m->spiSize - a);
	m->s.spiWel = false;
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
static void dmaStart(struct GpArm* m, unsigned ch) {
	uint32_t* const st = regAt(m, 0xD03001FC);
	uint32_t* const c = regAt(m, 0xD0300000 + ch * 0x40);
	uint32_t const ctrl = *c;
	uint32_t src = *regAt(m, 0xD0300004 + ch * 0x40), dst = *regAt(m, 0xD0300008 + ch * 0x40);
	uint32_t const count = *regAt(m, 0xD030000C + ch * 0x40);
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
		for (uint32_t i = 0; i < count; i++) {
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
	switch (off) {
	case 0x188: m->s.tvIrqOn = v; tvIrqUpdate(m); break;
	case 0x18C: m->s.tvIrq &= ~v; tvIrqUpdate(m); break;
	case 0x140: *r = v; gpArmPanelControl(m, v); break;
	case 0x1C8: *r = v; ppuDma(m, v); break;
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

// The NAND chip's ID, from the dump's size: 1 Gbit or 2 Gbit, 2048-byte pages
static uint8_t nandId(const struct GpArm* m, unsigned i) {
	static const uint8_t small[6] = { 0x98, 0xF1, 0x80, 0x15, 0x72, 0x16 }, big[6] = { 0x01, 0xDA, 0x90, 0x95, 0x44, 0x00 };
	static const uint8_t huge[6] = { 0xEC, 0xDC, 0x10, 0x95, 0x54, 0x00 };
	uint64_t const pages = m->nandSize / (m->nandPage + m->nandSpare);
	uint8_t const* const id = pages <= 65536 ? small : pages <= 131072 ? big : huge;
	return i < 6 ? id[i] : 0;
}

static uint8_t nandByte(struct GpArm* m) {
	switch (m->s.nandMode) {
	case 1: return nandId(m, m->s.nandCol++);
	case 2: {
		size_t const at = (size_t) m->s.nandRow * (m->nandPage + m->nandSpare) + m->s.nandCol++;
		return at < m->nandSize ? m->nand[at] : 0xFF;
	}
	case 3: return 0xE0;   // ready, not write protected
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
	case 0xE0: m->s.nandCol = lo & 0xFFFF; m->s.nandMode = 2; break;   // random data out
	default: break;
	}
	m->s.nandCmd = c;
}

static uint32_t ioRead(struct GpArm* m, uint32_t a, int size) {
	if ((a & 0xFFFFE000) == 0xD0400000) return gpArmSoundGet(m, a & 0x1FFF);
	if ((a & 0xFFFF8000) == 0xD0500000) {
		uint32_t const v = ppuRead(m, a) >> ((a & 3) * 8);
		if (m->debug && (a & 0x7FFF) < 0x1000) fprintf(stderr, "gp: io read%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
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
		if (a == 0xC0000060 && m->handheld) {   // the keys, low when held: three, and on pin 12 the power key
			v |= 0x1700;
			if (m->buttons & PLUG_A) v &= ~0x100u;
			if (m->buttons & PLUG_B) v &= ~0x200u;
			if (m->buttons & PLUG_X) v &= ~0x400u;
			if ((m->buttons & PLUG_START) || m->s.powerKey) v &= ~0x1000u;
		}
	}
	switch (a) {
	case 0xD0900000: v &= ~1u; break;   // NAND DMA: done at once
	case 0xD0900140: v |= 0x8000; break;   // the NAND chip ready
	case 0xD0900150: v = nandByte(m); break;
	case 0xD0900160: v = 0; break;   // BCH: no errors (the dumps are clean)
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
	case 0xC00A0014: case 0xC00B0014: v = 0x03CC; break;   // SD controllers: no card; every wait ends at once, timed out
	case 0xC00C0004: v = m->s.adcCtrl; break;
	case 0xC00C0008: v = m->s.adcData; break;
	case 0xC00D0008: case 0xC00D0028: v = (v & ~0x8000u) | (m->s.dacFill[(a >> 5) & 1] >= 16 ? 0x8000 : 0); break;
	case 0xC00D002C: v &= ~0x100u; break;   // (the reference is ready: not muted)
	case 0xC0060010: v = 0; break;   // the debug port's status: bit 5, busy sending
	case 0xD0100030: v = m->s.irqMask; break;
	case 0xC008000C: v = (v & ~7u) | m->s.spiFill; break;   // the receive FIFO's fill
	case 0xC0080010:
		v = m->s.spiFill ? m->s.spiFifo[0] : 0xFF;
		if (m->s.spiFill) memmove(m->s.spiFifo, m->s.spiFifo + 1, --m->s.spiFill);
		break;
	default: break;
	}
	if (m->debug) fprintf(stderr, "gp: io read%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
	return v;
}

static void ioWrite(struct GpArm* m, uint32_t a, uint32_t v, int size) {
	if (m->debug && ((a & 0xFFFF8000) != 0xD0500000 || (a & 0x7FFF) < 0x1000)) fprintf(stderr, "gp: io write%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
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
			irqSet(m, timerIrq[t], (m->s.timerControl[t] & 0xC000) == 0xC000);
			break;
		case 0x08: m->s.timerPreload[t] = (uint16_t) v; break;
		case 0x10: m->s.timerCount[t] = v & 0xFFFF; break;
		default: break;
		}
		*r = v;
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
	if (a == 0xD0900000 && (v & 1) && m->nand) {   // NAND DMA: the length's bytes from the chip into memory
		uint32_t const to = *regAt(m, 0xD0900004), n = *regAt(m, 0xD0900008) & 0xFFFF;
		for (uint32_t i = 0; i < n; i++) busWrite(m, to + i, nandByte(m), 1);
		*r = v & ~1u;
		return;
	}
	if (a == 0xC00000A4) {
		if (!(v & 2) && (*r & 2)) m->s.spiCount = 0;   // the flash selected: a new command
		if ((v & 2) && !(*r & 2) && m->s.spiCmd == 0x02 && m->s.spiCount > 4) m->s.spiWel = false;   // a page programmed
		*r = v;
		return;
	}
	*r = v;
	if (a == 0xC0000044 || a == 0xC0000048) gpArmSensorPins(m, *regAt(m, 0xC0000044), *regAt(m, 0xC0000048));
	if (a == 0xC0080008) {   // a byte out of the SPI port, its answer into the FIFO
		uint8_t const in = spiByte(m, (uint8_t) v);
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

// Memory: SDRAM from 0 (32 MB, the most any set uses, mirrored up to 0x10000000), internal RAM at
// 0xF8000000
static uint8_t* memAt(struct GpArm* m, uint32_t a) {
	if (a < 0x10000000) return m->sdram + (a & (GPARM_SDRAM - 1));
	if ((a & 0xFFF00000) == 0xF8000000) return m->s.iram + (a & (GPARM_IRAM - 1));
	return NULL;
}

static uint32_t busRead(struct GpArm* m, uint32_t a, int size) {
	a &= ~(uint32_t) (size - 1);
	uint8_t* const p = memAt(m, a);
	if (!p) return ioRead(m, a, size);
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

#define ARM_V5TE 1
#define ARM_COPROCESSOR 1
#define ARM_CTX struct GpArm*
#define ARM_CPU_TYPE struct GpArmCpu
#define ARM_CPU(m) (&(m)->s.cpu)
#define ARM(name) gparm_##name
#define ARM_READ(m, address, size, seq) busRead(m, address, size)
#define ARM_WRITE(m, address, value, size, seq) busWrite(m, address, value, size)
#define ARM_FETCH(m, address, thumb) busRead(m, address, (thumb) ? 2 : 4)
#define ARM_IDLE(m) ((void) 0)
#define ARM_CODE16(m, address) busRead(m, address, 2)
#define ARM_CODE32(m, address) busRead(m, address, 4)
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

bool gpArmInit(struct GpArm* m, const uint8_t* spi, uint32_t spiSize, const uint8_t* nand, uint32_t nandSize) {
	memset(m, 0, sizeof *m);
	m->sdram = calloc(1, GPARM_SDRAM);
	if (!m->sdram) return false;
	m->spi = spiSize ? malloc(spiSize) : NULL;
	if (m->spi) memcpy(m->spi, spi, spiSize);
	m->spiSize = m->spi ? spiSize : 0;
	m->nand = nand;
	m->nandSize = nandSize;
	// 2048-byte pages with 64 or 128 spare bytes: whichever makes a power of two of pages
	m->nandPage = 2048;
	m->nandSpare = 64;
	if (nandSize % 2176 == 0 && !((nandSize / 2176) & (nandSize / 2176 - 1))) m->nandSpare = 128;
	m->debug = getenv("GPARM_DEBUG") != NULL;
	m->width = 320;
	m->height = 240;
	for (unsigned i = 0; i < 8; i++) m->adc[i] = 0xFFC0;   // no key down
	return true;
}

void gpArmFree(struct GpArm* m) {
	free(m->sdram);
	free(m->spi);
	m->sdram = NULL;
}

// The boot ROM's work, as the boot code finds it: an SPI flash's program, after its 128-byte header,
// in SDRAM at 0, and the CPU in supervisor mode at 0
void gpArmReset(struct GpArm* m) {
	memset(&m->s, 0, sizeof m->s);
	memset(m->sdram, 0, GPARM_SDRAM);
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
	} else if (m->nand) {
		// A NAND board: the first block of the first 64 to begin with the ARM vectors (ldr pc, [pc, #24]),
		// the first stage, copied without its spare bytes to 0 as the boot ROM would; the stage reads the
		// rest itself. Two blocks, as the copies are spaced on some boards
		unsigned const stride = m->nandPage + m->nandSpare, block = 64 * stride;
		for (unsigned b = 0; b < 64 && (b + 1) * block <= m->nandSize; b++) {
			uint8_t const* const p = m->nand + b * block;
			if (!(p[0] == 0x18 && p[1] == 0xF0 && p[2] == 0x9F && p[3] == 0xE5 && p[16] == 0x18)) continue;
			for (unsigned pg = 0; pg < 128 && (size_t) b * block + (pg + 1) * stride <= m->nandSize; pg++)
				memcpy(m->sdram + pg * m->nandPage, p + pg * stride, m->nandPage);
			if (m->debug) fprintf(stderr, "gp: nand first stage at block %u\n", b);
			break;
		}
	}
	struct GpArmCpu* const c = &m->s.cpu;
	c->mode = MODE_SUPERVISOR;
	c->cpsr = MODE_SUPERVISOR | PSR_I | PSR_F;
	c->r[15] = start + 4;
	gpArmSoundReset(m);
	gpArmSensorReset(m);
	gparm_stepReset(m);
}

void gpArmButtons(struct GpArm* m, uint16_t buttons) {
	m->buttons = buttons;
}

size_t gpArmRunFrame(struct GpArm* m, uint32_t* picture, int16_t* sound, size_t max) {
	static unsigned long long traceFrom = ~0ull, traceTo = 0;
	if (m->debug && traceFrom == ~0ull && getenv("GPARM_TRACE")) {
		traceFrom = strtoull(getenv("GPARM_TRACE"), NULL, 0);
		char const* const n = strchr(getenv("GPARM_TRACE"), ':');
		traceTo = traceFrom + (n ? strtoull(n + 1, NULL, 0) : 1000);
	}
	static uint32_t* hist;
	static int histFrames;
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
	// A frame of a 96 MHz bus at 60 frames a second, taking an instruction as two bus cycles (the
	// CPU at twice the bus clock, an instruction a CPU cycle)
	for (int i = 0; i < 1600000 / 32; i++) {
		for (int k = 0; k < 32; k++) {
			if (m->s.cpu.halted) {
				if (irqLine(m) || fiqLine(m)) m->s.cpu.halted = false;
				else break;
			}
			if (fiqLine(m) && !(m->s.cpu.cpsr & PSR_F)) {   // an FIQ: the core's exception entry, F set too
				bool const thumb = m->s.cpu.cpsr & PSR_T;
				gparm_stepException(m, MODE_FIQ, 0x1C, m->s.cpu.r[15] - (thumb ? 2 : 4) + 4);
				m->s.cpu.cpsr |= PSR_F;
				m->s.cpu.irqMasked = true;
			}
			if (m->steps >= traceFrom && m->steps < traceTo) fprintf(stderr, "gp: t %llu %08x %08x r0 %08x r1 %08x r2 %08x r3 %08x sp %08x lr %08x\n", (unsigned long long) m->steps, m->s.cpu.r[15], m->s.cpu.cpsr, m->s.cpu.r[0], m->s.cpu.r[1], m->s.cpu.r[2], m->s.cpu.r[3], m->s.cpu.r[13], m->s.cpu.r[14]);
			if (hist) hist[(m->s.cpu.r[15] >> 4) & 0xFFFFF]++;
			gparm_stepInstruction(m);
			m->steps++;
		}
		timersRun(m, 32);
		if (m->s.timerOverflows[4] != m->s.dacTicks) dacRun(m);
		m->s.soundPart += 32 * 3;
		if (m->s.soundPart >= 4096) {   // the sound unit's sample, 70312.5 a second
			m->s.soundPart -= 4096;
			m->s.dacStereo = *regAt(m, 0xC00D0020) & 0x2000;
			gpArmSoundSample(m);
			fiqUpdate(m);
		}
		if (m->s.ppuBusy) {   // the frame drawn: the picture unit's frame end (interrupt 0)
			m->s.ppuBusy = m->s.ppuBusy > 32 ? m->s.ppuBusy - 32 : 0;
			if (!m->s.ppuBusy) {
				m->s.tvIrq |= 1;
				tvIrqUpdate(m);
			}
		}
		// 525 lines a frame: the TV's and the panel's blanking (interrupts 11 and 13) at the first line
		// past the picture, and in line mode the picture unit's frame end with them
		uint32_t const line = (uint32_t) i * 525 / (1600000 / 32);
		if (line != m->s.line) {
			m->s.line = line;
			if (line == 480) {
				m->s.tvIrq |= 0x2800 | (m->s.ppu[0x1FC / 4] & 0x80 ? 0 : 1);
				tvIrqUpdate(m);
			}
		}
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
	return m->soundFrames;
}

void gpArmLoaded(struct GpArm* m) {
	// A crafted state's fills and places brought into range
	struct GpArmState* const s = &m->s;
	if (s->spiFill > 7) s->spiFill = 7;
	for (unsigned c = 0; c < 2; c++) if (s->dacFill[c] > 16) s->dacFill[c] = 16;
	if (s->uartFill >= sizeof s->uart) s->uartFill = 0;
	s->sensor.device &= 1;
	if (s->panel.shownX + s->panel.shownW > GPARM_PANEL || s->panel.shownY + s->panel.shownH > GPARM_PANEL) s->panel.shownW = 0;
	gpArmSoundLoaded(m);
	gparm_stepReset(m);
}
