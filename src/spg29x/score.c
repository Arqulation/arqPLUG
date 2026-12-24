/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "score.h"

#include <string.h>

// The S+core 7 interpreter. Where the model it is compared with is doubtful (docs/notes/score.md
// section 5), it does what the instruction plainly means: add and subtract with carry give the true
// 33-bit carry, a shift by 0 leaves the carry alone, an interrupt starts a fresh step at its vector,
// and the instructions the model stops on are given a meaning (rotates) or do nothing.

enum {
	CAUSE_PARITY = 6, CAUSE_SYSCALL = 7, CAUSE_RI = 9, CAUSE_TRAP = 10, CAUSE_CEE = 16, CAUSE_IRQ = 20
};

struct Run {
	struct Score* c;
	void* bus;
	uint32_t ia;    // the address of the instruction running
	uint32_t npc;   // where the next one is (2 or 4 on)
};

static inline uint32_t sext(uint32_t v, unsigned bits) {
	uint32_t const m = 1u << (bits - 1);
	v &= (m << 1) - 1;
	return (v ^ m) - m;
}

static inline uint32_t rd32(struct Run* x, uint32_t a) {
	return scoreRead32(x->bus, a & ~3u);
}
static inline uint32_t rd16(struct Run* x, uint32_t a) {
	return scoreRead16(x->bus, a & ~1u);
}
static inline uint32_t rd8(struct Run* x, uint32_t a) {
	return scoreRead8(x->bus, a);
}
static inline void wr32(struct Run* x, uint32_t a, uint32_t v) {
	scoreWrite32(x->bus, a & ~3u, v);
}
static inline void wr16(struct Run* x, uint32_t a, uint32_t v) {
	scoreWrite16(x->bus, a & ~1u, (uint16_t) v);
}
static inline void wr8(struct Run* x, uint32_t a, uint32_t v) {
	scoreWrite8(x->bus, a, (uint8_t) v);
}

// Flags
static inline void setFlag(struct Score* c, uint32_t f, bool on) {
	c->cr[SCORE_CR] = on ? c->cr[SCORE_CR] | f : c->cr[SCORE_CR] & ~f;
}
static inline bool flag(const struct Score* c, uint32_t f) {
	return (c->cr[SCORE_CR] & f) != 0;
}
static inline void setNZ(struct Score* c, uint32_t d) {
	setFlag(c, SCORE_Z, d == 0);
	setFlag(c, SCORE_N, d >> 31);
}
// d = a + b + carry
static uint32_t addFlags(struct Score* c, uint32_t a, uint32_t b, uint32_t carry, bool set) {
	uint64_t const wide = (uint64_t) a + b + carry;
	uint32_t const d = (uint32_t) wide;
	if (set) {
		setNZ(c, d);
		setFlag(c, SCORE_C, wide >> 32);
		setFlag(c, SCORE_V, ((a ^ d) & (b ^ d)) >> 31);
	}
	return d;
}
// d = a - b - borrow; C set means no borrow
static uint32_t subFlags(struct Score* c, uint32_t a, uint32_t b, uint32_t borrow, bool set) {
	uint32_t const d = a - b - borrow;
	if (set) {
		setNZ(c, d);
		setFlag(c, SCORE_C, (uint64_t) a >= (uint64_t) b + borrow);
		setFlag(c, SCORE_V, ((a ^ b) & (a ^ d)) >> 31);
	}
	return d;
}

// Condition codes. In a branch, code 14 counts the loop register down and branches while it was
// not yet 0; elsewhere it only tests it.
static bool cond(struct Score* c, unsigned code, bool branch) {
	uint32_t const f = c->cr[SCORE_CR];
	bool const C = f & SCORE_C, Z = f & SCORE_Z, N = f & SCORE_N, V = f & SCORE_V;
	switch (code & 15) {
	case 0: return C;
	case 1: return !C;
	case 2: return C && !Z;
	case 3: return !C || Z;
	case 4: return Z;
	case 5: return !Z;
	case 6: return !Z && N == V;
	case 7: return Z || N != V;
	case 8: return N == V;
	case 9: return N != V;
	case 10: return N;
	case 11: return !N;
	case 12: return V;
	case 13: return !V;
	case 14:
		if (c->sr[0] == 0) {
			return false;
		}
		if (branch) {
			c->sr[0]--;
		}
		return true;
	default: return true;
	}
}

