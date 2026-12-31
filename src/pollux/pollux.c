/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "pollux.h"
#include "jit-internal.h"

#include "../../arqulators/cpu/arm/arm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { IRQ_DISPLAY = 0, IRQ_DMA = 3, IRQ_TIMER0 = 4, IRQ_SERIAL = 10, IRQ_PINS = 13, IRQ_SOUND = 24, IRQ_CONVERTER = 25, IRQ_I2C = 32 };

static uint32_t* regAt(struct Plx* m, uint32_t a) {
	return &m->s.reg[(a & 0x1FFFF) >> 2];
}

static bool logged(const struct Plx* m, uint32_t a) {
	static uint8_t seen[1 << 16];
	static int few = -1;
	if (!m->debug) return false;
	if (few < 0) few = getenv("PLX_FEW") ? atoi(getenv("PLX_FEW")) : 1;
	uint8_t* const at = &seen[(a * 2654435761u ^ m->s.cpu.r[15] * 40503u) >> 8 & 0xFFFF];
	return *at < few && ++*at;
}


// The NAND flash: the machine's own chip, and a cartridge's after it, which a bit of the controller chooses
static bool nandCart(const struct Plx* m) {
	return m->s.reg[0x15874 / 4] & 1;
}

// The flash as it reads: the dump, with the pages written over it

static const uint8_t erased[PLX_PAGE] = { [0 ... PLX_PAGE - 1] = 0xFF };

static uint8_t const* pageRead(const struct Plx* m, uint32_t page) {
	unsigned const at = m->flash->map[page];
	if (at) return at == 1 ? erased : m->flash->pool[at - 2];
	return page < PLX_BLOCKS * 64 ? m->nand + (size_t) page * PLX_PAGE : m->cart + (size_t) (page - PLX_BLOCKS * 64) * PLX_PAGE;
}

static uint8_t* pageWritable(struct Plx* m, uint32_t page) {
	struct PlxFlash* const f = m->flash;
	if (f->map[page] < 2) {
		unsigned at = m->nextPage, left = PLX_POOL;
		while (left && m->taken[at]) at = (at + 1) % PLX_POOL, left--;
		if (!left) return NULL;
		memcpy(f->pool[at], pageRead(m, page), PLX_PAGE);
		m->taken[at] = true;
		m->nextPage = (at + 1) % PLX_POOL;
		f->map[page] = (uint16_t) (at + 2);
	}
	return f->pool[f->map[page] - 2];
}

static void pagesErase(struct Plx* m, uint32_t page, unsigned n) {
	for (; n--; page++) {
		if (m->flash->map[page] > 1) m->taken[m->flash->map[page] - 2] = false;
		m->flash->map[page] = 1;
	}
}

// A save file or state brings the flash from outside: one that isn't ours is dropped, and a page two places claim goes to the first
static void flashCheck(struct Plx* m) {
	enum { MARK = 0x31584C50 };   // "PLX1"
	struct PlxFlash* const f = m->flash;
	if (f->mark != MARK) memset(f->map, 0, sizeof f->map);
	f->mark = MARK;
	// The console notes that it is on, and takes it off when switched off with its button; one that finds the note at power-on checks
	// its disk, and with the least thing amiss asks for a computer to repair it and does nothing more. An emulator is mostly just
	// closed, so those notes (the second partition, which has nothing else) are as dumped at every power-on
	if (m->powerOn) memset(f->map + 64, 0, (512 - 64) * sizeof *f->map);
	m->powerOn = false;
	memset(m->taken, 0, sizeof m->taken);
	m->nextPage = 0;
	for (unsigned i = 0; i < PLX_PAGES; i++) {
		unsigned const at = f->map[i];
		if (at < 2) continue;
		if (at - 2 >= PLX_POOL || m->taken[at - 2]) f->map[i] = 0;
		else m->taken[at - 2] = true;
	}
	m->flashSeen = true;
}

static uint32_t nandRowNow(const struct Plx* m) {
	return (m->s.nandAddr[2] | m->s.nandAddr[3] << 8 | (uint32_t) m->s.nandAddr[4] << 16) & (PLX_BLOCKS * 64 - 1);
}

// A cartridge is an older kind of chip: pages of 512 bytes and 16 more, 32 to a block
static uint32_t cartRowNow(const struct Plx* m) {
	return (m->s.nandAddr[1] | m->s.nandAddr[2] << 8 | (uint32_t) m->s.nandAddr[3] << 16) & (PLX_CART_BLOCKS * 256 - 1);
}

static uint8_t cartRead(struct Plx* m) {
	static const uint8_t id[4] = { 0xEC, 0x76, 0xA5, 0xC0 };
	struct PlxState* const s = &m->s;
	if (!m->cart) return 0xFF;
	if (s->nandCmd == 0x70) return 0xC0;
	if (s->nandCmd == 0x90) return s->nandAt < 4 ? id[s->nandAt++] : 0;
	uint32_t const at = cartRowNow(m) * PLX_CART_PAGE + s->nandAt++;
	return at < PLX_CART_BLOCKS * PLX_BLOCK ? pageRead(m, PLX_BLOCKS * 64 + at / PLX_PAGE)[at % PLX_PAGE] : 0xFF;
}

static void cartCommand(struct Plx* m, uint8_t v) {
	struct PlxState* const s = &m->s;
	if (!m->cart) return;
	switch (v) {
	case 0x00: case 0x01: case 0x50: s->cartPart = v == 0x50 ? 512 : v * 256; s->nandFill = 0; break;
	case 0x60: s->nandFill = 1; break;
	case 0x80: s->nandFill = 0; memset(s->nandPage, 0xFF, sizeof s->nandPage); break;
	case 0x90: s->nandFill = 0; s->nandAt = 0; break;
	case 0x10: case 0xD0: {
		uint32_t const at = (v == 0x10 ? cartRowNow(m) : cartRowNow(m) & ~31u) * PLX_CART_PAGE;
		uint32_t const page = PLX_BLOCKS * 64 + at / PLX_PAGE;   // four of its pages to one of the console's
		if (m->debug) fprintf(stderr, "plx: cartridge %s %06x\n", v == 0x10 ? "write" : "erase", at);
		if (v == 0xD0) { pagesErase(m, page, 32 * PLX_CART_PAGE / PLX_PAGE); break; }
		uint8_t* const p = pageWritable(m, page);
		if (p) for (unsigned i = 0; i < PLX_CART_PAGE; i++) p[at % PLX_PAGE + i] &= s->nandPage[i];
		break;
	}
	default: break;
	}
	s->nandCmd = v;
}

static void cartAddress(struct Plx* m, uint8_t v) {
	struct PlxState* const s = &m->s;
	if (s->nandFill < 4) s->nandAddr[s->nandFill++] = v;
	if (s->nandCmd != 0x90) s->nandAt = s->nandAddr[0] + s->cartPart;
}

