/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "cmjit-internal.h"
#include "codemem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

// Blocks: from an address to the first instruction that goes elsewhere or that the interpreter always runs, never past the end of 64 KB of
// addresses, and never ending inside an IT block. A backend (a64/cmbackend.c) compiles them

static FILE* perfMap;

void cmJitName(const void* start, const void* end, const char* name) {
	if (perfMap && end > start) {
		fprintf(perfMap, "%lx %lx cm_%s\n", (unsigned long) (uintptr_t) start, (unsigned long) ((const uint8_t*) end - (const uint8_t*) start), name);
		fflush(perfMap);
	}
}

// Decoding, as cortexm.inc reads them

static struct CmInst aluImm(struct CmInst in, unsigned op, unsigned rd, unsigned rn, uint32_t imm, bool flags, int carry) {
	in.kind = K_ALU;
	in.op = (uint8_t) op;
	in.rd = (uint8_t) rd;
	in.rn = (uint8_t) rn;
	in.isImm = true;
	in.imm = imm;
	in.flags = flags;
	in.carry = (uint8_t) carry;
	return in;
}

static struct CmInst aluReg(struct CmInst in, unsigned op, unsigned rd, unsigned rn, unsigned rm, unsigned type, unsigned amount, bool flags) {
	in.kind = K_ALU;
	in.op = (uint8_t) op;
	in.rd = (uint8_t) rd;
	in.rn = (uint8_t) rn;
	in.rm = (uint8_t) rm;
	in.type = (uint8_t) type;
	in.amount = (uint8_t) amount;
	in.flags = flags;
	in.carry = type == SHIFT_LSL && !amount ? CARRY_SAME : CARRY_REG;
	return in;
}

static struct CmInst mem(struct CmInst in, bool load, unsigned size, bool sign, unsigned rd, unsigned rn, uint32_t imm) {
	in.kind = K_MEM;
	in.load = load;
	in.size = (uint8_t) size;
	in.sign = sign;
	in.rd = (uint8_t) rd;
	in.rn = (uint8_t) rn;
	in.isImm = true;
	in.before = true;
	in.imm = imm;
	return in;
}

static struct CmInst many(struct CmInst in, bool load, unsigned rn, uint32_t list, bool down, bool back) {
	int const count = __builtin_popcount(list);
	in.kind = list ? K_MANY : K_OTHER;
	in.load = load;
	in.rn = (uint8_t) rn;
	in.list = list;
	in.imm = down ? (uint32_t) (-4 * count) : 0;
	in.words = down ? -count : count;
	in.back = back;
	return in;
}

static struct CmInst turn(struct CmInst in, unsigned op, unsigned rd, unsigned rm) {
	in.kind = K_TURN;
	in.op = (uint8_t) op;
	in.rd = (uint8_t) rd;
	in.rm = (uint8_t) rm;
	return in;
}

static struct CmInst extend(struct CmInst in, unsigned size, bool sign, unsigned rd, unsigned rn, unsigned rm, unsigned amount) {
	in.kind = K_EXTEND;
	in.size = (uint8_t) size;
	in.sign = sign;
	in.rd = (uint8_t) rd;
	in.rn = (uint8_t) rn;
	in.rm = (uint8_t) rm;
	in.amount = (uint8_t) amount;
	return in;
}