// Exceptions bank the status and flag registers' low bits one level up and clear them
static void enter(struct Run* x, unsigned cause) {
	struct Score* const c = x->c;
	c->cr[SCORE_ECR] = (c->cr[SCORE_ECR] & ~31u) | cause;
	c->cr[SCORE_PSR] = (c->cr[SCORE_PSR] & ~15u) | ((c->cr[SCORE_PSR] & 3) << 2);
	c->cr[SCORE_CR] = (c->cr[SCORE_CR] & ~0x3FFu) | ((c->cr[SCORE_CR] & 31) << 5);
	c->cr[SCORE_EPC] = x->ia & ~1u;
}
// sdbbp with a call number in r8 is the programs' way to reach a debugger on the host (their C
// library's write, read and open). The host here takes what is written and has nothing to read, so
// programs that report through it carry on as they would with one attached. scoreSemihostOut, if set,
// is given what is written.
void (*scoreSemihostOut)(const char* text, uint32_t length);
static void semihost(struct Score* c, void* bus) {
	uint32_t* const r = c->r;
	switch (r[8]) {
	case 2:   // write(file, buffer, length)
		if (scoreSemihostOut) {
			char text[256];
			uint32_t const n = r[6] < sizeof text ? r[6] : sizeof text;
			for (uint32_t i = 0; i < n; i++) text[i] = (char) scoreRead8(bus, r[5] + i);
			scoreSemihostOut(text, n);
		}
		r[4] = r[6];
		r[6] = 0;
		break;
	case 1:   // read: nothing
		r[4] = 0;
		r[6] = 0;
		break;
	default:
		break;
	}
}

static void exception(struct Run* x, unsigned cause) {
	enter(x, cause);
	if (cause == CAUSE_PARITY) {
		x->c->cr[SCORE_EMA] = x->c->cr[SCORE_EPC];
	}
	x->c->pc = (x->c->cr[SCORE_EXCPVEC] & 0xFFFF0000) + 0x200;
}
static void interrupt(struct Run* x, unsigned line) {
	struct Score* const c = x->c;
	enter(x, CAUSE_IRQ);
	c->cr[SCORE_ECR] = (c->cr[SCORE_ECR] & ~(63u << 18)) | (line << 18);
	c->pc = (c->cr[SCORE_EXCPVEC] & 0xFFFF0000) + 0x200 + line * ((c->cr[SCORE_EXCPVEC] & 1) ? 16 : 4);
}

// Shifts and rotates; s is 0-31. A shift by 0 leaves the carry as it was.
static uint32_t shiftOp(struct Score* c, unsigned kind, uint32_t a, unsigned s, bool set) {
	uint32_t d;
	bool carry = flag(c, SCORE_C);
	switch (kind) {
	case 0:   // sll
		d = a << s;
		if (s) carry = (a >> (32 - s)) & 1;
		break;
	case 2:   // srl
		d = a >> s;
		if (s) carry = (a >> (s - 1)) & 1;
		break;
	case 3:   // sra
		d = (uint32_t) ((int32_t) a >> s);
		if (s) carry = (a >> (s - 1)) & 1;
		break;
	case 4:   // ror
		d = s ? (a >> s) | (a << (32 - s)) : a;
		if (s) carry = d >> 31;
		break;
	case 5: {   // rorc, through the carry: 33 bits
		uint64_t v = ((uint64_t) carry << 32) | a;
		for (unsigned i = 0; i < s; i++) {
			v = (v >> 1) | ((v & 1) << 32);
		}
		d = (uint32_t) v;
		carry = (v >> 32) & 1;
		break;
	}
	case 6:   // rol
		d = s ? (a << s) | (a >> (32 - s)) : a;
		if (s) carry = d & 1;
		break;
	default: {   // rolc
		uint64_t v = ((uint64_t) carry << 32) | a;
		for (unsigned i = 0; i < s; i++) {
			v = ((v << 1) & 0x1FFFFFFFFull) | (v >> 32);
		}
		d = (uint32_t) v;
		carry = (v >> 32) & 1;
		break;
	}
	}
	if (set) {
		setNZ(c, d);
		setFlag(c, SCORE_C, carry);
	}
	return d;
}