static uint8_t nandRead(struct Plx* m) {
	static const uint8_t id[5] = { 0x2C, 0xDA, 0x80, 0x15, 0x50 };
	struct PlxState* const s = &m->s;
	if (nandCart(m)) return cartRead(m);
	if (s->nandCmd == 0x70) return 0xE0;   // ready, not protected
	if (s->nandCmd == 0x90) return s->nandAt < 5 ? id[s->nandAt++] : 0;
	uint32_t const col = s->nandAt++;
	return col < PLX_PAGE ? pageRead(m, nandRowNow(m))[col] : 0xFF;
}

static void nandCommand(struct Plx* m, uint8_t v) {
	struct PlxState* const s = &m->s;
	uint32_t const col = (s->nandAddr[0] | s->nandAddr[1] << 8) & 0xFFF;
	if (nandCart(m)) { cartCommand(m, v); return; }
	switch (v) {
	case 0x30: case 0xE0: s->nandAt = col; break;
	case 0x00: case 0x05: case 0x85: s->nandFill = 0; break;
	case 0x60: s->nandFill = 2; break;   // a block's row alone
	case 0x80: s->nandFill = 0; memset(s->nandPage, 0xFF, sizeof s->nandPage); break;
	case 0x90: s->nandFill = 0; s->nandAt = 0; break;
	case 0x10: case 0xD0: {
		uint32_t const row = nandRowNow(m);
		if (m->debug) fprintf(stderr, "plx: flash %s %05x\n", v == 0x10 ? "write" : "erase", row);
		if (v == 0xD0) { pagesErase(m, row & ~63u, 64); break; }
		uint8_t* const p = pageWritable(m, row);
		if (p) for (unsigned i = 0; i < PLX_PAGE; i++) p[i] &= s->nandPage[i];
		break;
	}
	default: break;
	}
	s->nandCmd = v;
}

static void nandAddress(struct Plx* m, uint8_t v) {
	struct PlxState* const s = &m->s;
	if (nandCart(m)) { cartAddress(m, v); return; }
	if (s->nandFill < 5) s->nandAddr[s->nandFill++] = v;
	if (s->nandCmd == 0x80 || s->nandCmd == 0x85) s->nandAt = (s->nandAddr[0] | s->nandAddr[1] << 8) & 0xFFF;
}

// The registers

// The pins: the buttons are on port C, low when pressed, and A18 is low with a cartridge in
static uint32_t pinsIn(const struct Plx* m, unsigned port) {
	return port == 2 ? ~(m->keys & 0x3F9F) & ~(m->keys & PLX_POWER ? 0u : 1u << 20) : port == 0 && m->cart ? ~(1u << 18) : 0xFFFFFFFF;
}