static struct CmInst narrow(struct CmInst in, uint32_t op, bool flags) {
	unsigned const rd = op & 7, rn = op >> 3 & 7, rm = op >> 6 & 7, r8 = op >> 8 & 7;
	uint32_t const here = in.at + 4;
	switch (op >> 11) {
	case 0x00: case 0x01: case 0x02: return aluReg(in, OP_ORR, rd, 15, rn, op >> 11, op >> 6 & 31, flags);
	case 0x03:
		if (op >> 10 & 1) return aluImm(in, op >> 9 & 1 ? OP_SUB : OP_ADD, rd, rn, rm, flags, CARRY_SAME);
		return aluReg(in, op >> 9 & 1 ? OP_SUB : OP_ADD, rd, rn, rm, SHIFT_LSL, 0, flags);
	case 0x04: return aluImm(in, OP_ORR, r8, 15, op & 0xFF, flags, CARRY_SAME);
	case 0x05: return aluImm(in, OP_SUB, 15, r8, op & 0xFF, true, CARRY_SAME);
	case 0x06: return aluImm(in, OP_ADD, r8, r8, op & 0xFF, flags, CARRY_SAME);
	case 0x07: return aluImm(in, OP_SUB, r8, r8, op & 0xFF, flags, CARRY_SAME);
	case 0x08:
		if (op >> 10 & 1) {
			unsigned const hd = rd | (op >> 4 & 8), hm = op >> 3 & 15;
			switch (op >> 8 & 3) {
			case 0:
				if (hd == 15 || hm == 15) return in;
				return aluReg(in, OP_ADD, hd, hd, hm, SHIFT_LSL, 0, false);
			case 1:
				if (hd == 15 || hm == 15) return in;
				return aluReg(in, OP_SUB, 15, hd, hm, SHIFT_LSL, 0, true);
			case 2:
				if (hm == 15) return hd == 15 ? in : aluImm(in, OP_ORR, hd, 15, here, false, CARRY_SAME);
				if (hd != 15) return aluReg(in, OP_ORR, hd, 15, hm, SHIFT_LSL, 0, false);
				in.kind = K_JUMP;
				in.rm = (uint8_t) hm;
				return in;
			default:
				if (hm == 15) return in;
				in.kind = K_GO;
				in.link = op >> 7 & 1;
				in.rm = (uint8_t) hm;
				return in;
			}
		}
		switch (op >> 6 & 15) {
		case 0: return aluReg(in, OP_AND, rd, rd, rn, SHIFT_LSL, 0, flags);
		case 1: return aluReg(in, OP_EOR, rd, rd, rn, SHIFT_LSL, 0, flags);
		case 2: case 3: case 4: case 7:
			in.kind = K_SHIFT;
			in.type = (op >> 6 & 15) == 7 ? SHIFT_ROR : (uint8_t) ((op >> 6 & 15) - 2);
			in.rd = in.rn = (uint8_t) rd;
			in.rm = (uint8_t) rn;
			in.flags = flags;
			return in;
		case 5: return aluReg(in, OP_ADC, rd, rd, rn, SHIFT_LSL, 0, flags);
		case 6: return aluReg(in, OP_SBC, rd, rd, rn, SHIFT_LSL, 0, flags);
		case 8: return aluReg(in, OP_AND, 15, rd, rn, SHIFT_LSL, 0, true);
		case 9: return aluImm(in, OP_RSB, rd, rn, 0, flags, CARRY_SAME);
		case 10: return aluReg(in, OP_SUB, 15, rd, rn, SHIFT_LSL, 0, true);
		case 11: return aluReg(in, OP_ADD, 15, rd, rn, SHIFT_LSL, 0, true);
		case 12: return aluReg(in, OP_ORR, rd, rd, rn, SHIFT_LSL, 0, flags);
		case 13:
			in.kind = K_MUL;
			in.rd = in.rn = (uint8_t) rd;
			in.rm = (uint8_t) rn;
			in.ra = 15;
			in.flags = flags;
			return in;
		case 14: return aluReg(in, OP_BIC, rd, rd, rn, SHIFT_LSL, 0, flags);
		default: return aluReg(in, OP_ORN, rd, 15, rn, SHIFT_LSL, 0, flags);
		}
	case 0x09: return mem(in, true, 4, false, r8, 15, (here & ~3u) + (op & 0xFF) * 4);
	case 0x0A: case 0x0B: {
		static const struct { uint8_t load, size, sign; } how[8] = { { 0, 4, 0 }, { 0, 2, 0 }, { 0, 1, 0 }, { 1, 1, 1 }, { 1, 4, 0 }, { 1, 2, 0 }, { 1, 1, 0 }, { 1, 2, 1 } };
		unsigned const k = op >> 9 & 7;
		in = mem(in, how[k].load, how[k].size, how[k].sign, rd, rn, 0);
		in.isImm = false;
		in.rm = (uint8_t) rm;
		return in;
	}
	case 0x0C: case 0x0D: return mem(in, op >> 11 & 1, 4, false, rd, rn, (op >> 6 & 31) * 4);
	case 0x0E: case 0x0F: return mem(in, op >> 11 & 1, 1, false, rd, rn, op >> 6 & 31);
	case 0x10: case 0x11: return mem(in, op >> 11 & 1, 2, false, rd, rn, (op >> 6 & 31) * 2);
	case 0x12: case 0x13: return mem(in, op >> 11 & 1, 4, false, r8, 13, (op & 0xFF) * 4);
	case 0x14: return aluImm(in, OP_ORR, r8, 15, (here & ~3u) + (op & 0xFF) * 4, false, CARRY_SAME);
	case 0x15: return aluImm(in, OP_ADD, r8, 13, (op & 0xFF) * 4, false, CARRY_SAME);
	case 0x16: case 0x17:
		switch (op >> 8 & 15) {
		case 0x0: return aluImm(in, op >> 7 & 1 ? OP_SUB : OP_ADD, 13, 13, (op & 0x7F) * 4, false, CARRY_SAME);
		case 0x1: case 0x3: case 0x9: case 0xB:
			in.kind = K_ZERO;
			in.rn = (uint8_t) rd;
			in.op = op >> 11 & 1;
			in.imm = here + ((op >> 9 & 1) << 6 | (op >> 3 & 31) << 1);
			return in;
		case 0x2: return extend(in, op >> 6 & 1 ? 1 : 2, !(op >> 7 & 1), rd, 15, rn, 0);
		case 0x4: case 0x5: return many(in, false, 13, (op & 0xFF) | (op >> 8 & 1) << 14, true, true);
		case 0xA: return (op >> 6 & 3) == 2 ? in : turn(in, op >> 6 & 3, rd, rn);
		case 0xC: case 0xD: return many(in, true, 13, (op & 0xFF) | (op >> 8 & 1) << 15, false, true);
		case 0xF:
			if (!(op & 15) && (op >> 4 & 15) != 2 && (op >> 4 & 15) != 3) in.kind = K_NOP;
			return in;
		default: return in;
		}
	case 0x18: case 0x19: return many(in, op >> 11 & 1, r8, op & 0xFF, false, true);
	case 0x1A: case 0x1B:
		if ((op >> 8 & 15) >= 14 || !flags) return in;
		in.kind = K_BRANCH;
		in.cond = op >> 8 & 15;
		in.imm = here + ((uint32_t) (int8_t) op << 1);
		return in;
	default:
		in.kind = K_BRANCH;
		in.imm = here + ((op & 0x7FF) << 1 | (op & 0x400 ? 0xFFFFF000 : 0));
		return in;
	}
}