// Group 0: register forms
static void special(struct Run* x, uint32_t ins) {
	struct Score* const c = x->c;
	unsigned const rD = (ins >> 20) & 31, rA = (ins >> 15) & 31, rB = (ins >> 10) & 31;
	bool const cu = ins & 1;
	uint32_t* const r = c->r;
	uint32_t const a = r[rA], b = r[rB];
	switch ((ins >> 1) & 63) {
	case 0x00: break;   // nop
	case 0x01: exception(x, CAUSE_SYSCALL); break;
	case 0x02:
		if (cond(c, rB, false)) exception(x, CAUSE_TRAP);
		break;
	case 0x03: semihost(c, x->bus); break;   // sdbbp
	case 0x04:   // br{cc}[l]
		if (cond(c, rB, true)) {
			if (cu) r[3] = x->ia + 4;
			c->pc = a;
		}
		break;
	case 0x05: break;   // pflush
	case 0x08: r[rD] = addFlags(c, a, b, 0, cu); break;
	case 0x09: r[rD] = addFlags(c, a, b, flag(c, SCORE_C), cu); break;
	case 0x0A: r[rD] = subFlags(c, a, b, 0, cu); break;
	case 0x0B: r[rD] = subFlags(c, a, b, !flag(c, SCORE_C), cu); break;
	case 0x0C:
	case 0x0D:   // cmp, cmpz
		if (cu) {
			uint32_t const d = subFlags(c, a, (ins & 2) ? 0 : b, 0, true);
			(void) d;
			if ((rD & 3) == 0) setFlag(c, SCORE_T, flag(c, SCORE_Z));
			else if ((rD & 3) == 1) setFlag(c, SCORE_T, flag(c, SCORE_N));
		}
		break;
	case 0x0F:   // neg
		r[rD] = subFlags(c, 0, b, 0, cu);
		break;
	case 0x10: r[rD] = a & b; if (cu) setNZ(c, r[rD]); break;
	case 0x11: r[rD] = a | b; if (cu) setNZ(c, r[rD]); break;
	case 0x12: r[rD] = ~a; if (cu) setNZ(c, r[rD]); break;
	case 0x13: r[rD] = a ^ b; if (cu) setNZ(c, r[rD]); break;
	case 0x14: r[rD] = a & ~(1u << rB); if (cu) setNZ(c, r[rD]); break;
	case 0x15: r[rD] = a | (1u << rB); if (cu) setNZ(c, r[rD]); break;
	case 0x16:   // bittst
		if (cu) {
			setFlag(c, SCORE_N, a >> 31);
			setFlag(c, SCORE_Z, !((a >> rB) & 1));
		}
		break;
	case 0x17: r[rD] = a ^ (1u << rB); if (cu) setNZ(c, r[rD]); break;
	case 0x18: r[rD] = shiftOp(c, 0, a, b & 31, cu); break;
	case 0x1A: r[rD] = shiftOp(c, 2, a, b & 31, cu); break;
	case 0x1B: r[rD] = shiftOp(c, 3, a, b & 31, cu); break;
	case 0x1C: r[rD] = shiftOp(c, 4, a, b & 31, cu); break;
	case 0x1D: r[rD] = shiftOp(c, 5, a, b & 31, cu); break;
	case 0x1E: r[rD] = shiftOp(c, 6, a, b & 31, cu); break;
	case 0x1F: r[rD] = shiftOp(c, 7, a, b & 31, cu); break;
	case 0x20: {
		int64_t const p = (int64_t) (int32_t) a * (int32_t) b;
		c->ceh = (uint32_t) ((uint64_t) p >> 32);
		c->cel = (uint32_t) p;
		break;
	}
	case 0x21: {
		uint64_t const p = (uint64_t) a * b;
		c->ceh = (uint32_t) (p >> 32);
		c->cel = (uint32_t) p;
		break;
	}
	case 0x22:
		if (b == 0) {
			exception(x, CAUSE_CEE);
		} else if (a == 0x80000000u && b == 0xFFFFFFFFu) {
			c->cel = 0x80000000u;
			c->ceh = 0;
		} else {
			c->cel = (uint32_t) ((int32_t) a / (int32_t) b);
			c->ceh = (uint32_t) ((int32_t) a % (int32_t) b);
		}
		break;
	case 0x23:
		if (b == 0) {
			exception(x, CAUSE_CEE);
		} else {
			c->cel = a / b;
			c->ceh = a % b;
		}
		break;
	case 0x24:   // mfce
		switch (rB & 3) {
		case 1: r[rD] = c->cel; break;
		case 2: r[rD] = c->ceh; break;
		case 3: r[rD] = c->ceh; r[rA] = c->cel; break;
		}
		break;
	case 0x25:   // mtce
		switch (rB & 3) {
		case 1: c->cel = r[rD]; break;
		case 2: c->ceh = r[rD]; break;
		case 3: c->ceh = r[rD]; c->cel = a; break;
		}
		break;
	case 0x28:
		if (rB < 3) r[rD] = c->sr[rB];
		break;
	case 0x29:
		if (rB < 3) c->sr[rB] = a;
		break;
	case 0x2A: setFlag(c, SCORE_T, cond(c, rB, false)); break;
	case 0x2B:
		if ((rB & 15) != 14 && cond(c, rB, false)) r[rD] = a;
		break;
	case 0x2C: r[rD] = sext(a, 8); if (cu) setNZ(c, r[rD]); break;
	case 0x2D: r[rD] = sext(a, 16); if (cu) setNZ(c, r[rD]); break;
	case 0x2E: r[rD] = a & 0xFF; if (cu) setNZ(c, r[rD]); break;
	case 0x2F: r[rD] = a & 0xFFFF; if (cu) setNZ(c, r[rD]); break;
	case 0x30: case 0x31: case 0x33: case 0x34: case 0x35: case 0x37:
		break;   // load and store combine: no known user
	case 0x38: r[rD] = shiftOp(c, 0, a, rB, cu); break;
	case 0x3A: r[rD] = shiftOp(c, 2, a, rB, cu); break;
	case 0x3B: r[rD] = shiftOp(c, 3, a, rB, cu); break;
	case 0x3C: r[rD] = shiftOp(c, 4, a, rB, cu); break;
	case 0x3D: r[rD] = shiftOp(c, 5, a, rB, cu); break;
	case 0x3E: r[rD] = shiftOp(c, 6, a, rB, cu); break;
	case 0x3F: r[rD] = shiftOp(c, 7, a, rB, cu); break;
	default: exception(x, CAUSE_RI); break;
	}
}

