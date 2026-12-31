/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The Cortex-M4 of the later GeneralPlus chips (ARMv7E-M, no floating point): Thumb and Thumb-2, its exceptions and
// interrupt controller, and SysTick. gparm.c includes it after its bus. r[15] is the next instruction's address, and
// the flags are in cpsr's top bits as on the other ARMs. The saturating and parallel DSP instructions are included.

enum { CM_HARDFAULT = 3, CM_SVC = 11, CM_PENDSV = 14, CM_SYSTICK = 15 };

static inline uint32_t cmRor(uint32_t v, unsigned n) {
	return (n &= 31) ? v >> n | v << (32 - n) : v;
}

static inline void cmNz(struct GpArm* m, uint32_t v) {
	m->s.cpu.cpsr = (m->s.cpu.cpsr & ~(PSR_N | PSR_Z)) | (v & PSR_N) | (v ? 0 : PSR_Z);
}

static inline void cmCarry(struct GpArm* m, bool c) {
	m->s.cpu.cpsr = c ? m->s.cpu.cpsr | PSR_C : m->s.cpu.cpsr & ~PSR_C;
}

static inline uint32_t cmAdd(struct GpArm* m, uint32_t a, uint32_t b, bool c, bool flags) {
	uint64_t const wide = (uint64_t) a + b + c;
	uint32_t const v = (uint32_t) wide;
	if (flags) {
		cmNz(m, v);
		cmCarry(m, wide >> 32);
		m->s.cpu.cpsr = (m->s.cpu.cpsr & ~PSR_V) | ((~(a ^ b) & (a ^ v)) >> 31 ? PSR_V : 0);
	}
	return v;
}

// A shift by an instruction's constant (0 is 32 for the right shifts, and RRX for ROR), and its carry
static uint32_t cmShift(uint32_t v, unsigned type, unsigned n, bool* c) {
	switch (type) {
	case SHIFT_LSL:
		if (n) *c = v >> (32 - n) & 1;
		return v << n;
	case SHIFT_LSR:
		*c = v >> (n ? n - 1 : 31) & 1;
		return n ? v >> n : 0;
	case SHIFT_ASR:
		*c = v >> (n ? n - 1 : 31) & 1;
		return (uint32_t) ((int32_t) v >> (n ? n : 31));
	default:
		if (!n) {
			uint32_t const r = v >> 1 | (uint32_t) *c << 31;
			*c = v & 1;
			return r;
		}
		*c = v >> (n - 1) & 1;
		return cmRor(v, n);
	}
}

// By a register's low byte
static uint32_t cmShiftBy(uint32_t v, unsigned type, unsigned n, bool* c) {
	if (!n) return v;
	if (type == SHIFT_ROR) {
		v = cmRor(v, n);
		*c = v >> 31;
		return v;
	}
	if (n < 32) return cmShift(v, type, n, c);
	if (type == SHIFT_ASR) return cmShift(v, type, 0, c);
	*c = n == 32 && (type == SHIFT_LSL ? v & 1 : v >> 31);
	return 0;
}

static bool cmCond(const struct GpArm* m, unsigned cond) {
	uint32_t const p = m->s.cpu.cpsr;
	bool const n = p & PSR_N, z = p & PSR_Z, c = p & PSR_C, v = p & PSR_V;
	bool r;
	switch (cond >> 1) {
	case 0: r = z; break;
	case 1: r = c; break;
	case 2: r = n; break;
	case 3: r = v; break;
	case 4: r = c && !z; break;
	case 5: r = n == v; break;
	case 6: r = n == v && !z; break;
	default: return true;
	}
	return r != (cond & 1);
}

// The two stack pointers: r13 is the one in use, and the other waits in otherSp
static inline bool cmOnProcess(const struct GpArm* m) {
	return (m->s.cm.control & 2) && !m->s.cm.exception;
}

static void cmStackPick(struct GpArm* m, bool process) {
	if (process == m->s.cm.process) return;
	uint32_t const sp = m->s.cpu.r[13];
	m->s.cpu.r[13] = m->s.cm.otherSp;
	m->s.cm.otherSp = sp;
	m->s.cm.process = process;
}

static inline int cmPriorityOf(const struct GpArm* m, unsigned n) {
	return n < 4 ? (int) n - 4 : m->s.cm.priority[n];
}

// What is running keeps out all but the more urgent
static int cmPriorityNow(const struct GpArm* m) {
	int now = 256;
	for (unsigned n = 1; m->s.cm.active && n < CM_LINES; n++) {
		if ((m->s.cm.activeBits[n / 32] >> (n % 32) & 1) && cmPriorityOf(m, n) < now) now = cmPriorityOf(m, n);
	}
	if (m->s.cm.basepri && m->s.cm.basepri < now) now = m->s.cm.basepri;
	if (m->s.cm.primask && now > 0) now = 0;
	if (m->s.cm.faultmask && now > -1) now = -1;
	return now;
}

static inline void cmPend(struct GpArm* m, unsigned n, bool on) {
	uint32_t* const w = &m->s.cm.pending[n / 32];
	*w = on ? *w | 1u << (n % 32) : *w & ~(1u << (n % 32));
	m->s.cm.look = true;
}

static uint32_t cmPsr(const struct GpArm* m) {
	return (m->s.cpu.cpsr & 0xF8000000) | (uint32_t) (m->s.cm.ge & 15) << 16 | (uint32_t) (m->s.cm.it & 3) << 25 | (uint32_t) (m->s.cm.it >> 2) << 10 | 1u << 24 | m->s.cm.exception;
}

static void cmPsrPut(struct GpArm* m, uint32_t v) {
	m->s.cpu.cpsr = v & 0xF8000000;
	m->s.cm.ge = v >> 16 & 15;
	m->s.cm.it = (uint8_t) ((v >> 25 & 3) | (v >> 10 & 0x3F) << 2);
}

static void cmEnter(struct GpArm* m, unsigned n) {
	struct GpArmCpu* const c = &m->s.cpu;
	uint32_t const pc = c->r[15], psr = cmPsr(m);
	bool const fp = m->s.cm.fpUsed;   // the lower half of its registers goes with the others (at once, not only when it's next used)
	uint32_t const back = (m->s.cm.exception ? 0xFFFFFFF1 : m->s.cm.process ? 0xFFFFFFFD : 0xFFFFFFF9) & (fp ? ~0x10u : ~0u);
	uint32_t const pad = c->r[13] & 4, sp = (c->r[13] - (fp ? 104 : 32)) & ~7u;
	if (fp) {
		for (unsigned i = 0; i < 16; i++) busWrite(m, sp + 32 + 4 * i, m->s.cm.fp[i], 4);
		busWrite(m, sp + 96, m->s.cm.fpStatus, 4);
		m->s.cm.fpUsed = false;
	}
	uint32_t const frame[8] = { c->r[0], c->r[1], c->r[2], c->r[3], c->r[12], c->r[14], pc, psr | (pad ? 0x200 : 0) };
	for (unsigned i = 0; i < 8; i++) busWrite(m, sp + 4 * i, frame[i], 4);
	c->r[13] = sp;
	cmStackPick(m, false);
	cmPend(m, n, false);
	m->s.cm.activeBits[n / 32] |= 1u << (n % 32);
	m->s.cm.active++;
	m->s.cm.exception = (uint16_t) n;
	m->s.cm.it = 0;
	m->s.cm.exclusive = false;
	c->r[14] = back;
	c->r[15] = busRead(m, m->s.cm.vectors + 4 * n, 4) & ~1u;
	c->halted = false;
	if (m->debug && n < 8) fprintf(stderr, "gp: fault %u at %08x lr %08x\n", n, pc, frame[5]);
}