static uint32_t constant(uint32_t i, int* carry) {
	uint32_t const b = i & 0xFF;
	*carry = CARRY_SAME;
	if (i >> 10) {
		uint32_t const v = 0x80 | (i & 0x7F), n = i >> 7, r = v >> n | v << (32 - n);   // (8 to 31)
		*carry = r >> 31 ? CARRY_1 : CARRY_0;
		return r;
	}
	switch (i >> 8) {
	case 0: return b;
	case 1: return b | b << 16;
	case 2: return b << 8 | b << 24;
	default: return b * 0x01010101u;
	}
}

static bool opKnown(unsigned op) { return op < 5 || op == 8 || op == 10 || op == 11 || op == 13 || op == 14; }

static struct CmInst wide(struct CmInst in, uint32_t op) {
	unsigned const rn = op >> 16 & 15, rt = op >> 12 & 15, rd = op >> 8 & 15, rm = op & 15;
	uint32_t const here = in.at + 4;
	if ((op & 0xFC000E00) == 0xEC000A00 && op >> 24 != 0xEF) return in;   // the floating point unit's
	in.rd = (uint8_t) rd;
	in.rn = (uint8_t) rn;
	in.rm = (uint8_t) rm;
	switch (op >> 25 & 0xF) {
	case 0x4:
		if (!(op >> 22 & 1)) {
			uint32_t const list = op & 0xFFFF;
			bool const load = op >> 20 & 1, back = op >> 21 & 1;
			if (rn == 15 || (!load && (list >> 15 || (back && (list >> rn & 1))))) return in;
			return many(in, load, rn, list, (op >> 23 & 3) == 2, back);
		}
		if (!(op >> 24 & 1) && !(op >> 21 & 1)) {
			unsigned const kind = op >> 4 & 15;
			if ((op >> 23 & 1) && (op >> 20 & 1) && kind < 2 && rm != 15) {
				in.kind = K_TABLE;
				in.size = (uint8_t) (1 + kind);
			}
			return in;
		}
		if (rn == 15 || rt == 15 || rd == 15) return in;
		in.kind = K_PAIR;
		in.load = op >> 20 & 1;
		in.back = op >> 21 & 1;
		in.before = op >> 24 & 1;
		in.ra = (uint8_t) rt;
		in.imm = op >> 23 & 1 ? (op & 0xFF) * 4 : -(op & 0xFF) * 4;
		return in;
	case 0x5: {
		unsigned const n = (op >> 12 & 7) << 2 | (op >> 6 & 3), type = op >> 4 & 3, code = op >> 21 & 15;
		if (rm == 15) return in;
		if (code == 6) {
			if (rn == 15 || rd == 15 || (type != SHIFT_LSL && type != SHIFT_ASR)) return in;
			in.kind = K_PACK;
			in.type = (uint8_t) type;
			in.amount = (uint8_t) n;
			return in;
		}
		if (!opKnown(code) || (rn == 15 && code != OP_ORR && code != OP_ORN)) return in;
		return aluReg(in, code, rd, rn, rm, type, n, op >> 20 & 1);
	}
	case 0xC: {
		unsigned const size = 1u << (op >> 21 & 3);
		bool const load = op >> 20 & 1, sign = op >> 24 & 1;
		if (size == 8) return in;
		if (load && rt == 15 && size != 4) {
			in.kind = K_NOP;
			return in;
		}
		if (!load && (rt == 15 || rn == 15)) return in;
		if (rn == 15) return mem(in, load, size, sign, rt, 15, op >> 23 & 1 ? (here & ~3u) + (op & 0xFFF) : (here & ~3u) - (op & 0xFFF));
		if (op >> 23 & 1) return mem(in, load, size, sign, rt, rn, op & 0xFFF);
		if (!(op >> 11 & 1)) {
			if (rm == 15) return in;
			in = mem(in, load, size, sign, rt, rn, 0);
			in.isImm = false;
			in.amount = op >> 4 & 3;
			return in;
		}
		in = mem(in, load, size, sign, rt, rn, op >> 9 & 1 ? op & 0xFF : -(op & 0xFF));
		in.before = op >> 10 & 1;
		in.back = op >> 8 & 1;
		return in;
	}
	case 0xD: {
		unsigned const op1 = op >> 20 & 7, op2 = op >> 4 & 15;
		if (rn == 15 && !(!(op >> 24 & 1) && !(op >> 23 & 1))) return in;
		if (rd == 15 || rm == 15) return in;
		in.ra = (uint8_t) rt;
		if (op >> 24 & 1) {
			if (!(op >> 23 & 1)) {
				switch (op1) {
				case 0:
					if ((op2 & 1) && rt == 15) return in;
					in.kind = K_MUL;
					in.minus = op2 & 1;
					return in;
				case 1: case 3:
					in.kind = K_HALVES;
					in.op = op1 == 3;
					in.type = (uint8_t) (op2 & 3);
					return in;
				case 5: case 6:
					if (op1 == 6 && rt == 15) return in;
					in.kind = K_HIGH;
					in.minus = op1 == 6;
					in.op = op2 & 1;
					return in;
				default: return in;
				}
			}
			if (op1 == 1 || op1 == 3) {
				in.kind = K_DIVIDE;
				in.sign = op1 == 1;
				return in;
			}
			if (rt == 15 || op1 == 5 || op1 == 7 || (op1 == 4 && op2 >= 8) || (op1 == 6 && op2 == 6)) return in;
			in.kind = K_LONG;
			in.sign = op1 == 0 || op1 == 4;
			in.load = op1 >= 4;   // added to what is there
			return in;
		}
		unsigned const code = op >> 20 & 15;
		if (code < 8 && !op2) {
			if (rn == 15) return in;
			in.kind = K_SHIFT;
			in.type = (uint8_t) (code >> 1);
			in.flags = code & 1;
			return in;
		}
		if (code < 6 && op2 & 8) {
			if (code == 2 || (code == 3 && rn != 15)) return in;
			return extend(in, code == 3 ? 3 : code < 2 ? 2 : 1, !(code & 1), rd, rn, rm, (op2 & 3) * 8);
		}
		if (rn == 15) return in;
		if (code == 9 && op2 >= 8 && op2 < 12) return turn(in, op2 & 3, rd, rm);
		if (code == 11 && op2 == 8) in.kind = K_ZEROS;
		return in;
	}
	default: break;
	}
	if (op >> 27 != 0x1E) return in;
	if (!(op >> 15 & 1)) {
		uint32_t const i12 = (op >> 26 & 1) << 11 | (op >> 12 & 7) << 8 | (op & 0xFF);
		if (!(op >> 25 & 1)) {
			unsigned const code = op >> 21 & 15;
			int carry;
			uint32_t const b = constant(i12, &carry);
			if (!opKnown(code) || (rn == 15 && code != OP_ORR && code != OP_ORN)) return in;
			return aluImm(in, code, rd, rn, b, op >> 20 & 1, carry);
		}
		unsigned const lsb = (op >> 12 & 7) << 2 | (op >> 6 & 3), width = op & 31, code = op >> 20 & 31;
		if (rd == 15) return in;
		switch (code) {
		case 0x00: case 0x0A:
			if (rn == 15) return aluImm(in, OP_ORR, rd, 15, code ? (here & ~3u) - i12 : (here & ~3u) + i12, false, CARRY_SAME);
			return aluImm(in, code ? OP_SUB : OP_ADD, rd, rn, i12, false, CARRY_SAME);
		case 0x04: return aluImm(in, OP_ORR, rd, 15, rn << 12 | i12, false, CARRY_SAME);
		case 0x0C:
			in.kind = K_TOP;
			in.imm = rn << 12 | i12;
			return in;
		case 0x10: case 0x12: case 0x18: case 0x1A: {
			bool const isUnsigned = op >> 23 & 1, arithmetic = op >> 21 & 1;
			if ((arithmetic && !lsb) || rn == 15) return in;
			uint32_t const top = (uint32_t) ((1ull << width) - 1);
			in.kind = K_LIMIT;
			in.type = arithmetic ? SHIFT_ASR : SHIFT_LSL;
			in.amount = (uint8_t) lsb;
			in.imm = isUnsigned ? 0 : ~top;
			in.list = top;
			return in;
		}
		case 0x14: case 0x1C:
			if (rn == 15 || lsb + width > 31) return in;
			in.kind = K_FIELD;
			in.sign = code == 0x14;
			in.amount = (uint8_t) lsb;
			in.imm = width + 1;
			return in;
		case 0x16:
			if (width < lsb) return in;
			in.kind = K_INSERT;
			in.amount = (uint8_t) lsb;
			in.imm = width - lsb + 1;
			return in;
		default: return in;
		}
	}
	uint32_t const s = op >> 26 & 1, j1 = op >> 13 & 1, j2 = op >> 11 & 1;
	if (op >> 12 & 1) {
		uint32_t const i1 = !(j1 ^ s), i2 = !(j2 ^ s);
		in.kind = K_BRANCH;
		in.imm = here + ((s ? 0xFF000000 : 0) | i1 << 23 | i2 << 22 | (op >> 16 & 0x3FF) << 12 | (op & 0x7FF) << 1);
		in.link = op >> 14 & 1;
		return in;
	}
	if ((op >> 23 & 7) != 7) {
		if (in.it) return in;
		in.kind = K_BRANCH;
		in.cond = op >> 22 & 15;
		in.imm = here + ((s ? 0xFFF00000 : 0) | j2 << 19 | j1 << 18 | (op >> 16 & 0x3F) << 12 | (op & 0x7FF) << 1);
		return in;
	}
	unsigned const system = op >> 20 & 0x7F;
	if (system == 0x3A || (system == 0x3B && (op >> 4 & 15) != 2)) in.kind = K_NOP;
	return in;
}