// One of the eight loads and stores, in the order the three load and store forms share
static void loadStore(struct Run* x, unsigned op, unsigned rD, uint32_t ea) {
	uint32_t* const r = x->c->r;
	switch (op) {
	case 0: r[rD] = rd32(x, ea); break;
	case 1: r[rD] = sext(rd16(x, ea), 16); break;
	case 2: r[rD] = rd16(x, ea); break;
	case 3: r[rD] = sext(rd8(x, ea), 8); break;
	case 4: wr32(x, ea, r[rD]); break;
	case 5: wr16(x, ea, r[rD]); break;
	case 6: r[rD] = rd8(x, ea); break;
	default: wr8(x, ea, r[rD]); break;
	}
}

// A 32-bit instruction, its two parallel bits taken out
static void exec32(struct Run* x, uint32_t ins) {
	struct Score* const c = x->c;
	uint32_t* const r = c->r;
	unsigned const rD = (ins >> 20) & 31, rA = (ins >> 15) & 31;
	bool const cu = ins & 1;
	unsigned const group = ins >> 25;
	switch (group) {
	case 0x00: special(x, ins); break;
	case 0x01:
	case 0x05: {   // immediates, plain or shifted to the upper half
		uint32_t const imm = (ins >> 1) & 0xFFFF;
		bool const hi = group == 5;
		uint32_t const s = hi ? imm << 16 : sext(imm, 16), u = hi ? imm << 16 : imm;
		switch ((ins >> 17) & 7) {
		case 0: r[rD] = addFlags(c, r[rD], s, 0, cu); break;
		case 2:
			if (cu) subFlags(c, r[rD], s, 0, true);
			break;
		case 4: r[rD] &= u; if (cu) setNZ(c, r[rD]); break;
		case 5: r[rD] |= u; if (cu) setNZ(c, r[rD]); break;
		case 6: r[rD] = s; break;
		default: exception(x, CAUSE_RI); break;
		}
		break;
	}
	case 0x02:   // j, jl
		if (cu) r[3] = x->ia + 4;
		c->pc = (x->ia & 0xFE000000) | (((ins >> 1) & 0xFFFFFF) << 1);
		break;
	case 0x03:
	case 0x07: {   // load and store with the base moved before or after
		uint32_t const off = sext(ins >> 3, 12);
		unsigned const op = ins & 7;
		if (group == 3) {
			r[rA] += off;
			loadStore(x, op, rD, r[rA]);
		} else {
			uint32_t const ea = r[rA];
			loadStore(x, op, rD, ea);
			r[rA] += off;
		}
		break;
	}
	case 0x04:   // b{cc}[l]
		if (cond(c, ins >> 10, true)) {
			uint32_t const disp = (((ins >> 15) & 0x3FF) << 9) | ((ins >> 1) & 0x1FF);
			if (cu) r[3] = x->ia + 4;
			c->pc = x->ia + (sext(disp, 19) << 1);
		}
		break;
	case 0x06: {   // control registers
		uint32_t const psr = c->cr[SCORE_PSR];
		if ((psr & 8) && !(psr & (1u << 28))) {
			break;
		}
		unsigned const op = ins & 0xFF;
		if (op == 0x00) {
			c->cr[rA] = r[rD];
		} else if (op == 0x01) {
			r[rD] = c->cr[rA];
		} else if (op == 0x84) {
			c->cr[SCORE_PSR] = (c->cr[SCORE_PSR] & ~3u) | ((c->cr[SCORE_PSR] >> 2) & 3);
			c->cr[SCORE_CR] = (c->cr[SCORE_CR] & ~31u) | ((c->cr[SCORE_CR] >> 5) & 31);
			c->pc = c->cr[SCORE_EPC];
		} else {
			exception(x, CAUSE_RI);
		}
		break;
	}
	case 0x08: r[rD] = addFlags(c, r[rA], sext(ins >> 1, 14), 0, cu); break;
	case 0x0C: r[rD] = r[rA] & ((ins >> 1) & 0x3FFF); if (cu) setNZ(c, r[rD]); break;
	case 0x0D: r[rD] = r[rA] | ((ins >> 1) & 0x3FFF); if (cu) setNZ(c, r[rD]); break;
	case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
		loadStore(x, group & 7, rD, r[rA] + sext(ins, 15));
		break;
	case 0x18:   // a cache operation (none is modelled); 0x0B places the local memory, as two programs' start-ups use it
		if (rD == 0x0B) c->cr[SCORE_LDMPFN] = (r[rA] + sext(ins, 15)) & ~0xFFFu;
		break;
	default: exception(x, CAUSE_RI); break;
	}
}