static void cmReturn(struct GpArm* m, uint32_t how) {
	struct GpArmCpu* const c = &m->s.cpu;
	unsigned const n = m->s.cm.exception;
	if (m->s.cm.activeBits[n / 32] >> (n % 32) & 1) {
		m->s.cm.activeBits[n / 32] &= ~(1u << (n % 32));
		m->s.cm.active--;
		if (m->s.cm.lines[n / 32] >> (n % 32) & 1) cmPend(m, n, true);   // its line is still up
	}
	m->s.cm.faultmask = false;
	m->s.cm.exception = 0;   // (its stacked status has the outer one's number)
	cmStackPick(m, (how & 15) == 13);
	uint32_t const sp = c->r[13];
	uint32_t frame[8];
	for (unsigned i = 0; i < 8; i++) frame[i] = busRead(m, sp + 4 * i, 4);
	memcpy(c->r, frame, 16);
	c->r[12] = frame[4];
	c->r[14] = frame[5];
	c->r[15] = frame[6] & ~1u;
	m->s.cm.fpUsed = !(how & 0x10);
	if (m->s.cm.fpUsed) {
		for (unsigned i = 0; i < 16; i++) m->s.cm.fp[i] = busRead(m, sp + 32 + 4 * i, 4);
		m->s.cm.fpStatus = busRead(m, sp + 96, 4);
	}
	c->r[13] = (sp + (m->s.cm.fpUsed ? 104 : 32)) | (frame[7] & 0x200 ? 4 : 0);
	cmPsrPut(m, frame[7]);
	m->s.cm.exception = frame[7] & 0x1FF;
	if ((how & 15) == 13) m->s.cm.control |= 2;
	else if ((how & 15) == 9) m->s.cm.control &= ~2u;
	m->s.cm.exclusive = false;
	m->s.cm.look = true;
}

static inline void cmGo(struct GpArm* m, uint32_t to) {
	if (to >= 0xFFFFFFE0 && m->s.cm.exception) cmReturn(m, to);
	else m->s.cpu.r[15] = to & ~1u;
}

// The most urgent of what is pending goes in, if it may
static void cmInterrupts(struct GpArm* m) {
	m->s.cm.look = false;
	int best = 257;
	unsigned at = 0;
	for (unsigned w = 0; w < CM_LINES / 32; w++) {
		uint32_t bits = m->s.cm.pending[w] & (w ? m->s.cm.enabled[w] : m->s.cm.enabled[0] | 0xFFFF);
		for (; bits; bits &= bits - 1) {
			unsigned const n = w * 32 + (unsigned) __builtin_ctz(bits);
			if (cmPriorityOf(m, n) < best) {
				best = cmPriorityOf(m, n);
				at = n;
			}
		}
	}
	if (!at) return;
	bool const masked = m->s.cm.primask;
	if (m->s.cpu.halted) {   // WFI wakes even with the mask on
		m->s.cm.primask = false;
		if (best < cmPriorityNow(m)) m->s.cpu.halted = false;
		m->s.cm.primask = masked;
	}
	if (best < cmPriorityNow(m)) cmEnter(m, at);
}

// The boards' interrupt lines, by number: each stays pending while its line is up
static void cmLine(struct GpArm* m, unsigned irq, bool on) {
	unsigned const n = 16 + irq;
	uint32_t const bit = 1u << (n % 32);
	uint32_t* const line = &m->s.cm.lines[n / 32];
	if (on == !!(*line & bit)) return;
	*line ^= bit;
	if (on) cmPend(m, n, true);
	else cmPend(m, n, false);
}

// The units that are the same as on the ARM926 chips have other numbers here (from the program's handlers)
static void cmSources(struct GpArm* m) {
	static uint8_t const to[][2] = { { 1, 24 }, { 24, 29 }, { 27, 53 } };   // the clock's beats, the DMA, the picture unit
	m->s.cm.sources = m->s.irqLines;
	for (unsigned i = 0; i < sizeof to / sizeof *to; i++) cmLine(m, to[i][1], m->s.irqLines >> (32 - to[i][0]) & 1);
}

// The clock on its own supply, a byte at a time through C0050000: the count is set at 10 to 15 and read at 30 to 35
// (inferred from the program)
static uint8_t cmClockGet(struct GpArm* m, unsigned at) {
	if (at >= 0x30 && at < 0x36) return (uint8_t) (m->s.cm.clock >> (8 * (at - 0x30)));
	if (at == 0x40 || at == 0x50) return 0;
	return m->s.cm.clockReg[at] & (at ? 0xFF : 0xEF);
}

static void cmClockPut(struct GpArm* m, unsigned at, uint8_t v) {
	m->s.cm.clockReg[at] = v;
	if (at < 0x10 || at >= 0x16) return;
	unsigned const by = 8 * (at - 0x10);
	m->s.cm.clock = (m->s.cm.clock & ~(0xFFull << by)) | (uint64_t) v << by;
}

// The TV on the other end of the cable, as it describes itself on port B pins 4 (clock) and 5: a block with its
// name and its picture, 1280 by 720 at 60 a second, and one that says it takes sound too (HDMI)
static void cmTv(struct GpArm* m) {
	static uint8_t const picture[18] = { 0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20, 0x6E, 0x28, 0x55, 0, 0xC0, 0x8E, 0x21, 0, 0, 0x1E };
	static uint8_t const more[12] = { 2, 3, 12, 0x40, 0x41, 0x84, 0x65, 0x03, 0x0C, 0x00, 0x10, 0x00 };   // the picture's number, 4, and HDMI's own
	i2cMemReset(&m->s.cm.tv, 256);
	uint8_t* const d = m->s.cm.tv.data;
	memset(d, 0, 256);
	memset(d + 1, 0xFF, 6);
	d[8] = 0x06;   // "ARQ", in five bits each
	d[9] = 0x51;
	d[17] = 30;    // 2020
	d[18] = 1;     // the description's version, 1.3
	d[19] = 3;
	d[20] = 0x80;  // digital
	memset(d + 38, 1, 16);
	memcpy(d + 54, picture, sizeof picture);
	d[126] = 1;    // one more block
	memcpy(d + 128, more, sizeof more);
	for (unsigned i = 0; i < 256; i++) {
		if (i % 128 != 127) d[i | 127] = (uint8_t) (d[i | 127] - d[i]);
	}
}

// The radio to the pad, on the serial port at C00A0000 while its select pin is low (gparm.c has the boards' pins): a register's number, bit 7 to read,
// then its 16 bits, high byte first. Register 7 has bit 7 set to listen, and 50 is the packets' queue: a length, 12, then
// that many bytes, the last their check. A packet that has come shows on a pin of port D.
// The pad has a number of its own (any). It calls with a "z" until the console answers, and then sends its buttons with a
// "p", which the program takes a hundred times a second at most
static bool cmRadioReady(const struct GpArm* m) {
	return (m->s.cm.radio[7] & 0x80) && m->s.dayPart - m->s.cm.padFrom >= 16;
}

static void cmPadSend(struct GpArm* m) {
	static struct { uint16_t button, sent; } const keys[] = {
		{ PLUG_UP, 2 }, { PLUG_RIGHT, 4 }, { PLUG_LEFT, 8 }, { PLUG_DOWN, 0x10 }, { PLUG_A, 0x40 }, { PLUG_B, 0x20 },
		{ PLUG_X, 0x80 }, { PLUG_START, 0x100 }, { PLUG_SELECT, 1 },
	};
	struct GpArmCortex* const c = &m->s.cm;
	uint32_t held = 0;
	for (unsigned i = 0; i < sizeof keys / sizeof *keys; i++) if (m->buttons & keys[i].button) held |= keys[i].sent;
	uint8_t const packet[12] = { 12, 0x41, 0x52, 0x51, 0x31, 0x61, 0x32, 0x7A, c->padKnown ? 'p' : 'z', (uint8_t) held, (uint8_t) (held >> 8), c->padSent++ };
	memcpy(c->padPacket, packet, sizeof packet);
	uint8_t check = 12;
	for (unsigned i = 1; i < 12; i++) check = (uint8_t) ((check ^ packet[i]) + 1);
	c->padPacket[12] = check;
}

static uint8_t cmRadio(struct GpArm* m, uint8_t v) {
	struct GpArmCortex* const c = &m->s.cm;
	unsigned const n = c->radioCount;
	if (n < 3) c->radioCount++;
	if (!n) {
		c->radioCmd = v;
		if (v == 0xB2) {
			c->padRead = 0;
			if (cmRadioReady(m)) {
				cmPadSend(m);
				c->padCalled = !c->padKnown;
			} else {
				c->padPacket[0] = 0;
			}
		} else if (v == 50 && c->padCalled) {   // the console's answer
			c->padKnown = true;
		}
		return 0;
	}
	unsigned const at = c->radioCmd & 0x7F;
	if (at == 50) return (c->radioCmd & 0x80) && c->padRead < 13 ? c->padPacket[c->padRead++] : 0;
	if (n > 2) return 0;
	uint16_t* const r = &c->radio[at];
	unsigned const by = n == 1 ? 8 : 0;
	if (c->radioCmd & 0x80) return (uint8_t) (*r >> by);
	*r = (uint16_t) ((*r & ~(0xFFu << by)) | (unsigned) v << by);
	if (at == 7 && n == 2) c->padFrom = m->s.dayPart;
	return 0;
}