static bool goes(const struct CmInst* in) {   // whether what follows may not come next
	return in->kind >= K_BRANCH || (in->kind == K_MEM && in->load && in->rd == 15) || (in->kind == K_MANY && in->load && in->list >> 15);
}

static struct CmInst decode(uint32_t at, const uint8_t* p, uint8_t it) {
	uint16_t half[2];
	memcpy(half, p, 4);
	struct CmInst in = { .at = at, .it = it, .cond = COND_AL };
	if (it && it >> 4 < 14) in.cond = it >> 4;
	in.wide = half[0] >> 11 > 0x1C;
	in = in.wide ? wide(in, (uint32_t) half[0] << 16 | half[1]) : narrow(in, half[0], !it);
	if (goes(&in) && (it & 7 || in.kind == K_ZERO) && it) in.kind = K_OTHER;   // (what is left of the IT block would go along)
	return in;
}

int cmCondReads(int cond) {
	static const uint8_t reads[8] = { F_Z, F_C, F_N, F_V, F_C | F_Z, F_N | F_V, F_ALL & ~F_C, 0 };
	return reads[cond >> 1];
}

int cmFlagsWritten(const struct CmInst* in) {
	if (!in->flags) return 0;
	switch (in->kind) {
	case K_ALU: return in->op >= OP_ADD ? F_ALL : F_N | F_Z | (in->carry != CARRY_SAME ? F_C : 0);
	case K_SHIFT: return F_N | F_Z | F_C;
	case K_MUL: return F_N | F_Z;
	default: return 0;
	}
}