// A 16-bit instruction, its parallel bit taken out
static void exec16(struct Run* x, uint32_t op) {
	struct Score* const c = x->c;
	uint32_t* const r = c->r;
	unsigned const rD = (op >> 8) & 15, rA = (op >> 4) & 15;
	switch (op >> 12) {
	case 0:
		switch (op & 15) {
		case 0x0: break;
		case 0x1: r[rD] = r[16 + rA]; break;
		case 0x2: r[16 + rD] = r[rA]; break;
		case 0x3: r[rD] = r[rA]; break;
		case 0x4:
			if (cond(c, rD, true)) c->pc = r[rA];
			break;
		case 0x5: setFlag(c, SCORE_T, cond(c, rD, false)); break;
		case 0x8: r[rD] <<= r[rA] & 31; break;
		case 0x9: r[rD] += r[rA] + flag(c, SCORE_C); break;
		case 0xA: r[rD] >>= r[rA] & 31; break;
		case 0xB: r[rD] = (uint32_t) ((int32_t) r[rD] >> (r[rA] & 31)); break;
		case 0xC:
			if (cond(c, rD, true)) {
				uint32_t const t = r[rA];
				r[3] = x->npc;
				c->pc = t;
			}
			break;
		default: exception(x, CAUSE_RI); break;
		}
		break;
	case 2: {
		unsigned const rDg = (((op >> 7) & 1) << 4) | rD, rAg = (op >> 4) & 7;
		switch (op & 15) {
		case 0x0: r[rD] = addFlags(c, r[rD], r[rA], 0, true); break;
		case 0x1: r[rD] = subFlags(c, r[rD], r[rA], 0, true); break;
		case 0x2: r[rD] = subFlags(c, 0, r[rA], 0, true); break;
		case 0x3: subFlags(c, r[rD], r[rA], 0, true); break;
		case 0x4: r[rD] &= r[rA]; setNZ(c, r[rD]); break;
		case 0x5: r[rD] |= r[rA]; setNZ(c, r[rD]); break;
		case 0x6: r[rD] = ~r[rA]; setNZ(c, r[rD]); break;
		case 0x7: r[rD] ^= r[rA]; setNZ(c, r[rD]); break;
		case 0x8: r[rD] = rd32(x, r[rA]); break;
		case 0x9: r[rD] = sext(rd16(x, r[rA]), 16); break;
		case 0xA: {
			uint32_t const at = r[rAg];
			r[rDg] = rd32(x, at);
			r[rAg] += 4;
			break;
		}
		case 0xB: r[rD] = rd8(x, r[rA]); break;
		case 0xC: wr32(x, r[rA], r[rD]); break;
		case 0xD: wr16(x, r[rA], r[rD]); break;
		case 0xE:
			r[rAg] -= 4;
			wr32(x, r[rAg], r[rDg]);
			break;
		default: wr8(x, r[rA], r[rD]); break;
		}
		break;
	}
	case 3:
		if (op & 1) r[3] = x->npc;
		c->pc = (x->ia & 0xFFFFF000) | (((op >> 1) & 0x7FF) << 1);
		break;
	case 4:
		if (cond(c, rD, true)) c->pc = x->ia + (sext(op, 8) << 1);
		break;
	case 5: r[rD] = op & 0xFF; break;
	case 6: {
		unsigned const n = (op >> 3) & 31;
		switch (op & 7) {
		case 0:
			r[rD] = (n & 16) ? r[rD] - (1u << (n & 15)) : r[rD] + (1u << (n & 15));
			setNZ(c, r[rD]);
			break;
		case 1: r[rD] = shiftOp(c, 0, r[rD], n, true); break;
		case 2: semihost(c, x->bus); break;   // sdbbp!
		case 3: r[rD] = shiftOp(c, 2, r[rD], n, true); break;
		case 4: r[rD] &= ~(1u << n); setNZ(c, r[rD]); break;
		case 5: r[rD] |= 1u << n; setNZ(c, r[rD]); break;
		case 6:
			setFlag(c, SCORE_N, r[rD] >> 31);
			setFlag(c, SCORE_Z, !((r[rD] >> n) & 1));
			break;
		default: r[rD] ^= 1u << n; setNZ(c, r[rD]); break;
		}
		break;
	}
	case 7: {
		unsigned const n = (op >> 3) & 31;
		uint32_t const bp = r[2];
		switch (op & 7) {
		case 0: r[rD] = rd32(x, bp + n * 4); break;
		case 1: r[rD] = sext(rd16(x, bp + n * 2), 16); break;
		case 3: r[rD] = rd8(x, bp + n); break;
		case 4: wr32(x, bp + n * 4, r[rD]); break;
		case 5: wr16(x, bp + n * 2, r[rD]); break;
		case 7: wr8(x, bp + n, r[rD]); break;
		default: exception(x, CAUSE_RI); break;
		}
		break;
	}
	default: exception(x, CAUSE_RI); break;
	}
}