// The system's own registers, E0000000 on
static uint32_t cmSystemRead(struct GpArm* m, uint32_t a, int size) {
	uint32_t const at = a & ~3u;
	uint32_t v = 0;
	if (at >= 0xE000E100 && at < 0xE000E400) {   // the interrupts' bits: they start at exception 16
		unsigned const w = at >> 2 & 7;
		uint32_t const* const from = at < 0xE000E200 ? m->s.cm.enabled : at < 0xE000E300 ? m->s.cm.pending : m->s.cm.activeBits;
		v = w < CM_LINES / 32 ? from[w] >> 16 | (w + 1 < CM_LINES / 32 ? from[w + 1] << 16 : 0) : 0;
	} else if (at >= 0xE000E400 && at < 0xE000E400 + CM_LINES - 16) {
		for (unsigned i = 0; i < 4; i++) v |= (uint32_t) m->s.cm.priority[16 + at - 0xE000E400 + i] << (8 * i);
	} else {
		switch (at) {
		case 0xE000E004: v = CM_LINES / 32 - 1; break;
		case 0xE000E010:
			v = m->s.cm.tickControl;
			m->s.cm.tickControl &= ~0x10000u;
			break;
		case 0xE000E014: v = m->s.cm.tickReload; break;
		case 0xE000E018: v = m->s.cm.tick; break;
		case 0xE000E01C: v = 0xC0000000; break;
		case 0xE000ED00: v = 0x410FC241; break;   // a Cortex-M4
		case 0xE000ED04:
			v = m->s.cm.exception | (m->s.cm.pending[0] >> CM_PENDSV & 1) << 28 | (m->s.cm.pending[0] >> CM_SYSTICK & 1) << 26;
			for (unsigned n = 16; n < CM_LINES; n++) if (m->s.cm.pending[n / 32] >> (n % 32) & 1) { v |= n << 12 | 1u << 22; break; }
			break;
		case 0xE000ED08: v = m->s.cm.vectors; break;
		case 0xE000ED0C: v = 0xFA050000 | m->s.cm.grouping; break;
		case 0xE000ED14: v = 0x200; break;
		case 0xE000ED88: v = m->s.cm.fpAccess; break;
		case 0xE000EF34: v = m->s.cm.fpContext; break;
		case 0xE000ED18: case 0xE000ED1C: case 0xE000ED20:
			for (unsigned i = 0; i < 4; i++) v |= (uint32_t) m->s.cm.priority[4 + at - 0xE000ED18 + i] << (8 * i);
			break;
		default: v = *regAt(m, at); break;
		}
	}
	v >>= 8 * (a & 3);
	return size == 1 ? v & 0xFF : size == 2 ? v & 0xFFFF : v;
}

static void cmSystemWrite(struct GpArm* m, uint32_t a, uint32_t v, int size) {
	if ((a >= 0xE000E400 && a < 0xE000E400 + CM_LINES - 16) || (a >= 0xE000ED18 && a < 0xE000ED24)) {
		unsigned const n = a >= 0xE000ED18 ? 4 + a - 0xE000ED18 : 16 + a - 0xE000E400;
		for (int i = 0; i < size; i++) m->s.cm.priority[n + i] = (uint8_t) (v >> (8 * i));
		m->s.cm.look = true;
		return;
	}
	if (a >= 0xE000E100 && a < 0xE000E300) {
		unsigned const w = a >> 2 & 7;
		bool const set = !(a & 0x80);
		uint32_t* const to = a < 0xE000E200 ? m->s.cm.enabled : m->s.cm.pending;
		if (w >= CM_LINES / 32) return;
		uint32_t const low = v << 16, high = v >> 16;
		for (unsigned i = 0; m->debug && set && i < 32; i++) if (v >> i & 1) fprintf(stderr, "gp: interrupt %u %s, handler %08x\n", w * 32 + i, to == m->s.cm.enabled ? "on" : "raised", busRead(m, m->s.cm.vectors + 4 * (16 + w * 32 + i), 4));
		to[w] = set ? to[w] | low : to[w] & ~low;
		if (w + 1 < CM_LINES / 32) to[w + 1] = set ? to[w + 1] | high : to[w + 1] & ~high;
		if (!set && to == m->s.cm.pending) for (unsigned i = 0; i < CM_LINES / 32; i++) to[i] |= m->s.cm.lines[i];   // still up
		m->s.cm.look = true;
		return;
	}
	switch (a) {
	case 0xE000E010: m->s.cm.tickControl = v & 7; return;
	case 0xE000E014: m->s.cm.tickReload = v & 0xFFFFFF; return;
	case 0xE000E018: m->s.cm.tick = 0; return;
	case 0xE000ED04:
		if (v >> 28 & 1) cmPend(m, CM_PENDSV, true);
		if (v >> 27 & 1) cmPend(m, CM_PENDSV, false);
		if (v >> 26 & 1) cmPend(m, CM_SYSTICK, true);
		if (v >> 25 & 1) cmPend(m, CM_SYSTICK, false);
		return;
	case 0xE000ED08: m->s.cm.vectors = v & ~0x7Fu; return;
	case 0xE000ED88: m->s.cm.fpAccess = v & 0xF00000; return;
	case 0xE000EF34: m->s.cm.fpContext = v; return;
	case 0xE000ED0C: m->s.cm.grouping = v & 0x700; return;
	case 0xE000EF00: if ((v & 0x1FF) < CM_LINES - 16) cmPend(m, 16 + (v & 0x1FF), true); return;
	default: *regAt(m, a) = v; return;
	}
}

static void cmTick(struct GpArm* m, uint32_t n) {
	if (!(m->s.cm.tickControl & 1) || !m->s.cm.tickReload) return;
	if (!(m->s.cm.tickControl & 4)) {   // from the clock's crystal, 32768 a second, and not the core's own
		m->s.cm.tickPart += n * 32768;
		n = m->s.cm.tickPart / 96000000;
		m->s.cm.tickPart %= 96000000;
	}
	while (n > m->s.cm.tick) {
		n -= m->s.cm.tick + 1;
		m->s.cm.tick = m->s.cm.tickReload;
		m->s.cm.tickControl |= 0x10000;
		if (m->s.cm.tickControl & 2) cmPend(m, CM_SYSTICK, true);
	}
	m->s.cm.tick -= n;
}

static void cmUndefined(struct GpArm* m, uint32_t at, uint32_t op) {
	if (m->debug) fprintf(stderr, "gp: undefined %08x at %08x\n", op, at);
	m->s.cpu.r[15] = at;
	cmPend(m, CM_HARDFAULT, true);
}

static uint32_t cmLoad(struct GpArm* m, uint32_t a, unsigned size, bool sign) {
	// (unaligned words and halfwords are fine here, unlike on the older cores)
	uint32_t v;
	if (a & (size - 1)) {
		v = 0;
		for (unsigned i = 0; i < size; i++) v |= busRead(m, a + i, 1) << (8 * i);
	} else {
		v = busRead(m, a, (int) size);
	}
	return !sign ? v : size == 1 ? (uint32_t) (int8_t) v : size == 2 ? (uint32_t) (int16_t) v : v;
}

static void cmStore(struct GpArm* m, uint32_t a, uint32_t v, unsigned size) {
	if (a & (size - 1)) for (unsigned i = 0; i < size; i++) busWrite(m, a + i, v >> (8 * i) & 0xFF, 1);
	else busWrite(m, a, size == 4 ? v : size == 2 ? v & 0xFFFF : v & 0xFF, (int) size);
}

static void cmLoaded(struct GpArm* m, unsigned rt, uint32_t v) {
	if (rt == 15) cmGo(m, v);
	else m->s.cpu.r[rt] = v;
}

static int32_t cmSaturate(struct GpArm* m, int64_t v, int64_t low, int64_t high) {
	if (v < low || v > high) m->s.cpu.cpsr |= PSR_Q;
	return (int32_t) (v < low ? low : v > high ? high : v);
}