static int flagsRead(const struct CmInst* in) {
	int const cond = cmCondReads(in->cond);
	if (in->kind == K_OTHER || goes(in)) return F_ALL;
	if (in->kind == K_ALU && (in->op == OP_ADC || in->op == OP_SBC || (!in->isImm && in->type == SHIFT_ROR && !in->amount))) return F_C | cond;
	if (in->kind == K_SHIFT && in->flags) return F_C | cond;
	return cond;
}

static void liveFlags(const struct CmInst* insts, int count, bool* live) {
	int flags = F_ALL;
	for (int i = count - 1; i >= 0; i--) {
		int const written = cmFlagsWritten(&insts[i]);
		live[i] = written & flags;
		if (insts[i].cond == COND_AL) flags &= ~written;
		flags |= flagsRead(&insts[i]);
	}
}

// The blocks

bool cmJitCreate(struct GpArm* m) {
	const char* const env = getenv("GPARM_JIT");
	if (env && !atoi(env)) return false;
	struct CmJit* const j = calloc(1, sizeof *j);
	m->cmJit = j;
	m->codeLines = calloc(CODE_LINES, 1);
	if (!j || !m->codeLines) {
		cmJitDestroy(m);
		return false;
	}
	j->sites = calloc(MAX_SITES, sizeof *j->sites);
	j->blocks = calloc(MAX_BLOCKS, sizeof *j->blocks);
	j->links = calloc(1u << JIT_TABLE_BITS, sizeof *j->links);
	j->entries = calloc(1u << JIT_TABLE_BITS, sizeof *j->entries);
	j->segments = calloc(0x10000, sizeof *j->segments);
	j->lines = calloc(CODE_LINES, sizeof *j->lines);
	j->count = getenv("GPARM_JITLOG") != NULL;
	const char* const wanted = getenv("GPARM_PERFMAP");
	if (wanted && !perfMap) {
		char name[256];
		if (strchr(wanted, '.')) snprintf(name, sizeof name, "%s", wanted);
		else snprintf(name, sizeof name, "/tmp/perf-%d.map", (int) getpid());
		perfMap = fopen(name, "w");
	}
	bool const all = j->sites && j->blocks && j->links && j->entries && j->segments && j->lines;
	void* const code = all ? mmap(NULL, CODE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, CODEMEM_FLAGS, -1, 0) : MAP_FAILED;
	if (code == MAP_FAILED) {
		cmJitDestroy(m);
		return false;
	}
	for (uint32_t s = 0; s < 0x10000; s++) {   // as memAt has it
		uint32_t const a = s << 16;
		uint8_t* const p = gpArmMemory(m, a);
		if (!p) continue;
		uint32_t const line = gpArmPlace(m, p) >> 8;
		j->segments[s].host = (uint8_t*) ((uintptr_t) p - a);
		j->segments[s].lines = (uint8_t*) ((uintptr_t) m->codeLines + line - (a >> 8));
	}
	j->code = code;
	j->codeEnd = j->code + CODE_SIZE;
	codeMemWrite();
	bool const ready = cmBackendInit(j);
	codeMemRun();
	if (!ready) {
		cmJitDestroy(m);
		return false;
	}
	cmJitFlush(m);
	return true;
}

