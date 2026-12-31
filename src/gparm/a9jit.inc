/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

// What the ARM926's compiled code needs of the machine. There is no memory unit to speak of: the SDRAM and the chip's own RAM are
// where they are, and what isn't memory is left to the interpreter, which has the clocks right to the instruction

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

uint64_t plxJitLoad(struct GpArm* m, uint32_t va, uint32_t size, uint32_t isSigned) {
	if (va & (size - 1) || !a9Page(m, va, false)) return 0;
	uint32_t v = busRead(m, va, (int) size);
	if (isSigned) v = size == 1 ? (uint32_t) (int8_t) v : (uint32_t) (int16_t) v;
	return 1ull << 32 | v;
}

uint32_t plxJitStore(struct GpArm* m, uint32_t va, uint32_t v, uint32_t size) {
	uint8_t* const p = memAt(m, va);
	if (va & (size - 1) || !p) return 0;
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
	gparm_stepExecute(m, in);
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