// The sixteen data operations of the 32-bit forms
static void cmData(struct GpArm* m, unsigned op, bool flags, unsigned rd, unsigned rn, uint32_t b, bool c) {
	struct GpArmCpu* const cpu = &m->s.cpu;
	uint32_t const a = cpu->r[rn];
	bool const carry = cpu->cpsr & PSR_C;
	uint32_t v;
	bool logic = true;
	switch (op) {
	case 0: v = a & b; break;
	case 1: v = a & ~b; break;
	case 2: v = rn == 15 ? b : a | b; break;
	case 3: v = rn == 15 ? ~b : a | ~b; break;
	case 4: v = a ^ b; break;
	case 8: v = cmAdd(m, a, b, false, flags); logic = false; break;
	case 10: v = cmAdd(m, a, b, carry, flags); logic = false; break;
	case 11: v = cmAdd(m, a, ~b, carry, flags); logic = false; break;
	case 13: v = cmAdd(m, a, ~b, true, flags); logic = false; break;
	case 14: v = cmAdd(m, b, ~a, true, flags); logic = false; break;
	default: cmPend(m, CM_HARDFAULT, true); return;
	}
	if (logic && flags) {
		cmNz(m, v);
		cmCarry(m, c);
	}
	if (rd != 15) cpu->r[rd] = v;   // (15: TST, TEQ, CMP and CMN)
}

static uint32_t cmImmediate(uint32_t i, bool* c) {
	uint32_t const b = i & 0xFF;
	if (i >> 10) {
		uint32_t const v = cmRor(0x80 | (i & 0x7F), i >> 7);
		*c = v >> 31;
		return v;
	}
	switch (i >> 8) {
	case 0: return b;
	case 1: return b | b << 16;
	case 2: return b << 8 | b << 24;
	default: return b * 0x01010101u;
	}
}

// ADD, SUB and their exchanged kin on halves or bytes: signed, unsigned, saturating or halving
static uint32_t cmParallel(struct GpArm* m, unsigned op, unsigned kind, uint32_t a, uint32_t b) {
	bool const isUnsigned = kind & 4, bytes = !(op & 3);
	unsigned const how = kind & 3, width = bytes ? 8 : 16;   // how: 0 plain, 1 saturating, 2 halving
	uint32_t r = 0;
	uint8_t ge = 0;
	for (unsigned i = 0; i < 32 / width; i++) {
		bool const crossed = op == 2 || op == 6;
		bool const minus = op == 4 || op == 5 || (op == 2 && !i) || (op == 6 && i);
		unsigned const j = crossed ? 1 - i : i;
		uint32_t const mask = (1u << width) - 1, x = a >> (i * width) & mask, y = b >> (j * width) & mask;
		int32_t const p = isUnsigned ? (int32_t) x : bytes ? (int8_t) x : (int16_t) x;
		int32_t const q = isUnsigned ? (int32_t) y : bytes ? (int8_t) y : (int16_t) y;
		int32_t v = minus ? p - q : p + q;
		bool const g = isUnsigned && !minus ? v > (int32_t) mask : v >= 0;
		if (g) ge |= (uint8_t) ((bytes ? 1 : 3) << (bytes ? i : 2 * i));
		if (how == 1) {
			int32_t const low = isUnsigned ? 0 : -(int32_t) (mask / 2) - 1, high = isUnsigned ? (int32_t) mask : (int32_t) (mask / 2);
			v = v < low ? low : v > high ? high : v;
		} else if (how == 2) {
			v >>= 1;
		}
		r |= ((uint32_t) v & mask) << (i * width);
	}
	if (!how) m->s.cm.ge = ge;
	return r;
}

static void cmMultiply(struct GpArm* m, uint32_t at, uint32_t op) {   // FB: 32-bit results, then 64-bit ones and division
	uint32_t* const r = m->s.cpu.r;
	unsigned const rn = op >> 16 & 15, ra = op >> 12 & 15, rd = op >> 8 & 15, rm = op & 15, op1 = op >> 20 & 7, op2 = op >> 4 & 15;
	uint32_t const a = r[rn], b = r[rm], add = ra == 15 ? 0 : r[ra];
	int32_t const al = (int16_t) a, ah = (int32_t) a >> 16, bl = (int16_t) b, bh = (int32_t) b >> 16;
	if (!(op >> 23 & 1)) {
		int64_t v;
		switch (op1) {
		case 0: r[rd] = op2 & 1 ? r[ra] - a * b : a * b + add; return;
		case 1: v = (int64_t) ((op2 & 2 ? ah : al) * (op2 & 1 ? bh : bl)) + (int32_t) add; break;
		case 2: v = (int64_t) al * (op2 & 1 ? bh : bl) + (int64_t) ah * (op2 & 1 ? bl : bh) + (int32_t) add; break;
		case 3: v = ((int64_t) (int32_t) a * (op2 & 1 ? bh : bl) >> 16) + (int32_t) add; break;
		case 4: v = (int64_t) al * (op2 & 1 ? bh : bl) - (int64_t) ah * (op2 & 1 ? bl : bh) + (int32_t) add; break;
		case 5: r[rd] = (uint32_t) ((((int64_t) (int32_t) add << 32) + (int64_t) (int32_t) a * (int32_t) b + (op2 & 1 ? 0x80000000LL : 0)) >> 32); return;
		case 6: r[rd] = (uint32_t) ((((int64_t) (int32_t) r[ra] << 32) - (int64_t) (int32_t) a * (int32_t) b + (op2 & 1 ? 0x80000000LL : 0)) >> 32); return;
		default: {
			uint32_t sum = add;
			for (unsigned i = 0; i < 32; i += 8) sum += (uint32_t) abs((int) (a >> i & 0xFF) - (int) (b >> i & 0xFF));
			r[rd] = sum;
			return;
		}
		}
		if (v != (int32_t) v) m->s.cpu.cpsr |= PSR_Q;
		r[rd] = (uint32_t) v;
		return;
	}
	uint64_t const both = (uint64_t) r[rd] << 32 | r[ra];
	uint64_t v;
	switch (op1) {
	case 0: v = (uint64_t) ((int64_t) (int32_t) a * (int32_t) b); break;
	case 1: r[rd] = !b ? 0 : a == 0x80000000 && b == ~0u ? a : (uint32_t) ((int32_t) a / (int32_t) b); return;
	case 2: v = (uint64_t) a * b; break;
	case 3: r[rd] = b ? a / b : 0; return;
	case 4:
		if (op2 >= 12) v = both + (uint64_t) ((int64_t) al * (op2 & 1 ? bh : bl) + (int64_t) ah * (op2 & 1 ? bl : bh));
		else if (op2 >= 8) v = both + (uint64_t) (int64_t) ((op2 & 2 ? ah : al) * (op2 & 1 ? bh : bl));
		else v = both + (uint64_t) ((int64_t) (int32_t) a * (int32_t) b);
		break;
	case 5: v = both + (uint64_t) ((int64_t) al * (op2 & 1 ? bh : bl) - (int64_t) ah * (op2 & 1 ? bl : bh)); break;
	case 6: v = op2 == 6 ? (uint64_t) a * b + r[rd] + r[ra] : both + (uint64_t) a * b; break;
	default: cmUndefined(m, at, op); return;
	}
	r[ra] = (uint32_t) v;
	r[rd] = (uint32_t) (v >> 32);
}