void cmJitDestroy(struct GpArm* m) {
	struct CmJit* const j = m->cmJit;
	free(m->codeLines);
	m->codeLines = NULL;
	m->cmJit = NULL;
	if (!j) return;
	if (j->count) {
		fprintf(stderr, "gp: entered %llu, blocks %u, code %u KB; to the interpreter:", (unsigned long long) j->entered, j->blockCount, (unsigned) ((j->codeNext - j->code) >> 10));
		for (int k = 0; k < 60; k++) {
			uint32_t at = 0;
			for (uint32_t i = 0; i < 1 << 16; i++) if (j->bails[i] > j->bails[at]) at = i;
			if (!j->bails[at]) break;
			fprintf(stderr, " %04x:%u", at, j->bails[at]);
			j->bails[at] = 0;
		}
		fprintf(stderr, "\n");
	}
	if (j->code) munmap(j->code, CODE_SIZE);
	for (uint32_t k = 0; j->links && k < 1u << JIT_TABLE_BITS; k++) free(j->links[k].sites);
	for (uint32_t k = 0; j->lines && k < CODE_LINES; k++) free(j->lines[k].list);
	free(j->blocks);
	free(j->links);
	free(j->entries);
	free(j->segments);
	free(j->lines);
	free(j->sites);
	free(j);
}