static uint32_t ioRead(struct Plx* m, uint32_t a, int size) {
	if ((a & 0xEFFFFFFF) == 0xAC000000 || a == 0xAC000000) {
		uint32_t v = 0;
		for (int i = 0; i < size; i++) v |= (uint32_t) nandRead(m) << 8 * i;
		return v;
	}
	if (a >> 17 != 0xC0000000 >> 17) {
		if (logged(m, a)) fprintf(stderr, "plx: read%d %08x at %08x\n", size * 8, a, m->s.cpu.r[15]);
		return 0;
	}
	struct PlxState* const s = &m->s;
	uint32_t v = *regAt(m, a);
	uint32_t const w = a & 0x1FFFC;
	switch (w) {
	case 0x00820: v = (uint32_t) s->irqLines & ~*regAt(m, 0x810); break;
	case 0x00824: v = (uint32_t) (s->irqLines >> 32) & ~*regAt(m, 0x814); break;
	case 0x05000: v &= ~1u; break;             // the converter: done
	case 0x05004: v = 0x3C0; break;            // the battery: full
	case 0x07804:   // SPI: sent, and whether no word has come in: the panel's number, always
		v = (v & 0xFFF80000) | 0x40000 | (s->spiIn ? 0 : 0x10000);
		if (!(a & 2)) s->spiIn = false, v = (v & 0xFFFF0000) | 0x96;
		break;
	case 0x0F07C: v &= ~0x8000u; break;        // the clocks: changed
	case 0x1A014: v = 0x08BF0000; break;       // the 3D unit: idle
	case 0x19018: v = (v & ~0x3C00u) | 7u << 10; break;   // the kind of cartridge: a game
	case 0x15874: v |= 0x200; break;           // the flash: ready
	case 0x1588C: v = 2; break;                // its error check: done, nothing wrong
	case 0x16008: v = 0x6 | (m->typed && *m->typed) | (v & ~0xFFFFu); break;   // the serial port: sent
	case 0x16010:   // what's typed on the serial port (tests)
		if (a & 2 && m->typed && *m->typed) v = (v & 0xFFFF) | (uint32_t) (uint8_t) *m->typed++ << 16;
		break;
	case 0x1600C: v = m->typed && *m->typed; break;
	default:
		if (w < 0x400) {
			struct PlxDma const* const d = &s->dma[w >> 7];
			if ((w & 0x7F) == 0x0C) v = (v & ~0x90000u) | (d->jobs ? 0x10000 : 0);
			if ((w & 0x7F) == 0x2C) v = 4 - (d->jobs ? d->jobs - 1 : 0);   // the queue's free places
		}
		if (w >= 0x01800 && w < 0x01A80 && (w & 0x7F) == 0) v = s->timerCount[(w - 0x1800) >> 7];
		if (w >= 0x0A000 && w < 0x0A0C0 && (w & 0x3F) == 0x18) v = pinsIn(m, (w - 0xA000) >> 6);
		break;
	}
	v >>= (a & 3) * 8;
	if (size < 4) v &= size == 2 ? 0xFFFF : 0xFF;
	if (logged(m, a)) fprintf(stderr, "plx: read%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
	return v;
}

static void irqRaise(struct Plx* m, unsigned n) {
	m->s.irqLines |= 1ull << n;
}

// Pins that ask for the processor: when low or high, or as they fall or rise
static void pinsCheck(struct Plx* m) {
	bool asks = false;
	for (unsigned port = 0; port < 3; port++) {
		uint32_t* const r = regAt(m, 0xA000 + port * 0x40);
		uint32_t const in = pinsIn(m, port), was = m->s.pins[port];
		m->s.pins[port] = in;
		for (unsigned i = 0; i < 32; i++) {
			if (!(r[4] >> i & 1)) continue;
			bool const now = in >> i & 1, before = was >> i & 1;
			unsigned const how = r[2 + (i >> 4)] >> (i & 15) * 2 & 3;
			if (how == 0 ? !now : how == 1 ? now : how == 2 ? before && !now : !before && now) r[5] |= 1u << i;
		}
		asks |= r[5] & r[4];
	}
	if (asks) irqRaise(m, IRQ_PINS);
}

static void dmaDone(struct Plx* m, unsigned c) {
	struct PlxDma* const d = &m->s.dma[c];
	memmove(d->job[0], d->job[1], sizeof d->job[0] * 4);
	d->jobs--;
	uint32_t* const mode = regAt(m, 0x80 * c + 0xC);
	*mode |= 0x20000;
	if (*mode & 0x40000) irqRaise(m, IRQ_DMA);
}

// A transfer given: to the sound unit it goes at the sound's pace, between memory at once
static void dmaStart(struct Plx* m, unsigned c, uint32_t const* r) {
	struct PlxDma* const d = &m->s.dma[c];
	if (d->jobs == 5) return;
	uint32_t* const j = d->job[d->jobs++];
	j[0] = r[0];
	j[1] = r[1];
	j[2] = (r[2] & 0xFFFF) + 1;
	j[3] = r[3];
	if (m->debug && m->frames < 1500) fprintf(stderr, "plx: dma %u from %08x to %08x, %u bytes, as %04x, mode %08x\n", c, j[0], j[1], j[2], r[2] >> 16, j[3]);
	if (j[0] < PLX_RAM && j[1] < PLX_RAM && j[0] + j[2] <= PLX_RAM && j[1] + j[2] <= PLX_RAM) {
		memmove(m->ram + j[1], m->ram + j[0], j[2]);
		plxWrote(m, j[1], j[2]);
		dmaDone(m, c);
	}
}

// So many sound frames go by
static void soundRun(struct Plx* m, unsigned frames) {
	unsigned c = 0;
	while (c < 8 && !(m->s.dma[c].jobs && m->s.dma[c].job[0][1] >> 12 == 0xC000D)) c++;
	for (; frames; frames--) {
		int16_t v[2] = { 0, 0 };
		if (c < 8 && m->s.dma[c].jobs) {
			uint32_t* const j = m->s.dma[c].job[0];
			if (j[0] + 4 <= PLX_RAM) memcpy(v, m->ram + j[0], 4);
			j[0] += 4;
			if (j[2] <= 4) dmaDone(m, c);
			else j[2] -= 4;
		}
		if (m->sounds < 2048) memcpy(m->sound + 2 * m->sounds++, v, 4);
	}
}

// The sound chip's registers over I2C (at 4A, like Cirrus' CS43L22): a register's number, then its bytes
static void i2cStep(struct Plx* m) {
	struct PlxState* const s = &m->s;
	uint32_t* const r = regAt(m, 0xE000);
	if (!(r[1] & 0x20)) {   // a stop
		s->i2cAt = 0;
		return;
	}
	bool const sends = r[1] & 0x40;
	r[1] &= ~1u;
	if (!s->i2cAt || (s->i2cFrom && sends)) {
		s->i2cAt = 1;
		s->i2cFrom = !sends;
		s->i2cHere = (r[3] & 0xFE) == 0x94;
		if (s->i2cHere && !sends) r[3] = r[3];
	} else if (s->i2cHere && sends) {
		if (s->i2cAt == 1) s->i2cReg = r[3] & 0x7F, s->i2cAt = 2;
		else s->codec[s->i2cReg++ & 0x7F] = (uint8_t) r[3];
	} else if (s->i2cHere) r[3] = s->codec[s->i2cReg++ & 0x7F];
	if (!s->i2cHere) r[1] |= 1;   // nobody answers
	r[9] |= 1;
	irqRaise(m, IRQ_I2C);
}

static void irqEnd(struct Plx* m, unsigned n) {
	m->s.irqLines &= ~(1ull << n);
}

static void ioWrite(struct Plx* m, uint32_t a, uint32_t v, int size) {
	if (a >> 28 == 0xA) {
		for (int i = 0; i < size; i++, v >>= 8) {
			unsigned const at = a & 0x1F;
			if (at >= 0x18) nandAddress(m, (uint8_t) v);
			else if (at >= 0x10) { nandCommand(m, (uint8_t) v); break; }
			else if (m->s.nandAt < PLX_PAGE) m->s.nandPage[m->s.nandAt++] = (uint8_t) v;
		}
		return;
	}
	if (a >> 17 != 0xC0000000 >> 17) {
		if (logged(m, a)) fprintf(stderr, "plx: write%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
		return;
	}
	if (logged(m, a)) fprintf(stderr, "plx: write%d %08x = %08x at %08x\n", size * 8, a, v, m->s.cpu.r[15]);
	struct PlxState* const s = &m->s;
	uint32_t* const r = regAt(m, a);
	if (size < 4) {
		uint32_t const mask = (size == 2 ? 0xFFFFu : 0xFFu) << (a & 3) * 8;
		v = (*r & ~mask) | (v << (a & 3) * 8 & mask);
	}
	uint32_t const was = *r;
	*r = v;
	uint32_t const w = a & 0x1FFFC;
	switch (w) {
	case 0x1A004: *regAt(m, 0x1A010) = v; break;   // the 3D unit's queue: from its start
	case 0x1A000: case 0x1A00C: plx3dRun(m); break;
	case 0x00820:
		s->irqLines &= ~(uint64_t) v;
		if (v >> IRQ_PINS & 1) pinsCheck(m);
		break;
	case 0x00824: s->irqLines &= ~((uint64_t) v << 32); break;
	case 0x07804: if (!(a & 2)) s->spiIn = true; break;
	case 0x05000:
		if (v & 1) {
			*regAt(m, 0x500C) |= 1;
			if (*regAt(m, 0x5008) & 1) irqRaise(m, IRQ_CONVERTER);
		}
		break;
	case 0x0500C: *r = was & ~v; break;
	case 0x0E024:
		*r = was & ~(v & 1);
		if (v & 2) i2cStep(m);
		break;
	case 0x16018: *r = (v & 0xFFFFFFF0) | (was & ~v & 0xF); break;
	case 0x16010: if (m->debug && !(a & 3)) fputc((int) (v & 0xFF), stderr); break;   // the console
	default:
		if (w >= 0x0A000 && w < 0x0A0C0) {
			if ((w & 0x3F) == 0x14) *r = was & ~v;
			pinsCheck(m);
		}
		if (w >= 0x1A000 && w < 0x1C000) plx3dWritten(m, (w - 0x1A000) >> 2);
		if (w < 0x400 && ((w & 0x7F) == 0x0C || (w & 0x7F) == 0x1C)) {
			unsigned const c = w >> 7;
			uint32_t* const mode = regAt(m, 0x80 * c + 0xC);
			if (w & 0x10) *mode |= v & 0x40000;
			else *mode = (v & ~0x20000u) | (was & ~v & 0x20000);
			if (v & 0x100000) s->dma[c].jobs = 0;
			if (v & 0x80000) dmaStart(m, c, r - 3);
		}
		if (w >= 0x01800 && w < 0x01A80) {
			unsigned const t = (w - 0x1800) >> 7;
			if ((w & 0x7F) == 0) s->timerCount[t] = v;
			if ((w & 0x7F) == 8 && v & 0x20) *r &= ~0x20u, irqEnd(m, IRQ_TIMER0 + t);   // its interrupt, seen to
		}
		break;
	}
}

// The memory unit

// The RAM is also at 20000000 for pictures: rows of 4096 bytes there, which lie in tiles of 64 bytes by 32 rows
static uint8_t* ramAt(struct Plx* m, uint32_t phys) {
	if (phys & 0x20000000) phys = (phys & 0xDFC00000) | (phys & 0x3E0000) | (phys & 0xFC0) << 5 | (phys >> 6 & 0x7C0) | (phys & 63);
	return phys < PLX_RAM ? m->ram + phys : NULL;
}

// (Compiled code compares a page and the low bits an address of a word must not have, so no 1, 2 or 3)
enum { NO_PAGE = 0xFFF };

static void forgetSet(struct Plx* m, struct PlxPages* set) {
	struct PlxPage* const pages = &set->page[0][0][0];
	if (set->takenCount <= PLX_TAKEN) {
		for (unsigned i = 0; i < set->takenCount; i++) pages[set->taken[i]].tag = NO_PAGE;
	} else {
		for (unsigned i = 0; i < 4 * PLX_JIT_PAGES; i++) pages[i].tag = NO_PAGE;
	}
	set->takenCount = 0;
	set->domains = m->s.dac;
}

static void runForget(struct Plx* m) {
	m->runPage = 1;
	m->runHost = NULL;
}

// Every page may be elsewhere
static void tlbClear(struct Plx* m) {
	memset(m->tlb, 0, sizeof m->tlb);
	runForget(m);
	for (unsigned i = 0; i < PLX_PAGE_SETS; i++) forgetSet(m, &m->pageSets[i]);
	m->pages = &m->pageSets[0];
	plxJitRemap(m);
}

// One page may be
static void tlbForget(struct Plx* m, uint32_t va) {
	unsigned const at = va >> 12 & (PLX_TLB - 1), jitAt = va >> 12 & (PLX_JIT_PAGES - 1);
	for (unsigned i = 0; i < 4; i++) {
		m->tlb[i >> 1][i & 1][at].tag = 0;
		for (unsigned k = 0; k < PLX_PAGE_SETS; k++) m->pageSets[k].page[i >> 1][i & 1][jitAt].tag = NO_PAGE;
	}
	runForget(m);
	plxJitRemapPage(m, va);
}

// The domains' rights changed: the pages last used with them so, or a set for them
static void domainsChanged(struct Plx* m) {
	memset(m->tlb, 0, sizeof m->tlb);
	runForget(m);
	for (unsigned i = 0; i < PLX_PAGE_SETS; i++) {
		if (m->pageSets[i].domains == m->s.dac) {
			m->pages = &m->pageSets[i];
			return;
		}
	}
	m->nextSet = (m->nextSet + 1) % PLX_PAGE_SETS;
	m->pages = &m->pageSets[m->nextSet];
	forgetSet(m, m->pages);
}

void plxWrote(struct Plx* m, size_t at, size_t n) {
	if (!m->codePages) return;
	for (size_t end = at + n; at < end;) {
		size_t const next = (at | 0xFFF) + 1, to = next < end ? next : end;
		if (m->codePages[at >> 12]) plxJitWrote(m, (uint32_t) at, (uint32_t) (to - at));
		at = to;
	}
}

static uint32_t ramWord(struct Plx* m, uint32_t phys) {
	uint32_t v = 0;
	uint8_t const* const p = ramAt(m, phys & ~3u);
	if (p) memcpy(&v, p, 4);
	return v;
}

// Where a virtual address lies, and 0, or the fault's status
static uint32_t translate(struct Plx* m, uint32_t va, bool user, bool write, uint32_t* phys) {
	struct PlxState const* const s = &m->s;
	if (!(s->control & 1)) {
		*phys = va;
		return 0;
	}
	uint32_t const first = ramWord(m, (s->ttb & ~0x3FFFu) | (va >> 20) << 2), domain = first >> 5 & 15;
	uint32_t const access = s->dac >> domain * 2 & 3;
	uint32_t ap;
	bool section = false;
	switch (first & 3) {
	case 0: return 5;
	case 2:
		section = true;
		*phys = (first & 0xFFF00000) | (va & 0xFFFFF);
		ap = first >> 10 & 3;
		break;
	default: {
		uint32_t const second = (first & 3) == 1 ? ramWord(m, (first & ~0x3FFu) | (va >> 12 & 0xFF) << 2) : ramWord(m, (first & ~0xFFFu) | (va >> 10 & 0x3FF) << 2);
		switch (second & 3) {
		case 0: return 7 | domain << 4;
		case 1: *phys = (second & 0xFFFF0000) | (va & 0xFFFF); ap = second >> (4 + (va >> 14 & 3) * 2) & 3; break;
		case 2: *phys = (second & 0xFFFFF000) | (va & 0xFFF); ap = second >> (4 + (va >> 10 & 3) * 2) & 3; break;
		default: *phys = (second & 0xFFFFFC00) | (va & 0x3FF); ap = second >> 4 & 3; break;
		}
	}
	}
	if (!(access & 1)) return (section ? 9 : 11) | domain << 4;
	if (access == 3) return 0;
	bool ok;
	if (ap == 0) ok = !write && ((s->control >> 9 & 1) || ((s->control >> 8 & 1) && !user));
	else ok = !user || ap == 3 || (ap == 2 && !write);
	return ok ? 0 : (section ? 13 : 15) | domain << 4;
}

static struct PlxTlb* lookup(struct Plx* m, uint32_t va, bool user, bool write, uint32_t* status) {
	struct PlxTlb* const t = &m->tlb[user][write][va >> 12 & (PLX_TLB - 1)];
	uint32_t const tag = (va & ~0xFFFu) | 1;
	*status = 0;
	if (__builtin_expect(t->tag == tag, 1)) return t;
	uint32_t phys;
	if ((*status = translate(m, va, user, write, &phys))) return NULL;
	t->tag = tag;
	t->phys = phys & ~0xFFFu;
	t->host = phys & 0x20000000 ? NULL : ramAt(m, t->phys);   // (a tiled page isn't in one piece)
	return t;
}

static bool asUser(const struct Plx* m) {
	// (LDRT and STRT go as a user's whatever the mode)
	return (m->s.cpu.cpsr & 0x1F) == MODE_USER || ((m->op & 0x0D200000) == 0x04200000 && !(m->s.cpu.cpsr & PSR_T));
}

static void dataFault(struct Plx* m, uint32_t va, uint32_t status) {
	m->s.dfsr = status;
	m->s.far = va;
	longjmp(m->fault, 1);
}

static uint32_t physRead(struct Plx* m, uint8_t const* p, uint32_t phys, int size) {
	if (!p && !(phys >> 30) && phys & 0x20000000) p = ramAt(m, phys);
	if (!p) return ioRead(m, phys, size);
	if (size == 4) {
		uint32_t v;
		memcpy(&v, p, 4);
		return v;
	}
	return size == 2 ? (uint32_t) (p[0] | p[1] << 8) : *p;
}

static uint32_t busRead(struct Plx* m, uint32_t a, int size) {
	uint32_t status;
	uint32_t const at = a & ~(uint32_t) (size - 1);
	struct PlxTlb const* const t = lookup(m, a, asUser(m), false, &status);
	if (!t) dataFault(m, a, status);
	uint32_t const v = physRead(m, t->host ? t->host + (at & 0xFFF) : NULL, t->phys | (at & 0xFFF), size);
	unsigned const by = size == 4 ? (a & 3) * 8 : 0;
	return by ? v >> by | v << (32 - by) : v;
}

static void busWrite(struct Plx* m, uint32_t a, uint32_t v, int size) {
	uint32_t status;
	struct PlxTlb const* const t = lookup(m, a, asUser(m), true, &status);
	if (!t) dataFault(m, a, status);
	a &= ~(uint32_t) (size - 1);
	if (t->host) {
		memcpy(t->host + (a & 0xFFF), &v, (size_t) size);
		plxWrote(m, t->phys | (a & 0xFFF), (size_t) size);
	} else {
		uint32_t const phys = t->phys | (a & 0xFFF);
		uint8_t* const p = !(phys >> 30) && phys & 0x20000000 ? ramAt(m, phys) : NULL;
		if (p) {
			memcpy(p, &v, (size_t) size);
			plxWrote(m, (size_t) (p - m->ram), (size_t) size);
		} else ioWrite(m, phys, v, size);
	}
}

// Code fetched ahead: one that can't be is only a fault once it's to run
static uint32_t codeRead(struct Plx* m, uint32_t a, int size) {
	uint32_t status;
	a &= ~(uint32_t) (size - 1);
	if (__builtin_expect((a & ~0xFFFu) == (m->runPage & ~0xFFFu) && m->runHost, 1)) return size == 4 ? *(uint32_t const*) (void const*) (m->runHost + (a & 0xFFF)) : *(uint16_t const*) (void const*) (m->runHost + (a & 0xFFF));
	struct PlxTlb const* const t = lookup(m, a, (m->s.cpu.cpsr & 0x1F) == MODE_USER, false, &status);
	return t ? physRead(m, t->host ? t->host + (a & 0xFFF) : NULL, t->phys | (a & 0xFFF), size) : 0;
}

static void runCheck(struct Plx* m, uint32_t pc) {
	bool const user = (m->s.cpu.cpsr & 0x1F) == MODE_USER;
	uint32_t const page = (pc & ~0xFFFu) | (user ? 2 : 0);
	if (__builtin_expect(page == m->runPage, 1)) return;
	uint32_t status;
	struct PlxTlb const* const t = lookup(m, pc, user, false, &status);
	if (!t) {
		m->s.ifsr = status;
		m->s.far = pc;
		m->op = pc;
		longjmp(m->fault, 2);
	}
	m->runPage = page;
	m->runHost = t->host;
}

// Before an instruction: its page may be run, and the registers are kept if it can reach memory
static inline void stepBegin(struct Plx* m, uint32_t pc) {
	runCheck(m, pc);
	uint32_t const op = m->op = m->s.cpu.prefetch[0];
	if ((op >> 26 & 3) == 1 || (op >> 25 & 7) == 4 || (op & 0x0E000090) == 0x90 || m->s.cpu.cpsr & PSR_T) memcpy(m->before, m->s.cpu.r, sizeof m->before);
}

static bool irqLine(const struct Plx* m) {
	uint64_t const off = m->s.reg[0x810 / 4] | (uint64_t) m->s.reg[0x814 / 4] << 32;
	return m->s.irqLines & ~off;
}

static bool cp15Read(struct Plx* m, uint32_t opcode, uint32_t* value) {
	if ((opcode >> 8 & 0xF) != 15) return false;
	unsigned const crn = opcode >> 16 & 0xF, op2 = opcode >> 5 & 7;
	switch (crn) {
	case 0: *value = op2 == 1 ? 0x1D152152 : 0x41069265; break;
	case 1: *value = m->s.control; break;
	case 2: *value = m->s.ttb; break;
	case 3: *value = m->s.dac; break;
	case 5: *value = op2 ? m->s.ifsr : m->s.dfsr; break;
	case 6: *value = m->s.far; break;
	case 7: *value = PSR_Z; break;   // the caches tested and cleaned: all clean
	case 13: *value = m->s.pid; break;
	default: *value = 0; break;
	}
	return true;
}

static bool cp15Write(struct Plx* m, uint32_t opcode, uint32_t value) {
	if ((opcode >> 8 & 0xF) != 15) return false;
	unsigned const crn = opcode >> 16 & 0xF, crm = opcode & 0xF, op2 = opcode >> 5 & 7;
	switch (crn) {
	case 1:   // (a system may write it as it is at every interrupt)
		if (m->s.control != value) {
			m->s.control = value;
			tlbClear(m);
		}
		break;
	case 2:
		m->s.ttb = value;
		tlbClear(m);
		plxJitSpace(m, value & ~0x3FFFu);
		break;
	case 3:
		if (m->s.dac != value) {
			m->s.dac = value;
			domainsChanged(m);
		}
		break;
	case 5: *(op2 ? &m->s.ifsr : &m->s.dfsr) = value; break;
	case 6: m->s.far = value; break;
	case 7: if (crm == 0 && op2 == 4) m->s.cpu.halted = true; break;
	case 8:   // all of them, or one
		if (op2 == 1) tlbForget(m, value);
		else tlbClear(m);
		break;
	case 13: m->s.pid = value; break;
	default: break;
	}
	return true;
}

enum { PLX_DECODED = 1 << 16 };
static struct Inst decoded[PLX_DECODED];

// The place for an instruction about to run, r15 already past it. Thumb's BX PC from an address that isn't a word's leaves out the
// low bits, as compiled code has it
static inline struct Inst* decodedAt(struct Plx* m, uint32_t address) {
	if (__builtin_expect((m->op & 0xFF78) == 0x4778, 0) && m->s.cpu.cpsr & PSR_T) m->s.cpu.r[15] &= ~3u;
	return &decoded[address >> 1 & (PLX_DECODED - 1)];
}

#define ARM_V5TE 1
#define ARM_COPROCESSOR 1
#define ARM_CTX struct Plx*
#define ARM_CPU_TYPE struct PlxCpu
#define ARM_CPU(m) (&(m)->s.cpu)
#define ARM(name) plx_##name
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
#define ARM_STEP_TRAP(m, pc) stepBegin(m, pc)
#define ARM_DECODED(m, address) decodedAt(m, address)
#define ARM_VECTOR_BASE(m) (((m)->s.control & (1u << 13)) ? 0xFFFF0000u : 0)
#define ARM_CP_READ cp15Read
#define ARM_CP_WRITE cp15Write
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../arqulators/cpu/arm/arm-psr.inc"
#include "../../arqulators/cpu/arm/arm-flags.inc"
#include "../../arqulators/cpu/arm/arm-decode.inc"
#include "../../arqulators/cpu/arm/arm-step.inc"
#include "../../arqulators/cpu/arm/arm-run.inc"
#pragma GCC diagnostic pop

// What compiled code needs

static bool privileged(const struct Plx* m) { return (m->s.cpu.cpsr & 0x1F) != MODE_USER; }

// What the tables say of a page, and the rights they are read with: while that is the same, so is where it is
struct PlxMapped plxMapped(struct Plx* m, uint32_t va) {
	struct PlxState const* const s = &m->s;
	struct PlxMapped how = { .rights = s->control & 0x301 };
	if (!(s->control & 1)) return how;
	how.first = ramWord(m, (s->ttb & ~0x3FFFu) | (va >> 20) << 2);
	how.rights |= (s->dac >> (how.first >> 5 & 15) * 2 & 3) << 16;
	if ((how.first & 3) == 1) how.second = ramWord(m, (how.first & ~0x3FFu) | (va >> 12 & 0xFF) << 2);
	else if ((how.first & 3) == 3) how.second = ramWord(m, (how.first & ~0xFFFu) | (va >> 10 & 0x3FF) << 2);
	return how;
}

static uint8_t* wholePage(struct Plx* m, uint32_t va, bool write, bool privileged) {
	uint32_t const page = va & ~0xFFFu;
	uint32_t phys, other;
	if (translate(m, page, !privileged, write, &phys)) return NULL;
	struct PlxMapped const how = plxMapped(m, page);
	uint32_t const quarters = how.second >> 4 & 0xFF;
	if ((how.first & 3) != 2 && ((how.second & 3) == 3 || ((how.second & 3) == 2 && quarters != (quarters & 3) * 0x55))) for (uint32_t q = 1024; q < 4096; q += 1024) {   // (quarters of a page may have rights of their own)
		if (translate(m, page + q, !privileged, write, &other) || (other ^ phys) >> 12) return NULL;
	}
	return phys & 0x20000000 ? NULL : ramAt(m, phys & ~0xFFFu);
}

uint8_t* plxWholePage(struct Plx* m, uint32_t va, bool write, bool privileged) { return wholePage(m, va, write, privileged); }

// Notes a page as last used, if all of it can be used alike. Writes to one with compiled code have to be looked at
static uint8_t* keepPage(struct Plx* m, uint32_t va, bool write) {
	bool const p = privileged(m);
	uint8_t* const host = wholePage(m, va, write, p);
	if (!host || (write && m->codePages[(host - m->ram) >> 12])) return NULL;
	uint32_t const page = va & ~0xFFFu;
	struct PlxPages* const set = m->pages;
	struct PlxPage* const at = &set->page[p][write][page >> 12 & (PLX_JIT_PAGES - 1)];
	if (at->tag == NO_PAGE) {
		if (set->takenCount < PLX_TAKEN) set->taken[set->takenCount] = (uint16_t) (at - &set->page[0][0][0]);
		if (set->takenCount <= PLX_TAKEN) set->takenCount++;
	}
	*at = (struct PlxPage) { page, host - page };
	return at->host;
}

void plxForgetWrites(struct Plx* m, const uint8_t* host) {
	for (unsigned k = 0; k < 2 * PLX_PAGE_SETS; k++) {
		for (unsigned i = 0; i < PLX_JIT_PAGES; i++) {
			struct PlxPage* const page = &m->pageSets[k / 2].page[k & 1][1][i];
			if (page->tag != NO_PAGE && page->host + page->tag == host) page->tag = NO_PAGE;
		}
	}
}

// Whether compiled code may write a register itself: not one that could have an interrupt waiting at the next instruction, or that
// changes memory. All that a read changes something of are among them, so that a read is never done twice for a write that can't be
static bool quietWrite(const struct Plx* m, uint32_t a, uint32_t v, uint32_t size) {
	if (a >> 17 != 0xC0000000 >> 17) return true;   // the flash, or nothing
	uint32_t const w = a & 0x1FFFC;
	switch (w) {
	case 0x07804: case 0x16010: return true;
	case 0x00810: return size == 4 && !((uint32_t) m->s.irqLines & ~v);
	case 0x00814: return size == 4 && !((uint32_t) (m->s.irqLines >> 32) & ~v);
	case 0x00820: return size == 4 && !(v >> IRQ_PINS & 1);
	case 0x00824: return true;
	default: return w >= 0x01800 && w < 0x01A80;
	}
}

uint64_t plxJitLoad(struct Plx* m, uint32_t va, uint32_t size, uint32_t isSigned) {
	uint32_t phys;
	if (va & (size - 1) || translate(m, va, !privileged(m), false, &phys)) return 0;
	uint8_t const* const p = phys >> 30 ? NULL : ramAt(m, phys);
	if (p) keepPage(m, va, false);
	uint32_t v = physRead(m, p, phys, (int) size);
	if (isSigned) v = size == 1 ? (uint32_t) (int8_t) v : (uint32_t) (int16_t) v;
	return 1ull << 32 | v;
}

uint32_t plxJitStore(struct Plx* m, uint32_t va, uint32_t v, uint32_t size) {
	uint32_t phys;
	if (va & (size - 1) || translate(m, va, !privileged(m), true, &phys)) return 0;
	uint8_t* const p = phys >> 30 ? NULL : ramAt(m, phys);
	if (!p) {
		if (!quietWrite(m, phys, v, size)) return 0;
		ioWrite(m, phys, v, (int) size);
		return 1;
	}
	uint32_t const at = (uint32_t) (p - m->ram);
	if (m->codePages[at >> 12]) {
		if (plxJitHolds(m, at, size)) return 0;
	} else keepPage(m, va, true);
	memcpy(p, &v, size);
	return 1;
}

uint8_t* plxJitProbe(struct Plx* m, uint32_t va, uint32_t write) { return keepPage(m, va, write); }

void plxDecode(struct Inst* in, uint32_t address, uint32_t opcode, bool thumb) {
	if (thumb) plx_decodeThumb(in, address, (uint16_t) opcode);
	else plx_decodeArm(in, address, opcode);
}

// One of the system's own instructions (systemCall) at an address, done as the interpreter does it. False, and nothing done, when an
// interrupt waits: which instruction it comes at is the interpreter's to say
bool plxJitSystemStep(struct Plx* m, uint32_t address) {
	if (irqLine(m)) return false;
	struct PlxCpu* const cpu = &m->s.cpu;
	bool const thumb = cpu->cpsr & PSR_T;
	uint32_t const width = thumb ? 2 : 4, opcode = codeRead(m, address, (int) width);
	struct Inst* const in = &decoded[address >> 1 & (PLX_DECODED - 1)];
	if (in->address != address || in->opcode != opcode || in->thumb != thumb) plxDecode(in, address, opcode, thumb);
	m->op = opcode;
	cpu->r[15] = address + 2 * width;
	cpu->irqMasked = cpu->cpsr & PSR_I;
	if (!jitQuickMsr(cpu, in)) plx_stepExecute(m, in);
	return true;
}

void plxRefetch(struct Plx* m) {
	plx_stepRefetch(m);
	m->s.cpu.irqMasked = m->s.cpu.cpsr & PSR_I;
	m->s.cpu.fetchSeq = false;
}

// Runs so many instructions; a fault comes back here, its instruction undone
static void run(struct Plx* m, unsigned steps) {
	int32_t volatile wait = 0;   // instructions the interpreter is to run before compiled code is worth asking for again
	m->left = (int32_t) steps;
	int const kind = setjmp(m->fault);
	if (kind == 1) {
		bool const thumb = m->s.cpu.cpsr & PSR_T;
		uint32_t const at = m->s.cpu.r[15] - (thumb ? 4 : 8);
		memcpy(m->s.cpu.r, m->before, sizeof m->before);
		plx_exception(m, MODE_ABORT, 0x10, at + 8);
	} else if (kind == 2) {
		plx_exception(m, MODE_ABORT, 0x0C, m->op + 4);
	}
	while (m->left > 0) {
		if (m->s.cpu.halted) {
			if (!irqLine(m)) return;
			m->s.cpu.halted = false;
		}
		// Compiled code while no interrupt is to be taken: none will be before the interpreter has run something
		if (m->jit && wait <= 0 && m->s.cpu.irqMasked == !!(m->s.cpu.cpsr & PSR_I) && (m->s.cpu.irqMasked || !irqLine(m))) {
			wait = plxJitRun(m);
			if (m->left <= 0) break;
		}
		wait = wait - 1;
		m->left--;
		plx_stepInstruction(m);
	}
}

// Five timers, each counting 4.59375 MHz: the 147 MHz clock by 32
static void timersRun(struct Plx* m, uint32_t clocks) {
	for (unsigned t = 0; t < 5; t++) {
		uint32_t const* const r = regAt(m, 0x1800 + 0x80 * t);
		if (!(r[2] & 8)) continue;
		uint32_t const by = 1u << ((r[2] & 3) == 3 ? 0 : (r[2] & 3) + 1);
		m->s.timerPart[t] += clocks;
		uint32_t const n = m->s.timerPart[t] / by;
		m->s.timerPart[t] %= by;
		uint32_t const was = m->s.timerCount[t];
		m->s.timerCount[t] = was + n;
		if (was < r[1] && was + n >= r[1]) {
			m->s.timerCount[t] = 0;
			if (r[2] & 0x10) m->s.irqLines |= 1ull << (IRQ_TIMER0 + t);
		}
	}
}

// The display: two layers of pixels, the second over the first, and one for video, whose place among them is set
static inline __attribute__((always_inline)) uint32_t layerPixel(uint8_t const* p, uint32_t format, unsigned* alpha) {
	*alpha = 255;
	uint32_t c;
	switch (format & 0x7FFF) {
	case 0x4432: { uint32_t const h = p[0] | p[1] << 8; c = (h >> 11 << 3) << 16 | (h >> 5 & 63) << 10 | (h & 31) << 3; break; }
	case 0x3342: case 0x4342: { uint32_t const h = p[0] | p[1] << 8; c = (h >> 10 & 31) << 19 | (h >> 5 & 31) << 11 | (h & 31) << 3; if (!(format & 0x4000) && !(h >> 15)) *alpha = 0; break; }
	case 0x2211: case 0x1211: { uint32_t const h = p[0] | p[1] << 8; c = (h >> 8 & 15) * 17 << 16 | (h >> 4 & 15) * 17 << 8 | (h & 15) * 17; *alpha = (h >> 12) * 17; break; }
	case 0x0653: c = (uint32_t) (p[2] << 16 | p[1] << 8 | p[0]); *alpha = p[3]; break;
	default: c = (uint32_t) (p[2] << 16 | p[1] << 8 | p[0]); break;
	}
	return format & 0x8000 ? (c & 0xFF00) | c >> 16 | (c & 0xFF) << 16 : c;
}

static int clip8(int v) {
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

// The video layer: brightness and two planes of colour at half the size, stretched to fit
static void drawVideo(struct Plx* m, uint32_t* picture) {
	uint32_t* const r = regAt(m, 0x4074);
	r[2] &= ~0x10u;
	if (!(r[2] & 0x20)) return;
	int const x0 = (int16_t) (r[0] >> 16 << 4) >> 4, x1 = (int16_t) (r[0] << 4) >> 4, y0 = (int16_t) (r[1] >> 16 << 4) >> 4, y1 = (int16_t) (r[1] << 4) >> 4;
	uint32_t const over = r[11] & 0x7FFFFF, down = r[12] & 0x7FFFFF;   // 0x800: as it is
	for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < PLX_HEIGHT; y++) for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < PLX_WIDTH; x++) {
		uint32_t const u = (uint32_t) (x - x0) * over >> 11, v = (uint32_t) (y - y0) * down >> 11;
		uint8_t const* const l = ramAt(m, (r[6] | 0x20000000) + v * r[3] + u);
		uint8_t const* const b = ramAt(m, (r[7] | 0x20000000) + v / 2 * r[9] + u / 2);
		uint8_t const* const c = ramAt(m, (r[8] | 0x20000000) + v / 2 * r[10] + u / 2);
		if (!l || !b || !c) continue;
		int const luma = (*l - 16) * 298 + 128, cb = *b - 128, cr = *c - 128;
		picture[y * PLX_WIDTH + x] = (uint32_t) (clip8((luma + 409 * cr) >> 8) << 16 | clip8((luma - 100 * cb - 208 * cr) >> 8) << 8 | clip8((luma + 516 * cb) >> 8));
	}
}

struct Layer {
	uint32_t from, hidden;           // where the row starts, and the colour that isn't there
	int32_t across;
	bool hides, mixes, evenly;       // evenly: all by the same opacity
	unsigned opacity;
};

// A row of a layer. Memory is in one piece for 64 bytes at least, however it is laid out
static inline __attribute__((always_inline)) void layerRow(struct Plx* m, struct Layer const* given, uint32_t format, uint32_t* o, int n) {
	struct Layer const l = *given;
	uint32_t at = l.from, piece = ~at;
	uint8_t const* start = NULL;
	for (int x = 0; x < n; x++, at += (uint32_t) l.across) {
		if ((at ^ piece) & ~63u) {
			piece = at;
			start = ramAt(m, at & ~63u);
		}
		if (!start) continue;
		uint8_t const* const p = start + (at & 63);
		if (p + 4 > m->ram + PLX_RAM) continue;
		unsigned a;
		uint32_t const c = layerPixel(p, format, &a);
		if (l.hides && c == l.hidden) continue;
		if (l.evenly) a = l.opacity;
		if (!l.mixes || a == 255) { o[x] = c; continue; }
		if (!a) continue;
		uint32_t v = 0;
		for (int k = 0; k < 24; k += 8) v |= (((c >> k & 255) * a + (o[x] >> k & 255) * (255 - a)) / 255) << k;
		o[x] = v;
	}
}

static void draw(struct Plx* m, uint32_t* picture) {
	uint32_t const back = *regAt(m, 0x4008) & 0xFFFFFF;
	for (unsigned i = 0; i < PLX_WIDTH * PLX_HEIGHT; i++) picture[i] = back;
	unsigned const video = *regAt(m, 0x4000) >> 8 & 3;   // over how many of the others it lies, from the back
	for (unsigned l = 0; l < 3; l++) {
		if (l == 2 - (video > 2 ? 2 : video)) drawVideo(m, picture);
		if (l == 2) break;
		uint32_t* const r = regAt(m, 0x400C + 0x34 * (1 - l));
		r[6] &= ~0x10u;   // what's been changed is taken in
		if (!(r[6] & 0x20)) continue;
		int const x0 = (int16_t) (r[0] >> 16 << 4) >> 4, x1 = (int16_t) (r[0] << 4) >> 4, y0 = (int16_t) (r[1] >> 16 << 4) >> 4, y1 = (int16_t) (r[1] << 4) >> 4;
		int32_t const across = (int32_t) r[7], down = (int32_t) r[8];
		uint32_t const format = r[6] >> 16;
		struct Layer l = { .hidden = r[9] & 0xFFFFFF, .across = across, .hides = r[6] & 1, .mixes = r[6] & 4, .evenly = format & 0x4000 || (format & 0x7FFF) == 0x4432, .opacity = (r[9] >> 28) * 17 };
		int const left = x0 < 0 ? 0 : x0, n = (x1 < PLX_WIDTH ? x1 + 1 : PLX_WIDTH) - left;
		for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < PLX_HEIGHT; y++) {
			l.from = r[11] + (uint32_t) ((y - y0) * down + (left - x0) * across);
			uint32_t* const o = &picture[y * PLX_WIDTH + left];
			switch (format) {   // (the same, with what doesn't change along a row settled for each kind)
			case 0x4432: layerRow(m, &l, 0x4432, o, n); break;
			case 0x3342: layerRow(m, &l, 0x3342, o, n); break;
			case 0x0653: layerRow(m, &l, 0x0653, o, n); break;
			default: layerRow(m, &l, format, o, n); break;
			}
		}
	}
}