static void cmRegisters(struct GpArm* m, uint32_t at, uint32_t op) {   // FA: shifts by a register, extensions, the parallel ones
	uint32_t* const r = m->s.cpu.r;
	unsigned const rn = op >> 16 & 15, rd = op >> 8 & 15, rm = op & 15, op1 = op >> 20 & 15, op2 = op >> 4 & 15;
	uint32_t const a = r[rn], b = r[rm];
	if (op1 < 8 && !op2) {
		bool c = m->s.cpu.cpsr & PSR_C;
		uint32_t const v = cmShiftBy(a, op1 >> 1, b & 0xFF, &c);
		if (op1 & 1) {
			cmNz(m, v);
			cmCarry(m, c);
		}
		r[rd] = v;
	} else if (op1 < 6 && op2 & 8) {
		uint32_t const v = cmRor(b, (op2 & 3) * 8), base = rn == 15 ? 0 : a;
		switch (op1) {
		case 0: r[rd] = base + (uint32_t) (int16_t) v; break;
		case 1: r[rd] = base + (uint16_t) v; break;
		case 2: r[rd] = ((base + (uint32_t) (int8_t) v) & 0xFFFF) | ((base & 0xFFFF0000) + ((uint32_t) (int8_t) (v >> 16) << 16)); break;
		case 3: r[rd] = ((base + (v & 0xFF)) & 0xFFFF) | ((base & 0xFFFF0000) + ((v >> 16 & 0xFF) << 16)); break;
		case 4: r[rd] = base + (uint32_t) (int8_t) v; break;
		default: r[rd] = base + (v & 0xFF); break;
		}
	} else if (op1 >= 8 && !(op2 & 8)) {
		r[rd] = cmParallel(m, op1 & 7, op2 & 7, a, b);
	} else if (op1 == 8 && op2 >= 8 && op2 < 12) {   // QADD, QDADD, QSUB, QDSUB
		int32_t const n = op2 & 1 ? cmSaturate(m, 2 * (int64_t) (int32_t) a, INT32_MIN, INT32_MAX) : (int32_t) a;
		r[rd] = (uint32_t) cmSaturate(m, op2 & 2 ? (int64_t) (int32_t) b - n : (int64_t) (int32_t) b + n, INT32_MIN, INT32_MAX);
	} else if (op1 == 9 && op2 >= 8 && op2 < 12) {
		uint32_t v = 0;
		switch (op2 & 3) {
		case 0: v = __builtin_bswap32(b); break;
		case 1: v = (b >> 8 & 0x00FF00FF) | (b << 8 & 0xFF00FF00); break;
		case 2: for (unsigned i = 0; i < 32; i++) v |= (b >> i & 1) << (31 - i); break;
		default: v = (uint32_t) (int16_t) (b >> 8 & 0xFF) | (uint32_t) (int16_t) (uint16_t) (b << 8); break;
		}
		r[rd] = v;
	} else if (op1 == 10 && op2 == 8) {   // SEL
		uint32_t v = 0;
		for (unsigned i = 0; i < 4; i++) v |= (m->s.cm.ge >> i & 1 ? a : b) & 0xFFu << (8 * i);
		r[rd] = v;
	} else if (op1 == 11 && op2 == 8) {
		r[rd] = b ? (uint32_t) __builtin_clz(b) : 32;
	} else {
		cmUndefined(m, at, op);
	}
}

static uint32_t cmSpecialRead(struct GpArm* m, unsigned n) {
	switch (n) {
	case 0: case 1: case 2: case 3: return m->s.cpu.cpsr & 0xF8000000;
	case 5: case 6: case 7: return m->s.cm.exception;
	case 8: return m->s.cm.process ? m->s.cm.otherSp : m->s.cpu.r[13];
	case 9: return m->s.cm.process ? m->s.cpu.r[13] : m->s.cm.otherSp;
	case 16: return m->s.cm.primask;
	case 17: case 18: return m->s.cm.basepri;
	case 19: return m->s.cm.faultmask;
	case 20: return m->s.cm.control | (uint32_t) m->s.cm.fpUsed << 2;
	default: return 0;
	}
}

static void cmSpecialWrite(struct GpArm* m, unsigned n, uint32_t v) {
	switch (n) {
	case 0: case 1: case 2: case 3: m->s.cpu.cpsr = v & 0xF8000000; break;
	case 8: *(m->s.cm.process ? &m->s.cm.otherSp : &m->s.cpu.r[13]) = v & ~3u; break;
	case 9: *(m->s.cm.process ? &m->s.cpu.r[13] : &m->s.cm.otherSp) = v & ~3u; break;
	case 16: m->s.cm.primask = v & 1; break;
	case 17: m->s.cm.basepri = (uint8_t) v; break;
	case 18: if ((v & 0xFF) && (!m->s.cm.basepri || (v & 0xFF) < m->s.cm.basepri)) m->s.cm.basepri = (uint8_t) v; break;
	case 19: m->s.cm.faultmask = v & 1; break;
	case 20:
		m->s.cm.control = v & 3;
		m->s.cm.fpUsed = v >> 2 & 1;
		cmStackPick(m, cmOnProcess(m));
		break;
	default: break;
	}
	m->s.cm.look = true;
}

// The floating point unit: single precision, 32 registers that double as 16 pairs. Every result goes through cmFpPut,
// so a multiply and add keep their two roundings whatever the compiler makes of them, and all of its NaNs are the one
static inline float cmFp(const struct GpArm* m, unsigned i) {
	float v;
	memcpy(&v, &m->s.cm.fp[i], 4);
	return v;
}

static inline uint32_t cmFpBits(float v) {
	uint32_t b;
	memcpy(&b, &v, 4);
	return (b & 0x7FFFFFFF) > 0x7F800000 ? 0x7FC00000 : b;
}

static inline float cmFpRound(float v) {   // (as a result is kept: see above)
	uint32_t const b = cmFpBits(v);
	memcpy(&v, &b, 4);
	return v;
}

static inline void cmFpPut(struct GpArm* m, unsigned i, float v) {
	m->s.cm.fp[i] = cmFpBits(v);
}

static uint32_t cmFpToInt(struct GpArm* m, float v, bool sign, unsigned bits, unsigned round) {
	if (v != v) return 0;
	double d = v;
	d = round == 0 ? nearbyint(d) : round == 1 ? ceil(d) : round == 2 ? floor(d) : trunc(d);
	double const high = ldexp(1, (int) (bits - sign)) - 1, low = sign ? -ldexp(1, (int) bits - 1) : 0;
	if (d > high) d = high;
	else if (d < low) d = low;
	(void) m;
	return (uint32_t) (int64_t) d;
}

static void cmFpCompare(struct GpArm* m, float a, float b) {
	uint32_t const f = a == b ? 6 : a < b ? 8 : a > b ? 2 : 3;
	m->s.cm.fpStatus = (m->s.cm.fpStatus & 0x0FFFFFFF) | f << 28;
}

// EC to EE with coprocessor 10 or 11; false for what it doesn't have
static bool cmFloat(struct GpArm* m, uint32_t at, uint32_t op) {
	uint32_t* const r = m->s.cpu.r;
	uint32_t* const s = m->s.cm.fp;
	bool const pair = op >> 8 & 1;
	unsigned const rn = op >> 16 & 15, rt = op >> 12 & 15, vm = op & 15;
	unsigned const d = pair ? ((op >> 22 & 1) << 4 | rt) * 2 : rt << 1 | (op >> 22 & 1);
	if (m->s.cm.fpContext >> 31) m->s.cm.fpUsed = true;
	if ((op >> 24 & 0xF) < 0xE) {
		bool const load = op >> 20 & 1, up = op >> 23 & 1, back = op >> 21 & 1;
		uint32_t const by = (op & 0xFF) * 4, base = rn == 15 ? (at + 4) & ~3u : r[rn];
		if ((op >> 21 & 0xF) == 2) {   // two registers to or from a pair, or two singles in a row
			unsigned const n = pair ? ((op >> 5 & 1) << 4 | vm) * 2 : vm << 1 | (op >> 5 & 1);
			if (n > 30) return false;
			if (load) {
				r[rt] = s[n];
				r[rn] = s[n + 1];
			} else {
				s[n] = r[rt];
				s[n + 1] = r[rn];
			}
			return true;
		}
		if (d > 31) return false;
		unsigned count = op & 0xFF;
		uint32_t p = up ? base : base - by;
		if ((op >> 24 & 1) && !back) {   // one, at an offset
			count = pair ? 2 : 1;
			p = up ? base + by : base - by;
		} else {
			count &= pair ? ~1u : ~0u;
			if (back) r[rn] = up ? base + by : base - by;
		}
		for (unsigned i = 0; i < count && d + i < 32; i++, p += 4) {
			if (load) s[d + i] = busRead(m, p, 4);
			else busWrite(m, p, s[d + i], 4);
		}
		return true;
	}
	if (op >> 4 & 1) {   // one register
		unsigned const what = op >> 21 & 7;
		bool const out = op >> 20 & 1;
		if (!pair && what == 7) {   // the status
			if (rn != 1) return false;
			if (!out) m->s.cm.fpStatus = r[rt];
			else if (rt == 15) m->s.cpu.cpsr = (m->s.cpu.cpsr & 0x0FFFFFFF) | (m->s.cm.fpStatus & 0xF0000000);
			else r[rt] = m->s.cm.fpStatus;
			return true;
		}
		unsigned const n = pair ? ((op >> 7 & 1) << 4 | rn) * 2 + (what & 1) : rn << 1 | (op >> 7 & 1);
		if (n > 31 || what > (pair ? 1u : 0u)) return false;
		if (out) r[rt] = s[n];
		else s[n] = r[rt];
		return true;
	}
	if (pair) return false;
	unsigned const mm = vm << 1 | (op >> 5 & 1);
	float const a = cmFp(m, rn << 1 | (op >> 7 & 1)), b = cmFp(m, mm), c = cmFp(m, d);
	bool const other = op >> 6 & 1;
	switch ((op >> 20 & 0xB)) {
	case 0x0: cmFpPut(m, d, other ? c - cmFpRound(a * b) : c + cmFpRound(a * b)); return true;
	case 0x1: cmFpPut(m, d, other ? -c - cmFpRound(a * b) : cmFpRound(a * b) - c); return true;
	case 0x2: cmFpPut(m, d, other ? -(a * b) : a * b); return true;
	case 0x3: cmFpPut(m, d, other ? a - b : a + b); return true;
	case 0x8:
		if (other) return false;
		cmFpPut(m, d, a / b);
		return true;
	case 0x9: cmFpPut(m, d, fmaf(other ? -a : a, b, -c)); return true;
	case 0xA: cmFpPut(m, d, fmaf(other ? -a : a, b, c)); return true;
	default: break;
	}
	bool const top = op >> 7 & 1;
	if (!other) {   // a constant: its sign, three bits of exponent and four of fraction
		uint32_t const i = rn << 4 | vm;
		s[d] = (i & 0x80) << 24 | (i & 0x40 ? 0x3E000000u : 0x40000000u) | (i & 0x3F) << 19;
		return true;
	}
	switch (rn) {
	case 0: s[d] = top ? s[mm] & 0x7FFFFFFF : s[mm]; return true;
	case 1:
		if (top) cmFpPut(m, d, sqrtf(b));
		else s[d] = s[mm] ^ 0x80000000;
		return true;
	case 4: cmFpCompare(m, c, b); return true;
	case 5: cmFpCompare(m, c, 0); return true;
	case 8: cmFpPut(m, d, top ? (float) (int32_t) s[mm] : (float) s[mm]); return true;
	case 12: case 13: s[d] = cmFpToInt(m, b, rn & 1, 32, top ? 3 : m->s.cm.fpStatus >> 22 & 3); return true;
	case 10: case 11: case 14: case 15: {   // to and from fixed point, 16 or 32 bits, in place
		unsigned const bits = top ? 32 : 16;
		int const part = (int) bits - (int) (vm << 1 | (op >> 5 & 1));
		bool const sign = !(rn & 1);
		if (rn < 12) {
			double const v = sign ? (bits == 16 ? (double) (int16_t) s[d] : (double) (int32_t) s[d]) : bits == 16 ? (double) (uint16_t) s[d] : (double) s[d];
			cmFpPut(m, d, (float) ldexp(v, -part));
		} else {
			double const v = ldexp((double) c, part);
			double const high = ldexp(1, (int) bits - sign) - 1, low = sign ? -ldexp(1, (int) bits - 1) : 0;
			s[d] = v != v ? 0 : (uint32_t) (int64_t) (v > high ? high : v < low ? low : trunc(v));
		}
		return true;
	}
	default: return false;   // (half precision)
	}
}