void cmJitFlush(struct GpArm* m) {
	struct CmJit* const j = m->cmJit;
	if (!j) return;
	j->blockCount = 0;
	j->linksUsed = 0;
	memset(j->table, 0, sizeof j->table);
	for (uint32_t k = 0; k < 1u << JIT_TABLE_BITS; k++) {
		j->entries[k].key = (uint32_t) NO_KEY;
		j->links[k].used = false;
		j->links[k].count = 0;
	}
	for (uint32_t k = 0; k < CODE_LINES; k++) j->lines[k].count = 0;
	memset(m->codeLines, 0, CODE_LINES);
	j->siteCount = 0;
	memset(j->siteCache, 0, sizeof j->siteCache);
	j->codeNext = j->codeStart;
}

static void forget(struct CmJit* j, struct Block* b) {
	if (!b->valid) return;
	b->valid = false;
	struct JitEntry* const fast = &j->entries[jitSlot(b->key)];
	if (fast->key == b->key) fast->key = (uint32_t) NO_KEY;
	cmBackendPatchJump(b->guard, b->leave);
}

void cmJitAddSite(struct CmJit* j, const uint8_t* at, const struct CmInst* in, unsigned before) {
	if (j->siteCount < MAX_SITES) j->sites[j->siteCount++] = (struct JitSite) { (uint32_t) (at - j->code), in->at, (uint8_t) before, in->it };
}

// (Device registers are read and written this way, from few places and very often: those are kept at hand)
static const struct JitSite* findSite(struct CmJit* j, uint32_t at) {
	const struct JitSite** const cached = &j->siteCache[at / 4 % SITE_CACHE_SIZE];
	if (*cached && (*cached)->at == at) return *cached;
	uint32_t low = 0, high = j->siteCount;
	while (high - low > 1) {
		uint32_t const middle = (low + high) / 2;
		if (j->sites[middle].at <= at) low = middle;
		else high = middle;
	}
	return *cached = &j->sites[low];
}

static struct LinkSites* linkSites(struct CmJit* j, uint32_t key, bool add) {
	for (uint32_t i = jitSlot(key);; i = (i + 1) & ((1u << JIT_TABLE_BITS) - 1)) {
		struct LinkSites* const l = &j->links[i];
		if (l->used && l->key == key) return l;
		if (!l->used) {
			if (!add) return NULL;
			l->used = true;
			l->key = key;
			l->count = 0;
			j->linksUsed++;
			return l;
		}
	}
}

static void addSite(struct LinkSites* l, uint8_t* site) {
	if (l->count == l->capacity) {
		uint32_t const capacity = l->capacity ? l->capacity * 2 : 4;
		uint8_t** const sites = realloc(l->sites, capacity * sizeof *sites);
		if (!sites) return;
		l->sites = sites;
		l->capacity = capacity;
	}
	l->sites[l->count++] = site;
}

// The valid block for an address. Blocks no longer valid leave the chain as it is walked
static struct Block* lookup(struct CmJit* j, uint32_t key) {
	uint32_t* link = &j->table[jitSlot(key)];
	for (uint32_t index = *link; index; index = *link) {
		struct Block* const b = &j->blocks[index - 1];
		if (!b->valid) *link = b->next;
		else if (b->key == key) return b;
		else link = &b->next;
	}
	return NULL;
}

static bool addToLine(struct GpArm* m, uint32_t line, uint32_t index) {
	struct LineBlocks* const l = &m->cmJit->lines[line];
	if (l->count == l->capacity) {
		uint32_t const capacity = l->capacity ? l->capacity * 2 : 8;
		uint32_t* const list = realloc(l->list, capacity * sizeof *list);
		if (!list) return false;
		l->list = list;
		l->capacity = capacity;
	}
	l->list[l->count++] = index;
	m->codeLines[line] = 1;
	return true;
}

void cmJitWrote(struct GpArm* m, uint32_t offset, uint32_t size) {
	struct CmJit* const j = m->cmJit;
	for (uint32_t line = offset >> 8; line <= (offset + size - 1) >> 8 && line < CODE_LINES; line++) {
		struct LineBlocks* const l = &j->lines[line];
		for (uint32_t i = 0; i < l->count;) {
			struct Block* const b = &j->blocks[l->list[i]];
			if (b->valid && offset < b->end && offset + size > b->start) forget(j, b);
			if (!b->valid) l->list[i] = l->list[--l->count];
			else i++;
		}
		if (!l->count) m->codeLines[line] = 0;
	}
}