int scoreTrace;
uint32_t scoreWatch[4];
void (*scoreWatched)(const struct Score*, uint32_t from);
uint32_t scoreJumps[64][2];
unsigned scoreJumpAt;

static inline unsigned highestLine(uint64_t pending) {
	return 63 - (unsigned) __builtin_clzll(pending);
}

int scoreRun(struct Score* c, void* bus, int cycles) {
	struct Run x = { c, bus, 0, 0 };
	int done = 0;
	while (done < cycles) {
		done += SCORE_STEP_CYCLES;
		if (c->pending && (c->cr[SCORE_PSR] & 1)) {
			unsigned const line = highestLine(c->pending);
			c->pending &= ~(1ull << line);
			x.ia = c->pc;
			interrupt(&x, line);
			continue;
		}
		uint32_t const ia = c->pc;
		uint32_t const w = rd32(&x, ia);
		x.ia = ia;
		switch (((w >> 30) & 2) | ((w >> 15) & 1)) {
		case 0:   // two 16-bit instructions: the one at the PC
			x.npc = c->pc = ia + 2;
			exec16(&x, (ia & 2) ? (w >> 16) & 0x7FFF : w & 0x7FFF);
			break;
		case 1:
			x.npc = c->pc = ia + 4;
			exception(&x, CAUSE_PARITY);
			break;
		case 2:   // a parallel pair: one half by the T flag
			x.npc = c->pc = ia + 4;
			exec16(&x, flag(c, SCORE_T) ? w & 0x7FFF : (w >> 16) & 0x7FFF);
			break;
		default:
			x.npc = c->pc = ia + 4;
			exec32(&x, (w & 0x7FFF) | ((w >> 1) & 0x3FFF8000));
			break;
		}
		if (scoreWatched && c->pc != x.npc && (c->pc == scoreWatch[0] || c->pc == scoreWatch[1] || c->pc == scoreWatch[2] || c->pc == scoreWatch[3])) scoreWatched(c, ia);
		if (scoreTrace && c->pc != x.npc &&
		    (scoreJumps[(scoreJumpAt - 1) & 63][0] != ia || scoreJumps[(scoreJumpAt - 1) & 63][1] != c->pc)) {
			scoreJumps[scoreJumpAt & 63][0] = ia;
			scoreJumps[scoreJumpAt & 63][1] = c->pc;
			scoreJumpAt++;
		}
	}
	return done;
}

void scoreIrq(struct Score* c, unsigned line) {
	if (line >= 1 && line <= 63) {
		c->pending |= 1ull << line;
	}
}

void scoreReset(struct Score* c, uint32_t pc) {
	memset(c, 0, sizeof *c);
	c->pc = pc;
	c->cr[SCORE_EXCPVEC] = 0x9F000000;
}