static void cmWide(struct GpArm* m, uint32_t at, uint32_t op) {
	if ((op & 0xFC000E00) == 0xEC000A00 && op >> 24 != 0xEF) {
		if (!cmFloat(m, at, op)) cmUndefined(m, at, op);
		return;
	}
	uint32_t* const r = m->s.cpu.r;
	unsigned const rn = op >> 16 & 15, rt = op >> 12 & 15, rd = op >> 8 & 15, rm = op & 15;
	bool c = m->s.cpu.cpsr & PSR_C;
	uint32_t const here = at + 4;   // what r15 reads as
	r[15] = here;
	uint32_t const a = r[rn];
	r[15] = at + 4;
	switch (op >> 25 & 0xF) {
	case 0x4:   // E8 and E9: many registers, pairs, exclusives and table branches
		if (!(op >> 22 & 1)) {
			uint32_t const list = op & 0xFFFF, n = (uint32_t) __builtin_popcount(list) * 4;
			bool const down = (op >> 23 & 3) == 2, load = op >> 20 & 1, back = op >> 21 & 1;
			uint32_t p = down ? a - n : a, to = 0;
			if (back) r[rn] = down ? a - n : a + n;
			for (unsigned i = 0; i < 16; i++) {
				if (!(list >> i & 1)) continue;
				if (!load) busWrite(m, p, r[i], 4);
				else if (i == 15) to = busRead(m, p, 4);
				else r[i] = busRead(m, p, 4);
				p += 4;
			}
			if (load && list >> 15) cmGo(m, to);
			return;
		}
		if (!(op >> 24 & 1) && !(op >> 21 & 1)) {
			bool const load = op >> 20 & 1;
			if (!(op >> 23 & 1)) {   // LDREX and STREX
				uint32_t const p = a + (op & 0xFF) * 4;
				if (load) {
					r[rt] = busRead(m, p, 4);
					m->s.cm.exclusive = true;
				} else {
					r[rd] = !m->s.cm.exclusive;
					if (m->s.cm.exclusive) busWrite(m, p, r[rt], 4);
					m->s.cm.exclusive = false;
				}
				return;
			}
			unsigned const kind = op >> 4 & 15;
			if (kind < 2 && load) {   // TBB and TBH
				uint32_t const v = kind ? cmLoad(m, a + r[rm] * 2, 2, false) : busRead(m, a + r[rm], 1);
				r[15] = here + 2 * v;
				return;
			}
			if (kind == 4 || kind == 5) {
				unsigned const size = kind == 4 ? 1 : 2;
				if (load) {
					r[rt] = busRead(m, a, (int) size);
					m->s.cm.exclusive = true;
				} else {
					r[rm] = !m->s.cm.exclusive;
					if (m->s.cm.exclusive) cmStore(m, a, r[rt], size);
					m->s.cm.exclusive = false;
				}
				return;
			}
			break;
		} else {   // LDRD and STRD
			uint32_t const by = (op & 0xFF) * 4, moved = op >> 23 & 1 ? a + by : a - by, base = rn == 15 ? a & ~3u : a;
			uint32_t const p = op >> 24 & 1 ? (rn == 15 ? (op >> 23 & 1 ? base + by : base - by) : moved) : base;
			if (op >> 20 & 1) {
				uint32_t const v = busRead(m, p, 4), w = busRead(m, p + 4, 4);
				if (op >> 21 & 1) r[rn] = moved;
				r[rt] = v;
				r[rd] = w;
			} else {
				busWrite(m, p, r[rt], 4);
				busWrite(m, p + 4, r[rd], 4);
				if (op >> 21 & 1) r[rn] = moved;
			}
			return;
		}
	case 0x5: {   // EA and EB: data processing with a shifted register
		unsigned const n = (op >> 12 & 7) << 2 | (op >> 6 & 3), type = op >> 4 & 3, code = op >> 21 & 15;
		if (code == 6) {   // PKHBT and PKHTB
			uint32_t const b = cmShift(r[rm], type, n, &c);
			r[rd] = type ? (a & 0xFFFF0000) | (b & 0xFFFF) : (b & 0xFFFF0000) | (a & 0xFFFF);
			return;
		}
		uint32_t const b = cmShift(r[rm], type, n, &c);
		cmData(m, code, op >> 20 & 1, rd, rn, b, c);
		return;
	}
	case 0x8: case 0x9: case 0xA: case 0xB: break;   // F0 to F7: below
	case 0xC:   // F8 and F9: single loads and stores
	{
		unsigned const size = 1u << (op >> 21 & 3);
		bool const load = op >> 20 & 1, sign = op >> 24 & 1;
		if (size == 8) break;
		uint32_t p, moved = a;
		bool back = false;
		if (rn == 15) {
			p = op >> 23 & 1 ? (a & ~3u) + (op & 0xFFF) : (a & ~3u) - (op & 0xFFF);
		} else if (op >> 23 & 1) {
			p = a + (op & 0xFFF);
		} else if (!(op >> 11 & 1)) {
			p = a + (r[rm] << (op >> 4 & 3));
		} else {
			moved = op >> 9 & 1 ? a + (op & 0xFF) : a - (op & 0xFF);
			p = op >> 10 & 1 ? moved : a;
			back = op >> 8 & 1;
		}
		if (load) {
			if (rt == 15 && size != 4) return;   // a preload
			uint32_t const v = cmLoad(m, p, size, sign);
			if (back) r[rn] = moved;
			cmLoaded(m, rt, v);
		} else {
			cmStore(m, p, r[rt], size);
			if (back) r[rn] = moved;
		}
		return;
	}
	case 0xD:
		if (op >> 24 & 1) cmMultiply(m, at, op);
		else cmRegisters(m, at, op);
		return;
	default: cmUndefined(m, at, op); return;
	}
	if ((op >> 27) != 0x1E) {
		cmUndefined(m, at, op);
		return;
	}
	if (!(op >> 15 & 1)) {   // data processing with a constant
		uint32_t const i12 = (op >> 26 & 1) << 11 | (op >> 12 & 7) << 8 | (op & 0xFF);
		if (!(op >> 25 & 1)) {
			uint32_t const b = cmImmediate(i12, &c);
			cmData(m, op >> 21 & 15, op >> 20 & 1, rd, rn, b, c);
			return;
		}
		uint32_t const lsb = (op >> 12 & 7) << 2 | (op >> 6 & 3), width = op & 31;
		switch (op >> 20 & 31) {
		case 0x00: r[rd] = (rn == 15 ? a & ~3u : a) + i12; return;
		case 0x0A: r[rd] = (rn == 15 ? a & ~3u : a) - i12; return;
		case 0x04: r[rd] = rn << 12 | i12; return;                              // MOVW
		case 0x0C: r[rd] = (r[rd] & 0xFFFF) | (rn << 12 | i12) << 16; return;   // MOVT
		case 0x10: case 0x12: case 0x18: case 0x1A: {
			bool const isUnsigned = op >> 23 & 1, arithmetic = op >> 21 & 1;
			if (arithmetic && !lsb) {   // on both halves
				int32_t const top = isUnsigned ? (1 << (width & 15)) - 1 : (1 << (width & 15)) - 1, low = isUnsigned ? 0 : -top - 1;
				r[rd] = ((uint32_t) cmSaturate(m, (int16_t) a, low, top) & 0xFFFF) | (uint32_t) cmSaturate(m, (int32_t) a >> 16, low, top) << 16;
				return;
			}
			int32_t const v = (int32_t) cmShift(a, arithmetic ? SHIFT_ASR : SHIFT_LSL, lsb, &c);
			int64_t const top = isUnsigned ? (1LL << width) - 1 : (1LL << width) - 1;
			r[rd] = (uint32_t) cmSaturate(m, v, isUnsigned ? 0 : -top - 1, top);
			return;
		}
		case 0x14: r[rd] = (uint32_t) ((int32_t) (a << (31 - lsb - width)) >> (31 - width)); return;   // SBFX
		case 0x1C: r[rd] = a << (31 - lsb - width) >> (31 - width); return;                            // UBFX
		case 0x16: {   // BFI and BFC
			if (width < lsb) break;
			uint32_t const mask = (width - lsb == 31 ? ~0u : (1u << (width - lsb + 1)) - 1) << lsb;
			r[rd] = (r[rd] & ~mask) | (rn == 15 ? 0 : a << lsb & mask);
			return;
		}
		default: break;
		}
		cmUndefined(m, at, op);
		return;
	}
	uint32_t const s = op >> 26 & 1, j1 = op >> 13 & 1, j2 = op >> 11 & 1;
	if (op >> 12 & 1) {   // B and BL, the long way
		uint32_t const i1 = !(j1 ^ s), i2 = !(j2 ^ s);
		uint32_t const by = (s ? 0xFF000000 : 0) | i1 << 23 | i2 << 22 | (op >> 16 & 0x3FF) << 12 | (op & 0x7FF) << 1;
		if (op >> 14 & 1) r[14] = here | 1;
		r[15] = here + by;
		return;
	}
	if ((op >> 23 & 7) != 7) {   // a branch on a condition
		uint32_t const by = (s ? 0xFFF00000 : 0) | j2 << 19 | j1 << 18 | (op >> 16 & 0x3F) << 12 | (op & 0x7FF) << 1;
		if (cmCond(m, op >> 22 & 15)) r[15] = here + by;
		return;
	}
	switch (op >> 20 & 0x7F) {
	case 0x38: case 0x39: cmSpecialWrite(m, op & 0xFF, a); return;
	case 0x3A: return;   // hints, 32 bits long
	case 0x3B:           // CLREX and the barriers
		if ((op >> 4 & 15) == 2) m->s.cm.exclusive = false;
		return;
	case 0x3E: case 0x3F: r[rd] = cmSpecialRead(m, op & 0xFF); return;
	default: cmUndefined(m, at, op); return;
	}
}