static bool full(const struct CmJit* j) {
	return j->blockCount == MAX_BLOCKS || j->codeNext + BLOCK_ROOM > j->codeEnd || j->linksUsed > (1u << JIT_TABLE_BITS) / 2 || j->siteCount + 8 * MAX_INSTS > MAX_SITES;
}

// NULL where code isn't in plain memory
static struct Block* compile(struct GpArm* m, uint32_t address) {
	struct CmJit* const j = m->cmJit;
	const uint8_t* const host = gpArmMemory(m, address);
	if (!host || (address & 1)) return NULL;
	if (full(j)) cmJitFlush(m);
	struct CmInst insts[MAX_INSTS];
	bool live[MAX_INSTS];
	uint32_t at = address;
	int count = 0, whole = 0;
	uint32_t end = address;
	uint8_t it = 0;
	while (count < MAX_INSTS && (at & 0xFFFF) <= 0xFFFC && !((at ^ address) >> 16)) {
		const uint8_t* const p = host + (at - address);
		struct CmInst* const in = &insts[count];
		*in = decode(at, p, it);
		at = cmNext(in);
		count++;
		if (it) {
			it = it & 7 ? (uint8_t) ((it & 0xE0) | (it << 1 & 0x1F)) : 0;
		} else if (p[1] == 0xBF && (p[0] & 15)) {
			it = p[0];
			in->kind = K_NOP;
		}
		if (!it) {   // (a block ends with a whole IT block)
			whole = count;
			end = at;
			if (in->cond == COND_AL && (in->kind == K_OTHER || goes(in))) break;
			if (goes(in)) break;
		}
	}
	if (!whole) return NULL;
	count = whole;
	liveFlags(insts, count, live);
	struct Block* const b = &j->blocks[j->blockCount];
	uint32_t const start = gpArmPlace(m, host);
	*b = (struct Block) { .key = address, .start = start, .end = start + (end - address), .count = (uint16_t) count };
	struct JitLink links[MAX_LINKS];
	int linkCount;
	codeMemWrite();
	bool const compiled = cmBackendCompile(j, b, insts, live, links, &linkCount);
	codeMemRun();
	if (!compiled) return NULL;
	b->valid = true;
	uint32_t const index = j->blockCount++;
	for (uint32_t line = b->start >> 8; line <= (b->end - 1) >> 8; line++) {
		if (!addToLine(m, line, index)) {
			cmJitFlush(m);
			return NULL;
		}
	}
	b->next = j->table[jitSlot(address)];
	j->table[jitSlot(address)] = index + 1;
	if (perfMap) {
		char name[16];
		snprintf(name, sizeof name, "%08x", address);
		cmJitName(b->entry, j->codeNext, name);
	}
	// What it goes on to, and what goes on to it
	for (int i = 0; i < linkCount; i++) {
		struct LinkSites* const l = linkSites(j, links[i].key, true);
		addSite(l, links[i].site);
		struct Block* const to = lookup(j, links[i].key);
		if (to) cmBackendPatchJump(links[i].site, to->entry);
	}
	struct LinkSites* const l = linkSites(j, address, false);
	for (uint32_t i = 0; l && i < l->count; i++) cmBackendPatchJump(l->sites[i], b->entry);
	return b;
}

bool cmJitRun(struct GpArm* m) {
	struct CmJit* const j = m->cmJit;
	while (m->left > 0) {
		uint32_t const key = m->s.cpu.r[15];
		struct JitEntry* const fast = &j->entries[jitSlot(key)];
		if (fast->key != key) {
			struct Block* b = lookup(j, key);
			if (!b && !(b = compile(m, key))) return false;
			fast->key = key;
			fast->entry = b->entry;
		}
		j->entered++;
		switch (j->enter(m, fast->entry)) {
		case EXIT_LOOK: break;
		case EXIT_REST: return true;
		default: {
			const struct JitSite* const site = findSite(j, (uint32_t) (m->jitSite - (uintptr_t) j->code));
			m->s.cpu.r[15] = site->pc;
			m->s.cm.it = site->it;
			m->left -= site->before;
			if (j->count) {
				uint16_t half;
				memcpy(&half, gpArmMemory(m, site->pc), 2);
				j->bails[half]++;
			}
			return false;
		}
		}
	}
	return false;
}