bool plxInit(struct Plx* m, uint8_t const* nand, size_t nandSize, uint8_t const* cart, size_t cartSize) {
	memset(m, 0, sizeof *m);
	if (!nand || nandSize != (size_t) PLX_BLOCKS * PLX_BLOCK) return false;
	m->nand = nand;
	if (cart && cartSize == (size_t) PLX_CART_BLOCKS * PLX_BLOCK) m->cart = cart;
	m->ram = calloc(1, PLX_RAM);
	m->flash = calloc(1, sizeof *m->flash);
	m->debug = getenv("PLX_DEBUG") != NULL;
	m->stepsPerFrame = getenv("PLX_STEPS") ? (unsigned) atoi(getenv("PLX_STEPS")) : 3000000;
	memset(decoded, 0xFF, sizeof decoded);
	if (!m->ram || !m->flash) { plxFree(m); return false; }
	for (unsigned i = 0; i < PLX_PAGE_SETS; i++) m->pageSets[i].takenCount = PLX_TAKEN + 1;
	plxJitCreate(m);
	plxReset(m);
	return true;
}

void plxLoading(struct Plx* m, uint8_t const* ram) { plxJitLoading(m, ram); }

void plxLoaded(struct Plx* m) {
	m->flashSeen = m->powerOn = false;
	tlbClear(m);
	plxJitSpace(m, m->s.ttb & ~0x3FFFu);
	for (unsigned c = 0; c < 8; c++) {   // a crafted state's queue brought into range
		if (m->s.dma[c].jobs > 5) m->s.dma[c].jobs = 5;
	}
}