static void cmNarrow(struct GpArm* m, uint32_t at, uint32_t op, bool flags) {   // (flags: not in an IT block)
	uint32_t* const r = m->s.cpu.r;
	unsigned const rd = op & 7, rn = op >> 3 & 7, rm = op >> 6 & 7, r8 = op >> 8 & 7;
	uint32_t const here = at + 4;
	bool c = m->s.cpu.cpsr & PSR_C;
	switch (op >> 11) {
	case 0x00: case 0x01: case 0x02: {
		uint32_t const v = cmShift(r[rn], op >> 11, op >> 6 & 31, &c);
		if (flags) {
			cmNz(m, v);
			cmCarry(m, c);
		}
		r[rd] = v;
		return;
	}
	case 0x03: {
		uint32_t const b = op >> 10 & 1 ? rm : r[rm];
		r[rd] = op >> 9 & 1 ? cmAdd(m, r[rn], ~b, true, flags) : cmAdd(m, r[rn], b, false, flags);
		return;
	}
	case 0x04:
		r[r8] = op & 0xFF;
		if (flags) cmNz(m, r[r8]);
		return;
	case 0x05: cmAdd(m, r[r8], ~(op & 0xFF), true, true); return;
	case 0x06: r[r8] = cmAdd(m, r[r8], op & 0xFF, false, flags); return;
	case 0x07: r[r8] = cmAdd(m, r[r8], ~(op & 0xFF), true, flags); return;
	case 0x08:
		if (op >> 10 & 1) {   // with the high registers
			unsigned const hd = rd | (op >> 4 & 8), hm = op >> 3 & 15;
			uint32_t const b = hm == 15 ? here : r[hm], a = hd == 15 ? here : r[hd];
			switch (op >> 8 & 3) {
			case 0: if (hd == 15) r[15] = (a + b) & ~1u; else r[hd] = a + b; return;
			case 1: cmAdd(m, a, ~b, true, true); return;
			case 2: if (hd == 15) r[15] = b & ~1u; else r[hd] = b; return;
			default:
				if (op >> 7 & 1) r[14] = (at + 2) | 1;
				cmGo(m, b);
				return;
			}
		} else {
			uint32_t const a = r[rd], b = r[rn];
			uint32_t v;
			switch (op >> 6 & 15) {
			case 0: v = a & b; break;
			case 1: v = a ^ b; break;
			case 2: v = cmShiftBy(a, SHIFT_LSL, b & 0xFF, &c); break;
			case 3: v = cmShiftBy(a, SHIFT_LSR, b & 0xFF, &c); break;
			case 4: v = cmShiftBy(a, SHIFT_ASR, b & 0xFF, &c); break;
			case 5: r[rd] = cmAdd(m, a, b, c, flags); return;
			case 6: r[rd] = cmAdd(m, a, ~b, c, flags); return;
			case 7: v = cmShiftBy(a, SHIFT_ROR, b & 0xFF, &c); break;
			case 8: cmNz(m, a & b); return;
			case 9: r[rd] = cmAdd(m, 0, ~b, true, flags); return;
			case 10: cmAdd(m, a, ~b, true, true); return;
			case 11: cmAdd(m, a, b, false, true); return;
			case 12: v = a | b; break;
			case 13: v = a * b; break;
			case 14: v = a & ~b; break;
			default: v = ~b; break;
			}
			if (flags) {
				cmNz(m, v);
				cmCarry(m, c);
			}
			r[rd] = v;
			return;
		}
	case 0x09: r[r8] = busRead(m, (here & ~3u) + (op & 0xFF) * 4, 4); return;
	case 0x0A: case 0x0B: {
		uint32_t const p = r[rn] + r[rm];
		switch (op >> 9 & 7) {
		case 0: cmStore(m, p, r[rd], 4); return;
		case 1: cmStore(m, p, r[rd], 2); return;
		case 2: cmStore(m, p, r[rd], 1); return;
		case 3: r[rd] = cmLoad(m, p, 1, true); return;
		case 4: r[rd] = cmLoad(m, p, 4, false); return;
		case 5: r[rd] = cmLoad(m, p, 2, false); return;
		case 6: r[rd] = cmLoad(m, p, 1, false); return;
		default: r[rd] = cmLoad(m, p, 2, true); return;
		}
	}
	case 0x0C: cmStore(m, r[rn] + (op >> 6 & 31) * 4, r[rd], 4); return;
	case 0x0D: r[rd] = cmLoad(m, r[rn] + (op >> 6 & 31) * 4, 4, false); return;
	case 0x0E: cmStore(m, r[rn] + (op >> 6 & 31), r[rd], 1); return;
	case 0x0F: r[rd] = cmLoad(m, r[rn] + (op >> 6 & 31), 1, false); return;
	case 0x10: cmStore(m, r[rn] + (op >> 6 & 31) * 2, r[rd], 2); return;
	case 0x11: r[rd] = cmLoad(m, r[rn] + (op >> 6 & 31) * 2, 2, false); return;
	case 0x12: cmStore(m, r[13] + (op & 0xFF) * 4, r[r8], 4); return;
	case 0x13: r[r8] = cmLoad(m, r[13] + (op & 0xFF) * 4, 4, false); return;
	case 0x14: r[r8] = (here & ~3u) + (op & 0xFF) * 4; return;
	case 0x15: r[r8] = r[13] + (op & 0xFF) * 4; return;
	case 0x16: case 0x17:
		switch (op >> 8 & 15) {
		case 0x0: r[13] = op >> 7 & 1 ? r[13] - (op & 0x7F) * 4 : r[13] + (op & 0x7F) * 4; return;
		case 0x1: case 0x3: case 0x9: case 0xB:   // CBZ and CBNZ
			if ((r[rd] == 0) != (op >> 11 & 1)) r[15] = here + ((op >> 9 & 1) << 6 | (op >> 3 & 31) << 1);
			return;
		case 0x2: {
			uint32_t const v = r[rn];
			r[rd] = !(op >> 6 & 3) ? (uint32_t) (int16_t) v : (op >> 6 & 3) == 1 ? (uint32_t) (int8_t) v : (op >> 6 & 3) == 2 ? v & 0xFFFF : v & 0xFF;
			return;
		}
		case 0x4: case 0x5: {   // PUSH
			uint32_t const list = (op & 0xFF) | (op >> 8 & 1) << 14;
			uint32_t p = r[13] -= (uint32_t) __builtin_popcount(list) * 4;
			for (unsigned i = 0; i < 15; i++) if (list >> i & 1) busWrite(m, p, r[i], 4), p += 4;
			return;
		}
		case 0x6:
			if ((op & 0xE8) == 0x60) {   // CPS
				if (op & 2) m->s.cm.primask = op >> 4 & 1;
				if (op & 1) m->s.cm.faultmask = op >> 4 & 1;
				m->s.cm.look = true;
				return;
			}
			break;
		case 0xA: {
			uint32_t const v = r[rn];
			if ((op >> 6 & 3) == 2) break;
			r[rd] = !(op >> 6 & 3) ? __builtin_bswap32(v) : (op >> 6 & 3) == 1 ? (v >> 8 & 0x00FF00FF) | (v << 8 & 0xFF00FF00)
			      : (uint32_t) (int16_t) (uint16_t) (v >> 8 & 0xFF) | (uint32_t) (int16_t) (uint16_t) (v << 8);
			if ((op >> 6 & 3) == 3) r[rd] = (uint32_t) (int16_t) (uint16_t) ((v >> 8 & 0xFF) | v << 8);
			return;
		}
		case 0xC: case 0xD: {   // POP
			uint32_t p = r[13], to = 0;
			for (unsigned i = 0; i < 8; i++) if (op >> i & 1) r[i] = busRead(m, p, 4), p += 4;
			if (op >> 8 & 1) to = busRead(m, p, 4), p += 4;
			r[13] = p;
			if (op >> 8 & 1) cmGo(m, to);
			return;
		}
		case 0xF:
			if (op & 15) m->s.cm.it = (uint8_t) op;
			else if ((op >> 4 & 15) == 3 || (op >> 4 & 15) == 2) m->s.cpu.halted = true, m->s.cm.look = true;   // WFI and WFE
			return;
		default: break;
		}
		cmUndefined(m, at, op);
		return;
	case 0x18: case 0x19: {
		uint32_t p = r[r8];
		bool const load = op >> 11 & 1;
		for (unsigned i = 0; i < 8; i++) {
			if (!(op >> i & 1)) continue;
			if (load) r[i] = busRead(m, p, 4);
			else busWrite(m, p, r[i], 4);
			p += 4;
		}
		if (!load || !(op >> r8 & 1)) r[r8] = p;
		return;
	}
	case 0x1A: case 0x1B: {
		unsigned const cond = op >> 8 & 15;
		if (cond == 15) cmPend(m, CM_SVC, true);
		else if (cond == 14) cmUndefined(m, at, op);
		else if (cmCond(m, cond)) r[15] = here + ((uint32_t) (int8_t) op << 1);
		return;
	}
	default: r[15] = here + ((op & 0x7FF) << 1 | (op & 0x400 ? 0xFFFFF000 : 0)); return;   // B
	}
}

