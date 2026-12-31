/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

// What the ARM926's compiled code needs of the machine. There is no memory unit to speak of: the SDRAM and the chip's own RAM are
// where they are. What isn't memory is left to the interpreter, which has the clocks right to the instruction, but for the few
// registers below that programs use all the time

static uint8_t* a9Page(struct GpArm* m, uint32_t va, bool write) {
	uint8_t* const host = memAt(m, va & ~0xFFFu);
	if (!host || (write && (size_t) (host - m->ram) < GPARM_SDRAM && m->codePages[(host - m->ram) >> 12])) return NULL;
	*(&m->pages->page[(m->s.cpu.cpsr & 0x1F) != MODE_USER][write][va >> 12 & (GPARM_JIT_PAGES - 1)]) = (struct GpArmPage) { va & ~0xFFFu, host - (va & ~0xFFFu) };
	return host - (va & ~0xFFFu);
}

static void a9ForgetPages(struct GpArm* m) {
	if (m->pages) for (unsigned i = 0; i < 4 * GPARM_JIT_PAGES; i++) (&m->pages->page[0][0][0])[i].tag = 0xFFF;
}

void plxForgetWrites(struct GpArm* m, const uint8_t* host) {
	for (unsigned i = 0; i < 2 * GPARM_JIT_PAGES; i++) {
		struct GpArmPage* const page = &m->pages->page[i / GPARM_JIT_PAGES][1][i % GPARM_JIT_PAGES];
		if (page->tag != 0xFFF && page->host + page->tag == host) page->tag = 0xFFF;
	}
}

struct PlxMapped plxMapped(struct GpArm* m, uint32_t va) {
	(void) m, (void) va;
	return (struct PlxMapped) { 0 };
}

// (code only from the SDRAM: writes to it are looked at)
uint8_t* plxWholePage(struct GpArm* m, uint32_t va, bool write, bool privileged) {
	(void) write, (void) privileged;
	return GPARM_IN_SDRAM(va) ? m->ram + (va & (GPARM_SDRAM - 1) & ~0xFFFu) : NULL;
}

// A timer's count as it is at this instruction: the clocks are behind by the whole parts of the frame since then, in which it
// doesn't overflow (cmQuiet)
static bool a9Timer(const struct GpArm* m, unsigned t, uint32_t* v) {
	int32_t const left = plxJitWhen(m);
	if (left <= 0) return false;
	uint32_t const cycles = (uint32_t) (m->ahead - left) / 32 * 32, c = m->s.timerControl[t], part = m->s.timerPart[t];
	*v = m->s.timerCount[t];
	if (!(c & 0x2000)) return true;
	*v += (c & 15) < 2 ? (part + cycles) / (c & 1 ? 256 : 2) : (part + cycles * timerRate(c)) / 96000000;
	return true;
}

// The registers a read of which changes nothing, and that stay as they are till the clocks are moved on. (The interrupts raised
// don't: a timer's comes back then, if the program cleared it with the timer's own flag still set)
static bool a9Read(struct GpArm* m, uint32_t a, uint32_t* v) {
	if ((a & 0xFFFFFF1F) == 0xC0020010 && a < 0xC00200C0) return a9Timer(m, a >> 5 & 7, v);
	uint32_t const off = a & 0x7FFC;
	if ((a & 0xFFFF8000) != 0xD0500000 || off == 0x0E0 || (off >= 0x320 && off <= 0x330)) return false;
	*v = ioRead(m, a, 4);
	return true;
}

// The picture unit's, but for those that raise or clear interrupts, copy or draw
static bool a9Write(struct GpArm* m, uint32_t a, uint32_t v, uint32_t size) {
	uint32_t const off = a & 0x7FFC;
	if ((a & 0xFFFF8000) != 0xD0500000 || off == 0x188 || off == 0x18C || off == 0x1C8 || off == 0x1F0) return false;
	ioWrite(m, a, v, (int) size);
	return true;
}

uint64_t plxJitLoad(struct GpArm* m, uint32_t va, uint32_t size, uint32_t isSigned) {
	uint32_t v;
	if (va & (size - 1)) return 0;
	if (!memAt(m, va)) return size == 4 && a9Read(m, va, &v) ? 1ull << 32 | v : 0;
	a9Page(m, va, false);
	v = busRead(m, va, (int) size);
	if (isSigned) v = size == 1 ? (uint32_t) (int8_t) v : (uint32_t) (int16_t) v;
	return 1ull << 32 | v;
}

uint32_t plxJitStore(struct GpArm* m, uint32_t va, uint32_t v, uint32_t size) {
	uint8_t* const p = memAt(m, va);
	if (va & (size - 1)) return 0;
	if (!p) return a9Write(m, va, v, size);
	if (!a9Page(m, va, true) && plxJitHolds(m, (uint32_t) (p - m->ram), size)) return 0;
	memcpy(p, &v, size);
	return 1;
}

uint8_t* plxJitProbe(struct GpArm* m, uint32_t va, uint32_t write) { return a9Page(m, va, write); }

void plxDecode(struct Inst* in, uint32_t address, uint32_t opcode, bool thumb) {
	if (thumb) gparm_decodeThumb(in, address, (uint16_t) opcode);
	else gparm_decodeArm(in, address, opcode);
}

// One of the system's own instructions, unless an interrupt waits: which instruction it comes at is the interpreter's to say
bool plxJitSystemStep(struct GpArm* m, uint32_t address) {
	if (irqLine(m) || fiqLine(m)) return false;
	struct GpArmCpu* const cpu = &m->s.cpu;
	bool const thumb = cpu->cpsr & PSR_T;
	uint32_t const width = thumb ? 2 : 4, opcode = codeRead(m, address, (int) width);
	struct Inst* const in = ARM_DECODED(m, address);
	if (in->address != address || in->opcode != opcode || in->thumb != thumb) plxDecode(in, address, opcode, thumb);
	cpu->r[15] = address + 2 * width;
	cpu->irqMasked = cpu->cpsr & PSR_I;
	if (!jitQuickMsr(cpu, in)) gparm_stepExecute(m, in);
	return true;
}

void plxRefetch(struct GpArm* m) {
	gparm_stepRefetch(m);
	m->s.cpu.irqMasked = m->s.cpu.cpsr & PSR_I;
	m->s.cpu.fetchSeq = false;
}

static void a9Create(struct GpArm* m) {
	m->ram = m->sdram;
	m->pages = malloc(sizeof *m->pages);
	if (!m->pages) return;
	a9ForgetPages(m);
	plxJitCreate(m);
}

static void a9Flush(struct GpArm* m) {
	plxJitFlush(m);
	a9ForgetPages(m);
}