void plxFree(struct Plx* m) {
	plxJitDestroy(m);
	free(m->ram);
	free(m->flash);
	m->ram = NULL;
	m->flash = NULL;
}

void plxReset(struct Plx* m) {
	memset(&m->s, 0, sizeof m->s);
	memset(m->ram, 0, PLX_RAM);
	m->powerOn = true;
	m->flashSeen = false;
	plxJitFlush(m);
	tlbClear(m);
	memcpy(m->ram, m->nand, 2048);   // the chip's ROM reads the first page to 0 and starts it
	*regAt(m, 0x810) = *regAt(m, 0x814) = ~0u;
	m->s.codec[1] = 0xE3;
	for (unsigned i = 0; i < 3; i++) m->s.pins[i] = pinsIn(m, i);
	plx_cpuWriteCpsr(m, PSR_I | PSR_F | MODE_SUPERVISOR);
	m->s.cpu.irqMasked = true;
	plx_stepReset(m);
	m->s.cpu.r[15] = 0;
	plx_stepReload(m);
}

size_t plxRunFrame(struct Plx* m, uint32_t* picture, int16_t* sound, size_t max) {
	enum { SLICES = 600 };
	size_t n = 0;
	if (!m->flashSeen) flashCheck(m);
	pinsCheck(m);
	for (unsigned i = 0; i < SLICES; i++) {
		run(m, m->stepsPerFrame / SLICES);
		timersRun(m, 4593750 / 60 / SLICES);
		if (*regAt(m, 0x16018) & 0x10) {   // the serial port, ready for more while the system has some to send
			*regAt(m, 0x16018) |= 1;
			irqRaise(m, IRQ_SERIAL);
		}
		if (m->typed && *m->typed && *regAt(m, 0x16018) & 0x20) {
			*regAt(m, 0x16018) |= 2;
			irqRaise(m, IRQ_SERIAL);
		}
		m->s.soundPart += PLX_SOUND_RATE;
		soundRun(m, m->s.soundPart / (60 * SLICES));
		m->s.soundPart %= 60 * SLICES;
	}
	if (*regAt(m, 0x308C) & 0x800) irqRaise(m, IRQ_DISPLAY);
	n = m->sounds < max ? m->sounds : max;
	memcpy(sound, m->sound, n * 4);
	m->sounds = 0;
	m->frames++;
	if (m->debug && m->frames % 60 == 0) fprintf(stderr, "plx: frame %u pc %08x cpsr %08x lr %08x control %08x\n", m->frames, m->s.cpu.r[15], m->s.cpu.cpsr, m->s.cpu.r[14], m->s.control);
	draw(m, picture);
	return n;
}