// The two halfwords at an address: where the program was fetched from last is kept, a page at a time
static inline uint32_t cmFetch(struct GpArm* m, uint32_t at) {
	if (at >> 12 != m->codePage || !m->code) {
		m->code = memAt(m, at & ~0xFFFu);
		m->codePage = at >> 12;
	}
	if (!m->code || (at & 0xFFF) > 0xFFC) return busRead(m, at, 2) << 16 | busRead(m, at + 2, 2);
	uint16_t half[2];
	memcpy(half, m->code + (at & 0xFFF), 4);
	return (uint32_t) half[0] << 16 | half[1];
}

static inline void cmStep(struct GpArm* m) {
	struct GpArmCpu* const c = &m->s.cpu;
	uint32_t const at = c->r[15], op = cmFetch(m, at);
	bool const wide = op >> 27 > 0x1C;
	uint8_t const it = m->s.cm.it;
	c->r[15] = at + (wide ? 4 : 2);
	if (it) {
		m->s.cm.it = it & 7 ? (uint8_t) ((it & 0xE0) | (it << 1 & 0x1F)) : 0;
		if (!cmCond(m, it >> 4)) return;
	}
	if (wide) cmWide(m, at, op);
	else cmNarrow(m, at, op >> 16, !it);
}

// The instructions left (m->left), or fewer if it halts. A device access may shorten that as it goes
static __attribute__((noinline)) void cmRun(struct GpArm* m) {
	bool compiled = m->cmJit;
	while (m->left > 0) {
		if (m->s.irqLines != m->s.cm.sources) cmSources(m);
		if (m->s.cm.look) cmInterrupts(m);
		if (m->s.cpu.halted) return;
		if (compiled && !m->s.cm.it) {
			compiled = !cmJitRun(m);
			if (m->left <= 0) return;
		}
		m->left--;
		cmStep(m);
	}
}

// The block of the first stage, 0 if there's none and so no Cortex-M: the first to begin with its vectors, a stack and
// handlers in SDRAM, the handlers' addresses odd. The header (its pages at 0x10) doesn't tell: ARM9 boards have the same
static unsigned cmFirstStage(const struct GpArm* m) {
	size_t const stride = m->nandPage + m->nandSpare;
	if (m->nandSize < 64 * stride || memcmp(m->nand, "NAND\x12\x05", 6)) return 0;
	unsigned const pages = m->nand[0x10] | m->nand[0x11] << 8;
	for (unsigned b = 1; b < 64 && (size_t) (b * 64 + pages) * stride <= m->nandSize; b++) {
		uint8_t const* const p = m->nand + b * 64 * stride;
		if (!p[3] && !(p[0] & 3) && p[2] && (p[4] & 1) && !p[7] && (p[8] & 1) && !p[11] && (p[12] & 1) && !p[15] && p[6] == p[10]) return b;
	}
	return 0;
}

static void cmReset(struct GpArm* m, uint32_t vectors) {
	m->s.cm.fpContext = 0xC0000000;
	memset(&m->s.cm, 0, sizeof m->s.cm);
	m->s.cm.vectors = vectors;
	m->s.cpu.cpsr = 0;
	m->s.cpu.r[13] = busRead(m, vectors, 4) & ~3u;
	m->s.cpu.r[14] = ~0u;
	m->s.cpu.r[15] = busRead(m, vectors + 4, 4) & ~1u;
}
