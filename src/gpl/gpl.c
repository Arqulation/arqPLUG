/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "gpl.h"
#include "team.h"
#include "../gparm/nandecc.h"
#include "../pcf8563.h"
#include "../plug.h"

#include <stdlib.h>
#include <string.h>

// The machine's clock, 96 MHz, the most the CPU runs at (the GPL162002A/003A guide, page 15). A slower
// CPU clock takes that many more of these cycles for each of its own (gplClockSet).
enum { CLOCK = 96000000 };

// The system registers by their address less 0x7800, named as the GPL162002A/003A guide names them
enum {
	SYS_CLOCK = 0x07, SYS_STATE = 0x0F, SYS_PLLN = 0x17,        // P_Clock_Ctrl, P_State, P_PLLN
	SYS_CACHE = 0x19,                                           // the cache's control (not in the guide)
	SYS_DAC_PGA = 0xFB,                                         // not in the guide either
	SYS_BANK = 0x10,                                            // P_BankSwitch_Ctrl (MAME's lead)
	SYS_MCS0 = 0x20,                                            // P_MCS0_Ctrl to P_MCS4_Ctrl
	SYS_IOA = 0x60, SYS_IOB = 0x68, SYS_IOC = 0x70, SYS_IOD = 0x78, SYS_IOE = 0x80, // data, buffer, dir, attrib
	SYS_INT1 = 0xA0, SYS_INT2 = 0xA1, SYS_INT3 = 0xA3,          // P_INT_Status1-3
	SYS_TB_A = 0xB0, SYS_TB_B = 0xB1, SYS_TB_C = 0xB2, SYS_TB_RESET = 0xB8,
	SYS_TIMER_A = 0xC0, // TimerA-D: control, CCP control, preload, CCP, up-count, each 8 words on (chapter 7)
	SYS_TIMER_E = 0xE0,
	SYS_MINT_CTRL = 0xA8,                                       // P_MINT_Ctrl
	SYS_INT_PRIORITY1 = 0xA4, SYS_INT_PRIORITY2 = 0xA5,
	SYS_CHA = 0xF0, SYS_CHB = 0xF8,                             // the DACs: control, data, FIFO (guide chapter 10)
	SYS_DMA = 0x280, SYS_DMA_SEL = 0x2BE, SYS_DMA_INT = 0x2BF,                       // four channels of eight, P_DMA_INT
	SYS_SEC = 0x120, SYS_MIN = 0x121, SYS_HOUR = 0x122,        // the RTC (guide chapter 9)
	SYS_ALARM_SEC = 0x124, SYS_ALARM_MIN = 0x125, SYS_ALARM_HOUR = 0x126,
	SYS_RTC_CTRL = 0x134, SYS_RTC_STS = 0x135, SYS_RTC_INT = 0x136, SYS_RTC_BUSY = 0x137,
	SYS_UART_DATA = 0x100, SYS_UART_CTRL = 0x102, SYS_UART_STS = 0x104, // P_UART_Ctrl (bit 14 its sending interrupt's enable), P_UART_Status
	SYS_SPI_CTRL = 0x140, SYS_SPI_TX_STS = 0x141, SYS_SPI_TX = 0x142, SYS_SPI_RX_STS = 0x143, SYS_SPI_RX = 0x144,
	SYS_SPI_MISC = 0x145,                                       // the SPI controller (guide chapter 14)
	SYS_MADC_CTRL = 0x161, SYS_MADC_DATA = 0x162,               // P_MADC_Ctrl, P_MADC_Data (chapter 16)
	SYS_INT_PRIORITY3 = 0xA6,                                   // P_INT_Priority3
	SYS_NF_CTRL = 0x50, SYS_NF_CMD = 0x51, SYS_NF_ADDR_L = 0x52, SYS_NF_ADDR_H = 0x53, SYS_NF_DATA = 0x54,
	SYS_NF_INT = 0x55, SYS_ECC_ERR0 = 0x5E, SYS_ECC_ERR1 = 0x5F, // the NAND controller (guide chapter 17)
	SYS_WATCHDOG = 0x0A,
	SYS_FUSE = 0x2E2,                                           // not in the guide
};

// The picture unit's registers by their address less 0x7000 (MAME's names for them, from GeneralPlus's
// documents)
enum {
	V_IRQ_LINE = 0x36, V_LINE = 0x38, V_PAL_CTRL = 0x3A, V_PEN_X = 0x3E, V_PEN_Y = 0x3F, V_IRQ_EN = 0x62, V_IRQ_STS = 0x63, V_DMA_SRC = 0x70, V_DMA_DST = 0x71,
	V_DMA_SIZE = 0x72, V_FB_GO = 0x7C, V_RAM_BANK = 0x7E, V_PPU = 0x7F, V_RANDOM = 0xE0,
	V_TG_CTRL1 = 0x90, V_TG_FBSADDR = 0x9E, V_TG_H_WIDTH = 0xA1, V_TG_V_WIDTH = 0xA2, // the sensor port
};

static void tickSet(struct GplState* s, unsigned which, uint32_t hz) {
	if (!hz) {
		s->tick[which].period = 0;
		return;
	}
	s->tick[which].period = ((uint64_t) CLOCK << 16) / hz;
	s->tick[which].next = (s->clock << 16) + s->tick[which].period;
	s->tickArmed = true;
}

// A time base's rate from its control register: TimeBaseA 1, 2 or 4 Hz, B 8 to 64 Hz, C 128 to 1024 Hz
// (guide chapter 8), 0 when it's off
static uint32_t timeBaseHz(unsigned which, uint16_t ctrl) {
	unsigned const sel = ctrl & 3;
	if (!(ctrl & 0x2000) || (which == 0 && !sel)) {
		return 0;
	}
	static uint16_t const base[3] = { 1, 8, 128 };
	return (uint32_t) base[which] << (which == 0 ? sel - 1 : sel);
}

static void timeBaseWrite(struct GplState* s, unsigned which, uint16_t v) {
	uint16_t* const r = &s->sys[SYS_TB_A + which];
	// The flag clears with a 1 written to it
	uint16_t const flag = (uint16_t) (*r & 0x8000 & ~v);
	uint32_t const before = timeBaseHz(which, *r);
	*r = (uint16_t) (flag | (v & 0x7FFF));
	uint32_t const hz = timeBaseHz(which, *r);
	if (hz != before) {
		tickSet(s, GPL_TICK_TB_A + which, hz);
	}
}

// The RTC runs from 32768 Hz; here it steps at 2048 Hz, its scheduler's fastest, while RTCEN is set
static void rtcWrite(struct GplState* s, uint16_t v) {
	bool const was = s->sys[SYS_RTC_CTRL] & 0x8000;
	s->sys[SYS_RTC_CTRL] = v;
	if ((v & 0x8000) && !was) {
		s->rtcCount = 0;
		tickSet(s, GPL_TICK_RTC, 2048);
	} else if (!(v & 0x8000)) {
		tickSet(s, GPL_TICK_RTC, 0);
	}
}

// A timer's count rate from its control register (guide chapter 7): source A gated by source B, so one
// held high passes the other; either held low stops it. With two clocks the slower is taken here. Timer
// cascades and the external inputs aren't done.
static double timerHz(const struct GplState* s, uint16_t ctrl) {
	static const double groupB[8] = { 2048, 1024, 256, -1, -1, 0, -2, 0 };
	double const sys = s->cycleScale ? (double) CLOCK / s->cycleScale : 12000000;
	double const groupA[9] = { sys / 2, sys / 256, 32768, 8192, 4096, -2, 0, 0, 0 };
	unsigned const selA = ctrl & 15, selB = ctrl >> 4 & 7;
	double a = selA < 9 ? groupA[selA] : 0, b = groupB[selB];
	if (b == -1) {
		uint32_t const tb = timeBaseHz(selB == 3 ? 1 : 0, s->sys[selB == 3 ? SYS_TB_B : SYS_TB_A]);
		b = tb;
	}
	if (!(ctrl & 0x2000) || a == 0 || b == 0) {
		return 0;
	}
	if (a == -2) {
		return b < 0 ? 0 : b;
	}
	if (b == -2) {
		return a;
	}
	return a < b ? a : b;
}

// A timer counts up from its preload and rolls over from 0xffff to it again: a tick at each roll-over. One that
// is running at the same rate goes on from where it is: its flag being cleared doesn't start it again.
static void timerSet(struct GplState* s, unsigned x) {
	struct GplTick* const t = &s->tick[GPL_TICK_TIMER_A + x];
	uint16_t const* const r = &s->sys[SYS_TIMER_A + x * 8];
	double const hz = timerHz(s, r[0]);
	uint64_t period = 0;
	if (hz > 0) {
		period = (uint64_t) ((double) ((uint64_t) CLOCK << 16) * (65536 - r[2]) / hz);
		if (!period) {
			period = 1;
		}
	}
	if (period != t->period) {
		t->period = period;
		t->next = (s->clock << 16) + period;
		s->tickArmed = true;
	}
}

// The DACs' sample rate: TimerE's roll-overs, or with bit 10 of P_CHA_Ctrl one of the converter's own. The
// guide has only the second; the boards that leave it off set TimerE up for it.
static void dacSet(struct GplState* s) {
	static const uint16_t rates[16] = { 44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000 };
	uint16_t const* const r = &s->sys[SYS_TIMER_E];
	double const hz = (s->sys[SYS_CHA] & 0x400) ? rates[s->sys[SYS_CHA] & 15] : timerHz(s, r[0]) / (65536 - r[2]);
	uint64_t const period = ((s->sys[SYS_CHA] | s->sys[SYS_CHB]) & 0x2000) && hz >= 1 && hz <= 200000 ? (uint64_t) ((double) ((uint64_t) CLOCK << 16) / hz) : 0;
	struct GplTick* const t = &s->tick[GPL_TICK_DAC];
	if (period != t->period) {
		t->period = period;
		t->next = (s->clock << 16) + period;
		s->tickArmed = true;
	}
}

static uint16_t timerCount(const struct GplState* s, unsigned x) {
	struct GplTick const* const t = &s->tick[GPL_TICK_TIMER_A + x];
	uint16_t const preload = s->sys[SYS_TIMER_A + x * 8 + 2];
	if (!t->period) {
		return s->sys[SYS_TIMER_A + x * 8 + 4];
	}
	uint64_t const now = s->clock << 16, left = t->next > now ? t->next - now : 0;
	uint32_t const counts = 65536u - preload;
	uint32_t const gone = counts - (uint32_t) ((double) left * counts / (double) t->period);
	return (uint16_t) (preload + (gone < counts ? gone : counts - 1));
}

static void timersSet(struct GplState* s) {
	for (unsigned x = 0; x < 4; x++) {
		timerSet(s, x);
	}
	dacSet(s);
}

// A flag sets only when its interrupt is enabled (the guide doesn't say)
static void rtcFlag(struct GplState* s, uint16_t flag) {
	s->sys[SYS_RTC_STS] |= flag & s->sys[SYS_RTC_INT];
}

static void rtcStep(struct GplState* s) {
	uint16_t const ctrl = s->sys[SYS_RTC_CTRL];
	s->rtcCount = (s->rtcCount + 1) & 2047;
	// The scheduler: 16 Hz to 2048 Hz by SCHSEL
	if ((ctrl & 0x100) && !(s->rtcCount & (127u >> (ctrl & 7)))) {
		rtcFlag(s, 0x100);
	}
	if (!(ctrl & 0x200) || (s->rtcCount & 1023)) {
		return;
	}
	rtcFlag(s, 1);
	if (s->rtcCount) {
		return;
	}
	rtcFlag(s, 2);
	if (++s->sys[SYS_SEC] >= 60) {
		s->sys[SYS_SEC] = 0;
		rtcFlag(s, 4);
		if (++s->sys[SYS_MIN] >= 60) {
			s->sys[SYS_MIN] = 0;
			rtcFlag(s, 8);
			if (++s->sys[SYS_HOUR] >= 24) {
				s->sys[SYS_HOUR] = 0;
			}
		}
	}
	if ((ctrl & 0x400) && s->sys[SYS_SEC] == s->sys[SYS_ALARM_SEC] && s->sys[SYS_MIN] == s->sys[SYS_ALARM_MIN] &&
	    s->sys[SYS_HOUR] == s->sys[SYS_ALARM_HOUR]) {
		rtcFlag(s, 0x400);
	}
}

// The SPI flash's chip select, port B's pin 4 (the boot ROM's): low while the port drives it low
static bool flashSelected(const struct Gpl* m) {
	return m->flash && (m->s.sys[SYS_IOB + 2] & 0x10) && !(m->s.sys[SYS_IOB + 1] & 0x10);
}

// A remote's radio, an nRF24L01, which the console sends a packet to and gets the remote's answer from with the
// acknowledgement. The answer is ten bytes: the remote's accelerometer in three, two more, the player, the
// second half's stick and accelerometer in three, and the buttons, which are in the byte before the last while
// the second half isn't plugged in, its bytes then 0. To pair, the console sends to an address they all know: first
// AIR_PAIR and an address for the remote, which answers AIR_PAIR and its ID, then AIR_PAIRED, which it repeats.
enum { AIR_ENABLE = 1, AIR_SELECT = 2, AIR_BYTES = 10, AIR_PAIR = 0x88, AIR_PAIRED = 0x89 };
enum { AIR_CONFIG = 0, AIR_STATUS = 7, AIR_RX_ADDRESS = 0x0A, AIR_TX_ADDRESS = 0x10, AIR_FIFO = 0x17 };

static bool airSelected(const struct Gpl* m) {
	return m->ports->remote == 1 && (m->s.sys[SYS_IOA + 2] >> AIR_SELECT & 1) && !(m->s.sys[SYS_IOA + 1] >> AIR_SELECT & 1);
}

// Its registers' reset values, five address bytes among them. No remote is paired: all ones is nobody's address.
static void airReset(struct GplState* s) {
	static uint8_t const start[] = { 0x08, 0x3F, 0x03, 0x03, 0x03, 0x02, 0x0E };
	memcpy(s->airReg, start, sizeof start);
	memset(s->airPaired, 0xFF, sizeof s->airPaired);
}

static uint8_t airAnswer(const struct Gpl* m, unsigned at) {
	unsigned held = 0;
	if (m->s.airSent[5] == AIR_PAIR) {
		return at == 6 ? AIR_PAIR : at == 7 || at == 8 ? 0x5A : 0;
	}
	switch (at) {
	case 0: return (uint8_t) (110 + m->aim[0] / 1100);
	case 1: return (uint8_t) (110 + m->aim[1] / 1100);
	case 2: return 140;
	case 5: return m->s.airSent[5] == AIR_PAIRED ? AIR_PAIRED : 0; // it stays in the console's packets from then on
	case 8:
	case 9:
		for (unsigned i = 0; i < 12; i++) {
			if (m->ports->port[i] == PLUG_PORT_UNIT && (m->buttons >> i & 1)) {
				held |= m->ports->mask[i];
			}
		}
		return (uint8_t) (~held & 0x7F); // low when pressed
	}
	return 0;
}

static uint8_t airByte(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	uint8_t const status = (s->airReg[AIR_STATUS] & 0x70) | (s->airIn ? 0 : 0x0E);
	if (!s->airN) {
		s->airCmd = v;
		s->airN = 1;
		if (v == 0xE1) {
			s->airOut = false;
		} else if (v == 0xE2) {
			s->airIn = false;
		}
		return status;
	}
	unsigned const at = s->airN - 1u, r = s->airCmd & 0x1F;
	bool const address = r == AIR_TX_ADDRESS || r == AIR_RX_ADDRESS;
	s->airN += s->airN < 0xFF;
	if (s->airCmd < 0x20) {
		return r == AIR_STATUS ? status
		     : r == AIR_FIFO   ? (uint8_t) ((s->airIn ? 0 : 1) | (s->airOut ? 0 : 0x10))
		     : address         ? s->airAddress[at % 5]
		                       : s->airReg[r];
	}
	if (s->airCmd < 0x40) {
		if (r == AIR_STATUS) {
			s->airReg[r] &= (uint8_t) ~(v & 0x70);
		} else if (address) {
			s->airAddress[at % 5] = v;
		} else {
			s->airReg[r] = v;
		}
	} else if (s->airCmd == 0x60) {
		return AIR_BYTES;
	} else if (s->airCmd == 0x61) {
		s->airIn = s->airIn && at < AIR_BYTES - 1;
		return airAnswer(m, at);
	} else if (s->airCmd == 0xA0) {
		s->airSent[at % sizeof s->airSent] = v;
		s->airOut = true;
	}
	return status;
}

// Another remote's radio, whose registers are 16 bits: a command byte, the register with bit 7 set to read it, then
// the value's two bytes, high first. WAVE_FIFO takes and gives a packet, a byte at a time, and WAVE_LINK sends it or
// listens, its packet line up once that's done. A packet is how many bytes follow, the remote's number in two, low
// first, and the kind. A remote that pairs or comes back answers with the kind it got. WAVE_ASK and WAVE_ASK_AGAIN
// get the buttons, low when pressed, and six signed words, low byte first: three of tilt, in which WAVE_G is the
// force at rest, and three that stay 0. WAVE_TRIM gets six words of trim.
enum { WAVE_SELECT = 11, WAVE_LINE = 8, WAVE_LINK = 7, WAVE_FIFO = 0x50, WAVE_CLEAR = 0x52, WAVE_ID = 0x5A5A, WAVE_G = 0x100 };
enum { WAVE_PAIR = 8, WAVE_BACK = 10, WAVE_ASK = 16, WAVE_ASK_AGAIN = 20, WAVE_TRIM = 36 };

static bool waveSelected(const struct Gpl* m) {
	return m->ports->remote == 2 && (m->s.sys[SYS_IOB + 2] >> WAVE_SELECT & 1) && !(m->s.sys[SYS_IOB + 1] >> WAVE_SELECT & 1);
}

static uint8_t waveAnswer(const struct Gpl* m, unsigned at) {
	struct GplState const* const s = &m->s;
	unsigned const kind = s->airSent[3];
	bool const asked = kind == WAVE_ASK || kind == WAVE_ASK_AGAIN;
	switch (at) {
	case 0: return asked ? 16 : kind == WAVE_TRIM ? 15 : 3;
	case 1: return kind == WAVE_PAIR ? WAVE_ID & 0xFF : s->airSent[1];
	case 2: return kind == WAVE_PAIR ? WAVE_ID >> 8 : s->airSent[2];
	case 3: return (uint8_t) kind;
	}
	if (!asked) {
		return 0;
	}
	if (at == 4) {
		unsigned held = 0;
		for (unsigned i = 0; i < 12; i++) {
			if (m->ports->port[i] == PLUG_PORT_UNIT && (m->buttons >> i & 1)) {
				held |= m->ports->mask[i];
			}
		}
		return (uint8_t) ~held;
	}
	int const force[3] = { m->aim[0] * WAVE_G / 32768, m->aim[1] * WAVE_G / 32768, WAVE_G };
	unsigned const word = (at - 5) / 2;
	return word < 3 ? (uint8_t) ((unsigned) force[word] >> ((at - 5) % 2 * 8)) : 0;
}

static uint8_t waveByte(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	if (!s->airN) {
		s->airCmd = v;
		s->airN = 1;
		return 0;
	}
	unsigned const at = s->airN - 1u, r = s->airCmd & 0x7F;
	s->airN += s->airN < 0xFF;
	if (s->airCmd & 0x80) {
		if (r == WAVE_FIFO) {
			s->waveAt += s->waveAt < 0xFF;
			return waveAnswer(m, s->waveAt - 1u);
		}
		// Its clock runs and it's in step, with no error in the packet
		unsigned const value = r == 3 ? 0x1800 : r == 0x40 ? 0xC000 : r < 64 ? s->waveReg[r] : 0;
		return (uint8_t) (at ? value : value >> 8);
	}
	if (r == WAVE_FIFO) {
		s->airSent[at % sizeof s->airSent] = v;
	} else if (r == WAVE_CLEAR) {
		s->waveAt = 0;
	} else if (r < 64) {
		s->waveReg[r] = (uint16_t) (s->waveReg[r] << 8 | v);
		if (r == WAVE_LINK && at == 1) {
			bool const sends = s->waveReg[r] & 0x100, listens = s->waveReg[r] & 0x80;
			s->waveLine = false;
			s->airAt = sends || (listens && s->airOut) ? s->clock + CLOCK / 4000 : 0;
			s->airOut = sends || (s->airOut && !listens); // what was sent last has one answer
		}
	}
	return 0;
}

// Its select and enable pins: enabled with a packet to send and set to transmit, it has the answer half a
// millisecond later
static void airStep(struct Gpl* m) {
	struct GplState* const s = &m->s;
	bool const enabled = s->sys[SYS_IOA + 1] >> AIR_ENABLE & 1;
	if (!airSelected(m)) {
		s->airN = 0;
	}
	if (enabled && !s->airEnabled && s->airOut && (s->airReg[AIR_CONFIG] & 3) == 2) {
		s->airAt = s->clock + CLOCK / 2000;
	}
	s->airEnabled = enabled;
}

static void airTick(struct GplState* s, bool wave) {
	static uint8_t const pairing[5] = { 0xE3, 0xC3, 0xAA, 0xE5, 0x53 };
	if (!s->airAt || s->clock < s->airAt) {
		return;
	}
	s->airAt = 0;
	if (wave) {
		s->waveLine = true;
		return;
	}
	bool const pairs = !memcmp(s->airAddress, pairing, sizeof pairing);
	uint8_t flags = 0x10; // nobody answered
	if (pairs || !memcmp(s->airAddress, s->airPaired, sizeof s->airPaired)) {
		flags = 0x60;
		s->airOut = false;
		s->airIn = true;
		if (pairs && s->airSent[5] == AIR_PAIR) {
			memcpy(s->airPaired, s->airSent, sizeof s->airPaired);
		}
	}
	s->airReg[AIR_STATUS] |= flags;
	if (flags & ~s->airReg[AIR_CONFIG]) {
		s->sys[SYS_INT1] |= 1;
	}
}

// A byte into the SPI flash and the one it gives back: the usual 25-series commands. It answers with
// Macronix's ID and its size, whatever the maker, as the boot ROM takes only 0xC2 or 0xD2.
static uint8_t flashByte(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	uint32_t const n = s->flashN++;
	if (!n) {
		s->flashCmd = v;
		s->flashAt = 0;
		switch (v) {
		case 0x06: s->flashWel = 2; break;
		case 0x04: s->flashWel = 0; break;
		case 0xB7: s->flashWide = 1; break;
		case 0xE9: s->flashWide = 0; break;
		}
		return 0xFF;
	}
	switch (s->flashCmd) {
	case 0x05:
		return s->flashWel;
	case 0x9F: {
		uint8_t bits = 0;
		while ((2u << bits) <= m->flashSize) {
			bits++;
		}
		uint8_t const id[3] = {0xC2, 0x20, bits};
		return id[(n - 1) % 3];
	}
	case 0x03: case 0x0B: case 0x13: case 0x0C: {
		uint32_t const address = s->flashWide || s->flashCmd == 0x13 || s->flashCmd == 0x0C ? 4 : 3;
		if (n <= address) {
			s->flashAt = s->flashAt << 8 | v;
			return 0xFF;
		}
		if ((s->flashCmd == 0x0B || s->flashCmd == 0x0C) && n == address + 1) {
			return 0xFF;
		}
		return m->flash[s->flashAt++ % m->flashSize];
	}
	}
	return 0xFF;
}

// A motion sensor in the handle, a BMA150: a register's number, bit 7 set to read it, then its byte. 2 to 7 are the
// three axes, each ten bits at the top of two bytes, low first, with a bit for a new reading at the bottom; 0x14 has the
// range in bits 3-4: 256, 128 or 64 for the force at rest.
enum { MOTION_REMOTE = 4, MOTION_FORWARD = 5, MOTION_SELECT = 3, MOTION_RANGE = 0x14 };

static bool motionSensor(const struct Gpl* m) {
	return m->ports->remote == MOTION_REMOTE || m->ports->remote == MOTION_FORWARD;
}

static bool motionSelected(const struct Gpl* m) {
	return motionSensor(m) && (m->s.sys[SYS_IOB + 2] >> MOTION_SELECT & 1) &&
	       !(m->s.sys[SYS_IOB + 1] >> MOTION_SELECT & 1);
}

// Held level, the handle leans back halfway, with gravity shared evenly by its Y and Z. The stick tilts it up to 30
// degrees each way from there, as far as the program follows it
static void motionTilt(const struct Gpl* m, int force, int axis[3]) {
	int const roll = m->aim[0] / 55, pitch = (m->ports->remote == MOTION_FORWARD ? -1 : 1) * (m->aim[1] / 55);
	int const way[3] = { -roll * 181 / 128, 1024 - pitch, 1024 + pitch };   // 181/128 is the square root of 2
	int const square = way[0] * way[0] + way[1] * way[1] + way[2] * way[2];
	int length = 1024;
	while ((length + 1) * (length + 1) <= square) {
		length++;
	}
	for (unsigned i = 0; i < 3; i++) {
		axis[i] = way[i] * force / length;
	}
}

// On a handle that has a D-pad too, L, R and X flick it left, right and forward, once a press: a push for three frames
// and the stop for three more, both harder than the finest range can show. The games want both halves. How hard and how
// long are this emulator's choice
enum { FLICK_FRAMES = 3, FLICK_FORCE = 700 };   // in 256ths of 1 g

static void motionFlicked(struct Gpl* m) {
	struct GplState* const s = &m->s;
	int const way = (m->buttons & PLUG_L) ? 1 : (m->buttons & PLUG_R) ? 2 : (m->buttons & PLUG_X) ? 3 : 0;
	if (s->tiltJerk[0]) {
		s->tiltJerk[0]--;
	} else if (way && way != s->tiltAim[1]) {
		s->tiltJerk[0] = 2 * FLICK_FRAMES;
		s->tiltAim[0] = (int16_t) way;
	}
	s->tiltAim[1] = (int16_t) way;
}

static void motionFlick(const struct Gpl* m, int force, int axis[3]) {
	static int8_t const ways[4][3] = { { 0, 0, 0 }, { -1, 0, 0 }, { 1, 0, 0 }, { 0, 1, -1 } };
	if (!m->s.tiltJerk[0]) {
		return;
	}
	int const push = (m->s.tiltJerk[0] > FLICK_FRAMES ? FLICK_FORCE : -FLICK_FORCE) * force / 256;
	for (unsigned i = 0; i < 3; i++) {
		int const v = axis[i] + ways[m->s.tiltAim[0] & 3][i] * push;
		axis[i] = v > 511 ? 511 : v < -512 ? -512 : v;
	}
}

static uint8_t motionByte(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	if (!s->airN) {
		s->airCmd = v;
		s->airN = 1;
		return 0xFF;
	}
	unsigned const r = s->airCmd & 0x7F;
	if (!(s->airCmd & 0x80)) {
		if (r < 64) {
			s->waveReg[r] = v;
		}
		return 0xFF;
	}
	if (r >= 2 && r < 8) {
		int const force = 256 >> (s->waveReg[MOTION_RANGE] >> 3 & 3);
		int axis[3];
		motionTilt(m, force, axis);
		motionFlick(m, force, axis);
		unsigned const word = ((unsigned) axis[r / 2 - 1] & 0x3FF) << 6 | 1;
		return (uint8_t) (r & 1 ? word >> 8 : word);
	}
	return r == 0 ? 2 : r < 64 ? (uint8_t) s->waveReg[r] : 0;
}

// The SPI controller as master: a byte written goes out at once and the one read back joins the receive
// FIFO. With nothing selected that's 0xFF (the guide doesn't say), or the byte sent in loop-back mode.
static void spiSend(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	uint16_t const ctrl = s->sys[SYS_SPI_CTRL];
	if (!(ctrl & 0x8000) || (ctrl & 0x100)) {
		return;
	}
	uint8_t const out = flashSelected(m) ? flashByte(m, v) : airSelected(m) ? airByte(m, v) : waveSelected(m) ? waveByte(m, v) :
	                    motionSelected(m) ? motionByte(m, v) : 0xFF, in = (ctrl & 0x2000) ? v : out;
	if (s->spiRxCount == 8) {
		s->sys[SYS_SPI_RX_STS] |= 0x100;
		if (!(s->sys[SYS_SPI_MISC] & 0x200)) {
			return;
		}
		s->spiRx[(s->spiRxAt + 7) & 7] = in;
		return;
	}
	s->spiRx[(s->spiRxAt + s->spiRxCount++) & 7] = in;
}

// The transmit FIFO is always empty here, so its flag is up; the receive flag is up once the FIFO holds more
// than RXFLEV bytes. With SMART set both follow the levels, else they stay until cleared.
static void spiFlags(struct GplState* s, bool sent) {
	bool const smart = s->sys[SYS_SPI_MISC] & 0x100;
	bool const rx = s->spiRxCount > (s->sys[SYS_SPI_RX_STS] >> 4 & 7);
	if (smart || sent) {
		s->sys[SYS_SPI_TX_STS] |= 0x8000;
	}
	if (smart) {
		s->sys[SYS_SPI_RX_STS] = (uint16_t) ((s->sys[SYS_SPI_RX_STS] & 0x7FFF) | (rx ? 0x8000 : 0));
	} else if (rx) {
		s->sys[SYS_SPI_RX_STS] |= 0x8000;
	}
}

// The oldest byte of the receive FIFO
static uint8_t spiTake(struct GplState* s) {
	uint8_t const v = s->spiRx[s->spiRxAt];
	s->spiRxAt = (s->spiRxAt + 1) & 7;
	s->spiRxCount--;
	spiFlags(s, false);
	return v;
}

static bool gplSoundIrq(const struct SpgSound* s);
static bool gplSoundFiq(const struct SpgSound* s);

// TimerA-D's interrupts, flag and enable set: on IRQ4, or FIQ with their bits 12-15 of P_INT_Priority2
static bool timerLines(const struct GplState* s, bool fiq) {
	for (unsigned x = 0; x < 4; x++) {
		bool const toFiq = s->sys[SYS_INT_PRIORITY2] >> (12 + x) & 1;
		if ((s->sys[SYS_TIMER_A + x * 8] & 0xC000) == 0xC000 && toFiq == fiq) {
			return true;
		}
	}
	return false;
}

// The DACs' FIFO interrupts, flag and enable set: on IRQ0, or FIQ with bits 5 and 6 of P_INT_Priority1
static bool dacLines(const struct GplState* s, bool fiq) {
	return ((s->sys[SYS_CHA] & 0xC000) == 0xC000 && (s->sys[SYS_INT_PRIORITY1] >> 5 & 1) == fiq) ||
	       ((s->sys[SYS_CHB] & 0xC000) == 0xC000 && (s->sys[SYS_INT_PRIORITY1] >> 6 & 1) == fiq);
}

// The IRQ lines: DACs (IRQ0), PPU (IRQ5), sound (IRQ4), TimeBaseA and B and the RTC's events (IRQ7), TimeBaseC and the
// scheduler (IRQ6), DMA and SPI (IRQ3)
// The serial port's interrupt: ready for more to send with bit 14 set, or a byte in with bit 15
static bool serialLine(const struct GplState* s) {
	uint16_t const on = s->sys[SYS_UART_CTRL];
	return (on & 0x4000) || ((on & 0x8000) && s->serialAt < s->serialSent);
}

static unsigned gplIrq(struct Gpl* m) {
	struct GplState* const s = &m->s;
	unsigned lines = 0;
	if (s->videoIrq & s->video[V_IRQ_EN]) {
		lines |= 1u << 5;
	}
	// The sound block's beat counter and channels, on IRQ4 with the timers (MAME's lead) unless FIQ is chosen
	if (!(s->sys[SYS_INT_PRIORITY3] & 4) && (gplSoundIrq(&s->sound) || gplSoundFiq(&s->sound))) {
		lines |= 1u << 4;
	}
	if (dacLines(s, false)) {
		lines |= 1;
	}
	if (s->sys[SYS_INT1] & s->sys[SYS_MINT_CTRL] & 1) { // external interrupt A
		lines |= 1u << 2;
	}
	if (timerLines(s, false)) {
		lines |= 1u << 4;
	}
	for (unsigned ch = 0; ch < 4; ch++) {
		if ((s->sys[SYS_DMA_INT] >> ch & 1) && (s->sys[SYS_DMA + ch * 8] & 0x100)) {
			lines |= 1u << 3;
		}
	}
	for (unsigned i = 0; i < 3; i++) {
		uint16_t const tb = s->sys[SYS_TB_A + i];
		if ((tb & 0xC000) == 0xC000) {
			lines |= 1u << (i == 2 ? 6 : 7);
		}
	}
	if ((s->sys[SYS_SPI_TX_STS] & 0xC000) == 0xC000 || (s->sys[SYS_SPI_RX_STS] & 0xC000) == 0xC000) {
		lines |= 1u << 3;
	}
	if (serialLine(s)) {
		lines |= 1u << 3;
	}
	if (s->sys[SYS_RTC_STS] & 0x100) {
		lines |= 1u << 6;
	}
	if (s->sys[SYS_RTC_STS] & 0x40F) {
		lines |= 1u << 7;
	}
	return lines;
}

// The sound block's interrupts with bit 2 of P_INT_Priority3 set: the games that set it have their handler
// on FIQ and none on IRQ4
static bool gplFiq(struct Gpl* m) {
	return ((m->s.sys[SYS_INT_PRIORITY3] & 4) && (gplSoundIrq(&m->s.sound) || gplSoundFiq(&m->s.sound))) ||
	       timerLines(&m->s, true) || dacLines(&m->s, true);
}

static uint16_t portOut(const struct GplState* s, unsigned port);

// Where the chip-select space's word a falls on a board with RAM: the devices follow each other, each
// (CSnSIZE + 1) * 64K words from bits 15-8 of P_MCSn_Ctrl (guide chapter 3); NULL past CS1. Chip select 0
// is the ROM and 1 the RAM, or on a NAND board the chip select of 64K words is its small RAM and the larger
// its SDRAM (most put the small one on 0, some the other way).
static uint16_t* csRamAt(const struct Gpl* m, uint32_t a, bool* rom) {
	uint32_t const cs0 = ((uint32_t) (m->s.sys[SYS_MCS0] >> 8) + 1) << 16;
	uint32_t const cs1 = ((uint32_t) (m->s.sys[SYS_MCS0 + 1] >> 8) + 1) << 16;
	bool const nand = (m->board->flags & (PLUG_BOARD_NAND | PLUG_BOARD_SPI)) != 0;
	*rom = !nand && a < cs0;
	if (*rom || (a >= cs0 && a - cs0 >= cs1)) {
		return NULL;
	}
	uint32_t const size = a < cs0 ? cs0 : cs1, at = a < cs0 ? a : a - cs0;
	if (nand && size == 0x10000) {
		return &m->csRam[m->board->ramWords + at];
	}
	return &m->csRam[at & (m->board->ramWords - 1)];
}

// Where the chip-select space's word a falls in a cartridge, on chip select 2 behind the ROM and the RAM, repeating
// through the 16M words it can have; NULL without one
static uint16_t const* cartAt(const struct Gpl* m, uint32_t a) {
	uint32_t const from = ((uint32_t) (m->s.sys[SYS_MCS0] >> 8) + (m->s.sys[SYS_MCS0 + 1] >> 8) + 2) << 16;
	if (!m->cart || a < from || a - from >= 0x1000000) {
		return NULL;
	}
	return &m->cart[(a - from) & m->cartMask];
}

// Where n words from a, an address as the picture unit has it, are in the board's RAM, or NULL if they aren't all
// there in one piece; rom is set where they start in the ROM. As csRamAt, with the last word's place got from the first's
static inline const uint16_t* ramRun(const struct Gpl* m, uint32_t a, unsigned n, bool* rom) {
	uint32_t const cs0 = ((uint32_t) (m->s.sys[SYS_MCS0] >> 8) + 1) << 16;
	uint16_t const* const at = csRamAt(m, a, rom);
	if (!at) {
		return NULL;
	}
	uint32_t const cs1 = ((uint32_t) (m->s.sys[SYS_MCS0 + 1] >> 8) + 1) << 16;
	uint32_t const left = a < cs0 ? cs0 - a : cs0 + cs1 - a;
	size_t const word = (size_t) (at - m->csRam), size = m->board->ramWords;
	return n <= left && (word >= size || n <= size - word) ? at : NULL;
}

const uint16_t* gplRamRun(const struct Gpl* m, uint32_t a, unsigned n) {
	bool rom;
	return m->csRam && a >= 0x20000 ? ramRun(m, a - 0x20000, n, &rom) : NULL;
}

// Where the ROM's 4M-word bank starts that the board's pins pick: D15 the lowest line, then D14, B5 and B7
static uint32_t romBank(const struct Gpl* m) {
	if (!(m->board->flags & PLUG_BOARD_PORTBD_BANK)) {
		return 0;
	}
	unsigned const b = portOut(&m->s, 1) & m->s.sys[SYS_IOB + 2], d = portOut(&m->s, 3) & m->s.sys[SYS_IOD + 2];
	return ((d >> 15 & 1) | (d >> 14 & 1) << 1 | (b >> 5 & 1) << 2 | (b >> 7 & 1) << 3) << 22;
}

static inline uint32_t romAt(const struct Gpl* m, uint32_t a) {
	return m->board->flags & PLUG_BOARD_PORTBD_BANK ? ((a & 0x3FFFFF) | m->romBank) & m->romMask : a & m->romMask;
}

// A word of the chip-select space: the ROM, repeating, and any RAM on chip select 1
uint16_t gplCsRead(const struct Gpl* m, uint32_t a) {
	if (m->csRam) {
		bool rom;
		uint16_t const* const at = csRamAt(m, a, &rom);
		if (!rom) {
			uint16_t const* const word = at ? at : cartAt(m, a);
			return word ? *word : 0;
		}
	}
	uint32_t w = romAt(m, a);
	if (m->board->flags & PLUG_BOARD_PORTD_BANK) {
		w = ((a & 0xFFFFF) + (uint32_t) (m->s.sys[SYS_IOD + 1] >> 10) * 0x40000) & m->romMask;
	}
	if (m->board->flags & PLUG_BOARD_PORTA_BANK) {
		unsigned const pins = portOut(&m->s, 0) & m->s.sys[SYS_IOA + 2];
		// The dump has address lines 22 and 23 the other way round: line 23 comes from pin 13
		w = ((a & 0x3FFFFF) | (uint32_t) (pins >> 13 & 1) << 22 | (a >> 22 & 1) << 23 | (uint32_t) (pins >> 14) << 24) & m->romMask;
	}
	return w < m->romWords ? m->rom[w] : 0;
}
#define csRead gplCsRead

// The same as gplRamRun for reading only, so the ROM counts too where no port pins bank it
const uint16_t* gplRun(const struct Gpl* m, uint32_t a, unsigned n) {
	if (a < 0x20000 || !n) {
		return NULL;
	}
	uint32_t const at = a - 0x20000;
	if (m->csRam) {
		bool rom;
		uint16_t const* const ram = ramRun(m, at, n, &rom);
		if (!rom) {
			return ram;
		}
		if (n > (((uint32_t) (m->s.sys[SYS_MCS0] >> 8) + 1) << 16) - at) {
			return NULL;
		}
	}
	uint32_t const w = romAt(m, at);
	if (n > 0x400000 - (at & 0x3FFFFF) && (m->board->flags & PLUG_BOARD_PORTBD_BANK)) {
		return NULL;
	}
	if ((m->board->flags & (PLUG_BOARD_PORTD_BANK | PLUG_BOARD_PORTA_BANK)) || w >= m->romWords || n > m->romWords - w) {
		return NULL;
	}
	return &m->rom[w];
}

// Before a word of the board's RAM changes, which may be code that's been compiled
static inline void codeCheck(struct Gpl* m, const uint16_t* at, uint16_t v) {
	if (m->jit && m->codeFlags[(size_t) (at - m->csRam) / UNSP_JIT_GRAIN]) {
		unspJitWritten(m->jit, at, v);
	}
}

static void csWrite(struct Gpl* m, uint32_t a, uint16_t v) {
	if (m->csRam) {
		bool rom;
		uint16_t* const at = csRamAt(m, a, &rom);
		if (at) {
			codeCheck(m, at, v);
			*at = v;
		}
	}
}

// n words of the board's RAM written in order, from as many words or, with fill, one word again and again
static void ramWrite(struct Gpl* m, uint16_t* to, const uint16_t* from, uint32_t n, bool fill) {
	while (n) {
		size_t const at = (size_t) (to - m->csRam);
		uint32_t k = m->jit ? UNSP_JIT_GRAIN - (uint32_t) (at % UNSP_JIT_GRAIN) : n;
		k = k < n ? k : n;
		if (m->jit && m->codeFlags[at / UNSP_JIT_GRAIN]) {
			for (uint32_t i = 0; i < k; i++) {
				uint16_t const v = from[fill ? 0 : i];
				unspJitWritten(m->jit, &to[i], v);
				to[i] = v;
			}
		} else if (fill) {
			for (uint32_t i = 0; i < k; i++) {
				to[i] = *from;
			}
		} else {
			memmove(to, from, k * sizeof *to);
		}
		to += k;
		from += fill ? 0 : k;
		n -= k;
	}
}

static void gplWrite(struct Gpl* m, uint32_t a, uint16_t v);

// The drawn line's first n words written to a, an address as the picture unit has it
void gplGraphicsLine(struct Gpl* m, uint32_t a, const uint16_t* from, unsigned n) {
	uint16_t* const to = (uint16_t*) (uintptr_t) gplRamRun(m, a, n);
	if (to) {
		ramWrite(m, to, from, n, false);
		return;
	}
	for (unsigned x = 0; x < n; x++) {
		gplGraphicsWrite(m, a + x, from[x]);
	}
}

// A word written where the picture unit's addresses point: below the chip-select space into the CPU's map
void gplGraphicsWrite(struct Gpl* m, uint32_t a, uint16_t v) {
	if (a < 0x20000) {
		gplWrite(m, a, v);
	} else {
		csWrite(m, a - 0x20000, v);
	}
}

// Whether pin (1 + port * 16 + pin) is an output driven low
static bool drivenLow(const struct GplState* s, unsigned pin) {
	const uint16_t* const io = &s->sys[SYS_IOA + (pin - 1) / 16 * 8];
	return (io[2] & ~io[1]) >> (pin - 1) % 16 & 1;
}

// The spot of a touch panel the stick points at, a pin of each side; false without a panel
static bool touched(const struct PlugPorts* p, const int16_t aim[2], unsigned pin[2]) {
	for (unsigned side = 0; side < 2; side++) {
		uint8_t const* const pins = side ? p->down : p->across;
		unsigned n = 0;
		while (n < 8 && pins[n]) {
			n++;
		}
		if (!n) {
			return false;
		}
		pin[side] = pins[(unsigned) (aim[side] + 32768) * n >> 16];
	}
	return true;
}

static uint16_t portOut(const struct GplState* s, unsigned port);
enum { HANDHELD_BUTTON = 200 };   // and up: a key that's on Plug's button of that number

// The port's pins that pressed keys of a matrix pull low: a key joins two pins, and one has to be driven low
static uint16_t matrixLow(const struct Gpl* m, unsigned port) {
	uint16_t low = 0;
	for (unsigned i = 0; i < 12; i++) {
		unsigned const row = m->ports->row[i];
		if (row && (m->buttons >> i & 1) && m->ports->port[i] == port && drivenLow(&m->s, row)) {
			low |= m->ports->mask[i];
		}
	}
	unsigned pin[2];
	if ((m->buttons & PLUG_A) && touched(m->ports, m->aim, pin)) {
		for (unsigned side = 0; side < 2; side++) {
			if ((pin[side] - 1) / 16 == port && drivenLow(&m->s, pin[!side])) {
				low |= (uint16_t) (1u << (pin[side] - 1) % 16);
			}
		}
	}
	return low;
}

// The cartridge handheld's keyboard, its six columns' nine keys each, as 1 + enum PlugKey and 0 for none. Besides the
// letters it has left and right, brightness (X), volume down and up (L, R) and help (Y). Home is on B too. The off switch
// (column 3, row 5) is left out
#define LETTER(c) (1 + PLUG_KEY_A + (c) - 'A')
static uint8_t const handheldKeys[6][9] = {
	{ LETTER('W'), LETTER('E'), LETTER('R'), LETTER('T'), LETTER('Y'), LETTER('U'), LETTER('I'), LETTER('O'), LETTER('P') },
	{ LETTER('A'), LETTER('S'), LETTER('D'), LETTER('F'), LETTER('G'), LETTER('H'), LETTER('J'), LETTER('K'), LETTER('L') },
	{ 1 + PLUG_KEY_SHIFT, LETTER('Z'), LETTER('X'), LETTER('C'), LETTER('V'), LETTER('B'), LETTER('N'), LETTER('M'), 1 + PLUG_KEY_ERASE },
	{ LETTER('Q'), 1 + PLUG_KEY_MODE, 0, HANDHELD_BUTTON + 2, 1 + PLUG_KEY_SPACE },
	{ HANDHELD_BUTTON + 6, HANDHELD_BUTTON + 8, HANDHELD_BUTTON + 9, HANDHELD_BUTTON + 3, 1 + PLUG_KEY_ENTER, 1 + PLUG_KEY_HOME, 0, 0, HANDHELD_BUTTON + 7 },
};

// Its rows on port B, high where a held key joins one to a column that's driven high
static uint16_t handheldRows(const struct Gpl* m) {
	static uint8_t const column[6] = { 2 * 16 + 7, 2 * 16 + 6, 2 * 16 + 10, 2 * 16 + 9, 2 * 16 + 5, 4 * 16 + 2 };
	static uint8_t const row[9] = { 5, 6, 7, 10, 11, 12, 13, 14, 15 };
	uint16_t high = 0;
	for (unsigned c = 0; c < 6; c++) {
		if (!(portOut(&m->s, column[c] / 16) >> column[c] % 16 & 1)) {
			continue;
		}
		for (unsigned r = 0; r < 9; r++) {
			unsigned const key = handheldKeys[c][r];
			bool const held = key >= HANDHELD_BUTTON ? m->buttons >> (key - HANDHELD_BUTTON) & 1 :
			                  key && ((m->typed >> (key - 1) & 1) || (key == 1 + PLUG_KEY_ENTER && (m->buttons & PLUG_START)) ||
			                          (key == 1 + PLUG_KEY_HOME && (m->buttons & PLUG_B)));
			high |= (uint16_t) (held << row[r]);
		}
	}
	return high;
}

// The upright handheld's: one sheet between port E's pins 2 and 14, measured on channel 3 across the picture, the other
// between 1 and 15, on channel 2 down it. With 2 driven high alone, a touch lifts 1. The limits are the ones the program
// has built in
static uint16_t uprightTouch(const struct Gpl* m, unsigned channel) {
	if (!(m->buttons & PLUG_A)) return 0;
	return (uint16_t) (channel == 3 ? 0x1080 + ((unsigned) (m->aim[0] + 32768) * 0xD820u >> 16) : 0x0D20 + ((unsigned) (m->aim[1] + 32768) * 0xD910u >> 16));
}

// Its touch screen, a sheet across between port E's pins 7 and 8 and one down between 9 and 10. The converter's
// channels 0 to 3 are on pins 8, 7, 9 and 10: a pin that's driven reads its own level, which the program takes the
// range from, and one that isn't reads how far along the other sheet a touch joins them.
static uint16_t handheldTouch(const struct Gpl* m, unsigned channel) {
	static uint8_t const pin[4] = { 8, 7, 9, 10 };
	const uint16_t* const io = &m->s.sys[SYS_IOA + 4 * 8];
	if (m->handheld > 1) {   // the later ones': a channel for each way, across from the right and then down from the bottom,
		                     // between the limits their programs have built in
		unsigned const across = m->handheld == 2 ? 2 : 3;
		if (channel != across && channel != across - 1) {
			return 0xFFF0;   // (channel 0 is the battery)
		}
		if (!(m->buttons & PLUG_A)) {
			return 0;
		}
		unsigned const to = ((unsigned) ~m->aim[channel != across] + 32768u) & 0xFFFF;
		return (uint16_t) ((channel == across ? 469 + (to * 3148 >> 16) : 752 + (to * 2605 >> 16)) << 4);
	}
	if (io[2] >> pin[channel] & 1) {
		return portOut(&m->s, 4) >> pin[channel] & 1 ? 0xFFF0 : 0;
	}
	if (!(m->buttons & PLUG_A)) {
		return 0xFFF0;
	}
	// The program leaves 0x70 off each end, and takes the way across from the right and the way down from the bottom
	unsigned const at = (unsigned) (32767 - m->aim[channel < 2]);
	return (uint16_t) ((0x70 + (at * 0xF1Fu >> 16)) << 4);
}

// A Bosch BMA250 accelerometer (its data sheet's SPI and register map) on port B: chip select 12, clock 13,
// in 15, out 14. A read's command bit and seven of address, then eight bits out, each after the clock falls.
enum { TILT_CS = 1 << 12, TILT_CLK = 1 << 13, TILT_OUT = 1 << 14, TILT_IN = 1 << 15 };

static uint8_t tiltRegister(const struct Gpl* m, unsigned r) {
	// 256 steps to 1 g in ten bits, the top eight in the second register. Held level, tilted by the stick to
	// 1 g each way.
	int g[3] = { m->aim[0] / 128, m->aim[1] / 128, 0 };
	int const left = 65536 - g[0] * g[0] - g[1] * g[1];
	while (g[2] < 255 && (g[2] + 1) * (g[2] + 1) <= left) {
		g[2]++;
	}
	for (unsigned i = 0; i < 2; i++) {
		int const v = g[i] + m->s.tiltJerk[i];
		g[i] = v > 511 ? 511 : v < -512 ? -512 : v;
	}
	if (r >= 2 && r < 8) {
		unsigned const v = (unsigned) g[(r - 2) / 2] << 6 & 0xFFC0;
		return (uint8_t) ((r & 1) ? v >> 8 : (v & 0xC0) | 1);
	}
	if (r == 0x0C) {
		// Which way it's held: bit 7 flat (within about 20 degrees), 4-5 which edge is up
		if ((g[0] * g[0] + g[1] * g[1]) * 8 < g[2] * g[2]) {
			return 0x80;
		}
		return abs(g[1]) < abs(g[0]) ? (g[0] < 0 ? 0x10 : 0) : g[1] < 0 ? 0x20 : 0x30;
	}
	return r == 0 ? 3 : 0;
}

// A quick move of the stick jerks the unit as well as tilting it, and that dies away over a few frames
static void tiltMoved(struct Gpl* m) {
	for (unsigned i = 0; i < 2; i++) {
		m->s.tiltJerk[i] = (int16_t) (m->s.tiltJerk[i] * 3 / 4 + (m->aim[i] - m->s.tiltAim[i]) / 96);
		m->s.tiltAim[i] = m->aim[i];
	}
}

// Port B's outputs changed from before
static void tiltStep(struct Gpl* m, uint16_t before) {
	struct GplState* const s = &m->s;
	uint16_t const now = s->sys[SYS_IOB + 1] & s->sys[SYS_IOB + 2];
	if (now & TILT_CS) {
		s->tiltCount = 0;
	} else if ((now & ~before & TILT_CLK) && s->tiltCount < 16) {
		if (s->tiltCount++ < 8) {
			s->tiltCmd = (uint8_t) (s->tiltCmd << 1 | ((now & TILT_IN) != 0));
		}
	} else if ((before & ~now & TILT_CLK) && s->tiltCount >= 8) {
		s->tiltOut = s->tiltCount == 8 ? tiltRegister(m, s->tiltCmd & 0x7F) : (uint8_t) (s->tiltOut << 1);
	}
}

// A save EEPROM's two lines, pulled up where the chip lets go of them. Its clock may be on another port than its data
// What a port's output pins drive: its buffer, turned over where the attribute bit is clear (GPL162002A guide,
// section 5.3)
static uint16_t portOut(const struct GplState* s, unsigned port) {
	const uint16_t* const io = &s->sys[SYS_IOA + port * 8];
	return (uint16_t) ((io[1] ^ ~io[3]) & io[2]);
}

static bool eepromLine(const struct GplState* s, unsigned pin) {
	unsigned const port = pin / 16;
	return ((portOut(s, port) | ~s->sys[SYS_IOA + port * 8 + 2]) >> (pin & 15)) & 1;
}

static void eepromStep(struct Gpl* m) {
	const struct PlugBoard* const b = m->board;
	i2cMemLines(&m->s.eeprom, eepromLine(&m->s, b->eepromScl), eepromLine(&m->s, b->eepromPort * 16u + b->eepromSda));
}

// The camera's registers, as an OmniVision OV7670's: 0x0A and 0x0B say which chip it is, and register
// 0x12's top bit puts them all back
enum { CAMERA_DEVICE = 0x42, CAMERA_COM7 = 0x12 };

static void cameraReset(struct I2cMem* c) {
	memset(c->data, 0, sizeof c->data);
	c->data[0x0A] = 0x76;
	c->data[0x0B] = 0x73;
}

// One handheld's other two chips on the camera's bus: a PCF8563 clock and an MPU-6050 motion sensor, whose readings
// are two bytes each, high first: acceleration from 0x3B (4096 to a g at the range the program picks), temperature
// from 0x41 and turning from 0x43
enum { DAY_CLOCK_DEVICE = 0xA2, MOTION_DEVICE = 0xD0, MOTION_ACCEL = 0x3B, MOTION_TURN = 0x43, MOTION_POWER = 0x6B, MOTION_WHO = 0x75 };

static void motionReset(struct Gpl* m) {
	static const uint8_t date[7] = { 0x80, 0, 0, 1, 6, 1, 0 };   // just powered: a time not to be trusted
	i2cMemReset(&m->s.dayClock, 256);
	memset(m->s.dayClock.data, 0, sizeof m->s.dayClock.data);
	memcpy(&m->s.dayClock.data[2], date, sizeof date);
	i2cMemReset(&m->s.motion, 256);
	memset(m->s.motion.data, 0, sizeof m->s.motion.data);
	m->s.motion.data[MOTION_POWER] = 0x40;
	m->s.motion.data[MOTION_WHO] = 0x68;
	m->s.dayFrames = 0;
}

static void motionStep(struct Gpl* m) {
	bool const scl = eepromLine(&m->s, m->ports->camera[1] - 1u), sda = eepromLine(&m->s, m->ports->camera[0] - 1u);
	i2cChipLines(&m->s.dayClock, DAY_CLOCK_DEVICE, scl, sda);
	i2cChipLines(&m->s.motion, MOTION_DEVICE, scl, sda);
	m->s.motion.data[MOTION_WHO] = 0x68;
}

// Once a frame: the clock's second, and how the unit is held. The sensor sits on its side: its X axis points up the
// unit, Y to the right and Z out of the back. The stick leans the unit up to 45 degrees, and left and right also turn
// it about its upright axis, for the program that looks around a scene
static void motionFrame(struct Gpl* m) {
	if (++m->s.dayFrames >= 60) {
		m->s.dayFrames = 0;
		pcf8563Second(m->s.dayClock.data);
	}
	if (m->buttons & (PLUG_A | PLUG_B)) {   // a touch, or the stick picking a spot for one: held still
		m->s.motion.data[MOTION_TURN] = m->s.motion.data[MOTION_TURN + 1] = 0;
		return;
	}
	int const x = -m->aim[0] * 2896 / 32768, z = -m->aim[1] * 2896 / 32768;
	int const lean = (x * x + z * z) / 8192;
	int const g[3] = { 4096 - lean, x, z }, turn = -m->aim[0] / 4;
	for (unsigned i = 0; i < 3; i++) {
		m->s.motion.data[MOTION_ACCEL + 2 * i] = (uint8_t) (g[i] >> 8);
		m->s.motion.data[MOTION_ACCEL + 2 * i + 1] = (uint8_t) g[i];
	}
	m->s.motion.data[MOTION_TURN] = (uint8_t) (turn >> 8);
	m->s.motion.data[MOTION_TURN + 1] = (uint8_t) turn;
}

static void cameraStep(struct Gpl* m) {
	struct I2cMem* const c = &m->s.camera;
	i2cChipLines(c, CAMERA_DEVICE, eepromLine(&m->s, m->ports->camera[1] - 1u), eepromLine(&m->s, m->ports->camera[0] - 1u));
	if (c->data[CAMERA_COM7] & 0x80) {
		cameraReset(c);
	}
	if (m->motionUnit) {
		motionStep(m);
	}
}

// A remote's receiver on two lines of port A, which also has the console's clock and answers a check: the
// device bytes are the buttons' (two bytes), the clock's (year from 2000, month, day, hour, minute, second) and
// two pairs of three bytes, of which the first is given back changed as the program itself changes it
enum { UNIT_BUTTONS = 0xF2, UNIT_CLOCK = 0x58, UNIT_CHECK = 0x62, UNIT_DECOY = 0x64 };

static void unitReset(struct Gpl* m) {
	static const uint8_t devices[] = { UNIT_BUTTONS, UNIT_CLOCK, UNIT_CHECK, UNIT_DECOY };
	static const uint8_t date[6] = { 8, 1, 1, 0, 0, 0 };
	struct I2cMem* const u = &m->s.unit;
	i2cMemReset(u, I2CMEM_MAX);
	for (unsigned i = 0; i < sizeof devices; i++) {
		u->data[i2cUnitPage(devices[i]) + 15] = 1;
	}
	memcpy(&u->data[i2cUnitPage(UNIT_CLOCK)], date, sizeof date);
	m->s.unitSet = m->s.clock;
}

static uint8_t unitMix(uint8_t v) {
	for (unsigned n = (v & 15) + 1; n > 0; n--) {
		v = (uint8_t) ((v + 1) ^ 5);
		v ^= v >> 7;
		v = (uint8_t) (v & 3 ? 0xAA - v : v + 0xBB);
	}
	return (uint8_t) (v + 1);
}

// The time since the clock was set, on top of what it was set to
static void unitDate(const uint8_t* set, uint64_t seconds, uint8_t* now) {
	static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	uint64_t const total = seconds + set[5] + set[4] * 60u + set[3] * 3600u;
	unsigned year = set[0], month = set[1] % 12 ? set[1] % 12 : 12, day = set[2] ? set[2] : 1;
	for (uint64_t left = total / 86400; left > 0; left--) {
		if (++day > days[month - 1] + (month == 2 && year % 4 == 0 ? 1u : 0u)) {
			day = 1;
			if (++month > 12) {
				month = 1;
				year++;
			}
		}
	}
	now[0] = (uint8_t) year;
	now[1] = (uint8_t) month;
	now[2] = (uint8_t) day;
	now[3] = (uint8_t) (total / 3600 % 24);
	now[4] = (uint8_t) (total / 60 % 60);
	now[5] = (uint8_t) (total % 60);
}

static void unitStep(struct Gpl* m) {
	struct I2cMem* const u = &m->s.unit;
	uint16_t const at = u->address;
	bool const answering = !u->out;
	i2cUnitLines(u, eepromLine(&m->s, m->ports->unit[1] - 1u), eepromLine(&m->s, m->ports->unit[0] - 1u));
	if (u->address == at && answering == !u->out) {
		return;
	}
	uint8_t* const clock = &u->data[i2cUnitPage(UNIT_CLOCK)];
	uint8_t* const check = &u->data[i2cUnitPage(UNIT_CHECK)];
	if (u->address == i2cUnitPage(UNIT_CLOCK) + 6 && at == u->address - 1) {
		m->s.unitSet = m->s.clock;
	} else if (u->address == i2cUnitPage(UNIT_CLOCK) + 8 && at != u->address) {
		unitDate(clock, (m->s.clock - m->s.unitSet) / CLOCK, clock + 8);
	} else if (u->address == i2cUnitPage(UNIT_CHECK) + 3 && at != u->address) {
		check[8] = unitMix(check[0]);
		check[9] = (uint8_t) (check[1] - unitMix((uint8_t) (check[8] + 1)));
		check[10] = (uint8_t) (check[9] + unitMix((uint8_t) (check[2] - 1)) * 2);
	} else if (u->address == i2cUnitPage(UNIT_BUTTONS) + 8 && at != u->address) {
		uint8_t held = 0;
		for (unsigned i = 0; i < 12; i++) {
			if (m->ports->port[i] == PLUG_PORT_UNIT && (m->buttons >> i & 1)) {
				held |= (uint8_t) m->ports->mask[i];
			}
		}
		u->data[u->address] = held;
	}
}

// A light gun on the serial port. It sends a packet a frame, of a kind, its bytes and the complement of their sum: a
// greeting now and then, and otherwise its buttons. Where it points isn't in them: the program flashes the screen as
// the trigger is pulled and reads where the beam was when the gun saw it, from the picture unit's light pen registers.
enum { WIRED_GREETING = 0x1F, WIRED_BUTTONS = 0x20 };

static uint8_t wiredGunByte(const struct Gpl* m, unsigned at) {
	static uint8_t const bits[3] = { 0x40, 0x20, 0x10 }; // the trigger on A, the shield on B and the clip out on X
	uint8_t packet[4] = { WIRED_GREETING, 0x55, 0xAA, 0 };
	unsigned const n = m->s.serialSent - 1u;
	if (n == 2) {
		packet[0] = WIRED_BUTTONS;
		packet[1] = 0;
		for (unsigned i = 0; i < 3; i++) {
			if (m->buttons & (PLUG_A << i)) {
				packet[1] |= bits[i];
			}
		}
	}
	unsigned sum = 0;
	for (unsigned i = 0; i < n; i++) {
		sum += packet[i];
	}
	packet[n] = (uint8_t) ~sum;
	return packet[at];
}

// The wireless chip: pin A8 low selects it, A9 is its clock, A10 its data in and A11 its data out. The first byte
// is a register's address, with the top bit set to read; the bytes after it go to or come from that register,
// which for RADIO_PACKET is the packet that came in.
enum { RADIO_SELECT = 8, RADIO_CLOCK, RADIO_IN, RADIO_OUT, RADIO_PACKET = 0x7F };

// The gun's end of it. It says hello until the console answers, confirms that, and then answers each poll: every
// packet starts with its kind, the console's with the top bit set as well, and ends with the sum of its bytes.
// The gun's camera sees a frame around the screen, so the screen is 640 by 480 of its 1024 by 768 steps, upside
// down, and all ones is off the screen. The buttons are low when pressed.
enum { GUN_HELLO = 0x0F, GUN_POLLED = 0x11, GUN_ID = 0x01, GUN_AWAY = 0x10 };

static uint8_t gunByte(const struct Gpl* m, unsigned at) {
	uint8_t packet[5] = { m->s.radioAsked, 0, 0, GUN_ID, 0 };
	if (m->s.radioAsked == GUN_POLLED) {
		unsigned held = 0;
		for (unsigned i = 0; i < 12; i++) {
			if (m->ports->port[i] == PLUG_PORT_UNIT && (m->buttons >> i & 1)) {
				held |= m->ports->mask[i];
			}
		}
		unsigned x = 0x0C0 + ((unsigned) (m->aim[0] + 32768) * 640 >> 16);
		unsigned y = 0x270 - ((unsigned) (m->aim[1] + 32768) * 480 >> 16);
		if (held & GUN_AWAY) {
			x = y = 0x3FF;
		}
		packet[1] = (uint8_t) ((~held & 15) | x >> 8 << 4 | y >> 8 << 6);
		packet[2] = (uint8_t) y;
		packet[3] = (uint8_t) x;
	}
	packet[4] = (uint8_t) (packet[0] + packet[1] + packet[2] + packet[3]);
	return at < sizeof packet ? packet[at] : 0;
}

static void radioStep(struct Gpl* m) {
	struct GplState* const s = &m->s;
	bool const clock = eepromLine(s, RADIO_CLOCK), was = s->radioClock;
	s->radioClock = clock;
	if (eepromLine(s, RADIO_SELECT)) {
		s->radioBits = s->radioCount = 0;
		s->radioOut = true;
	} else if (clock && !was) {
		s->radioByte = (uint8_t) (s->radioByte << 1 | eepromLine(s, RADIO_IN));
		s->radioBits++;
		if (s->radioBits == 8) {
			s->radioAt = s->radioByte;
		} else if (s->radioBits == 16) {
			if (s->radioAt == RADIO_PACKET && s->radioCount == 0) {
				s->radioAsked = s->radioByte & 0x7F;
			} else if (s->radioAt < RADIO_PACKET) {
				s->radio[s->radioAt] = s->radioByte;
			}
			s->radioCount++;
		}
	} else if (!clock && was && s->radioBits >= 8 && (s->radioAt & 0x80)) {
		if (s->radioBits == 16) {
			s->radioBits = 8;
		}
		uint8_t const v = s->radioAt == (0x80 | RADIO_PACKET) ? gunByte(m, s->radioCount) : s->radio[s->radioAt & 0x7F];
		s->radioOut = v >> (15 - s->radioBits) & 1;
	} else if (!clock && was && s->radioBits == 16) {
		s->radioBits = 8;
	}
}

// The reply chip on the wireless board: a clock on A3, what the clock means on A4 and A5, and data both ways on A7.
// Both high open a byte in, then one of them says how it is answered, a clock with both low works it out, and both
// high again open the byte out. The two answers are the byte turned by a constant and the next state of a shift
// register.
enum { REPLY_CLOCK = 3, REPLY_NEXT = 4, REPLY_TURN = 5, REPLY_DATA = 7 };
enum { REPLY_IDLE, REPLY_IN, REPLY_WORK, REPLY_OUT };

static void replyStep(struct GplState* s) {
	bool const clock = eepromLine(s, REPLY_CLOCK), fell = s->replyClock && !clock;
	bool const next = eepromLine(s, REPLY_NEXT), turn = eepromLine(s, REPLY_TURN);
	uint8_t const v = s->replyByte;
	s->replyClock = clock;
	if (!fell) {
		return;
	}
	if (next && turn) {
		s->replyPhase = s->replyPhase == REPLY_WORK ? REPLY_OUT : REPLY_IN;
		s->replyBits = 0;
	} else if (turn) {
		s->replyByte = v ^ 0x5A;
		s->replyPhase = REPLY_WORK;
	} else if (next) {
		s->replyByte = v == 0xFF ? 0xFE : (uint8_t) (v << 1 | (~(v >> 1 ^ v >> 2 ^ v >> 3 ^ v >> 7) & 1));
		s->replyPhase = REPLY_WORK;
	} else if (s->replyPhase == REPLY_IN && s->replyBits < 8) {
		s->replyByte = (uint8_t) (v << 1 | eepromLine(s, REPLY_DATA));
		s->replyBits++;
	} else if (s->replyPhase == REPLY_OUT) {
		s->replyByte = (uint8_t) (v << 1);
	}
}

// A remote's receiver, on pin B8, which the program samples 32768 / 6 times a second. The line rests high. A code is
// low for 3 samples, then 16 bits, the top one first, each high for 3 samples for a 1 or 7 for a 0 and low for 3,
// or 12 after the last. Bit 14 is the even bits' parity below it, and bit 15 the odd ones'.
enum { CODE_LINE = 8, CODE_ONE = 3, CODE_ZERO = 7, CODE_LOW = 3, CODE_END = 12, CODE_AGAIN = 15 };

static bool codeLine(const struct GplState* s) {
	uint64_t at = s->codeAt ? (s->clock - s->codeAt) * 32768 / 6 / CLOCK : UINT64_MAX;
	if (at < CODE_LOW) {
		return false;
	}
	at -= CODE_LOW;
	for (unsigned bit = 16; bit--;) {
		unsigned const high = s->code >> bit & 1 ? CODE_ONE : CODE_ZERO, low = bit ? CODE_LOW : CODE_END;
		if (at < high + low) {
			return at < high;
		}
		at -= high + low;
	}
	return true;
}

// Each frame: a code when what's held changes, and again now and then while anything is
static void codeFrame(struct Gpl* m) {
	struct GplState* const s = &m->s;
	unsigned code = 0;
	for (unsigned i = 0; i < 12; i++) {
		if (m->ports->port[i] == PLUG_PORT_UNIT && (m->buttons >> i & 1)) {
			code |= m->ports->mask[i];
		}
	}
	for (unsigned bit = 0; bit < 14; bit++) {
		code ^= (code >> bit & 1) << (14 + bit % 2);
	}
	s->codeFrames += s->codeFrames < 0xFF;
	if (s->codeFrames >= (code == s->code ? CODE_AGAIN : 4) && (code != s->code || code)) {
		s->code = (uint16_t) code;
		s->codeAt = s->clock;
		s->codeFrames = 0;
	}
}

// The guard chips, which answer the program letting their pins fall with changes on a line that rests low. The
// program counts them in ticks of its 1024 Hz clock:
// 1: it holds both pins high for two seconds, then wants ten changes in 101 to 179 ticks.
// 2: three tries, each wanting three to eight changes from 20 ticks later to 720, or it stops.
// 3: as 1, but the count starts 250 ticks later, and the tenth is due 1100 to 2899 ticks after that.
static struct { uint8_t port, line, edges; uint16_t pins, ticks; } const guards[] = {
	{ 0, 3, 10, 0x0006, 14 }, { 2, 9, 6, 0x1000, 60 }, { 2, 12, 10, 0x0202, 260 },
};

static void guardStep(struct Gpl* m) {
	struct GplState* const s = &m->s;
	unsigned const pins = guards[m->ports->guard - 1].pins, port = guards[m->ports->guard - 1].port;
	bool const high = ((portOut(s, port) | ~s->sys[SYS_IOA + port * 8 + 2]) & pins) == pins;
	if (s->guardHigh && !high) {
		s->guardAt = s->clock;
	}
	s->guardHigh = high;
}

static bool guardLine(const struct Gpl* m) {
	unsigned const which = m->ports->guard - 1;
	uint64_t const edges = m->s.guardAt ? (m->s.clock - m->s.guardAt) * 1024 / ((uint64_t) CLOCK * guards[which].ticks) : 0;
	return edges <= guards[which].edges && (edges & 1);
}

// The reel's quarter steps in a frame, and about how many clocks they're spread over
enum { REEL_STEPS = 4, REEL_FRAME = CLOCK / 60 };

// Which way the reel is being turned: R winds the line in and L lets it out
static int reelTurn(const struct Gpl* m) {
	return (m->buttons & PLUG_R ? 1 : 0) - (m->buttons & PLUG_L ? 1 : 0);
}

// The reel's two contacts on port E's pins 6 and 7, a quarter step apart and low when closed
static uint16_t reelPins(const struct Gpl* m) {
	static uint16_t const closed[4] = { 0, 0x80, 0xC0, 0x40 };
	unsigned const at = (unsigned) ((m->s.clock - m->s.frameStart) * REEL_STEPS / REEL_FRAME);
	return closed[(unsigned) (m->s.reel + reelTurn(m) * (int) (at < REEL_STEPS ? at : REEL_STEPS - 1)) & 3];
}

static uint16_t portRead(struct Gpl* m, unsigned port, unsigned r) {
	struct GplState* const s = &m->s;
	unsigned const base = SYS_IOA + port * 8;
	if (r == 0) {
		// Data: what the pins carry, the outputs driving theirs
		uint16_t const dir = s->sys[base + 2];
		// Port E's bits 15-14 are the boot pins the boot ROM reads: both low on a NAND board, for the flash
		uint16_t pins = port < 3 ? m->pins[port] : port == 4 && m->bootRom ? 0x3FFF : 0xFFFF;
		// Buttons with a wire each on ports D and E (3 is a unit's own "port" where there's one)
		for (unsigned i = 0; i < 12 && port > 2; i++) {
			if (m->ports->port[i] == port && !m->ports->row[i] && (m->buttons >> i & 1) && !m->ports->unit[0] && !m->ports->radio &&
			    (!m->ports->remote || motionSensor(m))) {
				pins ^= m->ports->mask[i];
			}
		}
		pins &= (uint16_t) ~matrixLow(m, port);
		if (m->wiredGun && port == 0) { // its other three keys, high when pressed
			pins = (uint16_t) ((pins & ~7) | (m->buttons & PLUG_LEFT ? 1 : 0) | (m->buttons & PLUG_RIGHT ? 2 : 0) | (m->buttons & PLUG_START ? 4 : 0));
		}
		if (m->motionUnit && port == 4 && !(m->buttons & PLUG_A)) {
			pins &= (uint16_t) ~2;
		}
		if (m->handheld > 1) {   // the later ones: three rows are on port A, the power key on port B, and pin 8 of port E, up when touched
			if (port == 0) {
				pins |= (uint16_t) ((handheldRows(m) & 0xE0) << 6);
			} else if (port == 1) {
				pins |= (uint16_t) ((handheldRows(m) & 0xFC00) | (m->buttons & PLUG_SELECT ? 0 : 0x100));
			} else if (port == 4 && !((m->buttons & PLUG_A) && (portOut(s, 4) & 0x400))) {
				pins &= (uint16_t) ~0x100;
			}
		} else if (m->handheld && port == 1) {
			pins |= handheldRows(m);
		} else if (m->handheld && port == 4 && (m->buttons & PLUG_A)) {
			pins &= (uint16_t) ~0x600;
		}
		if (port == 1 && m->ports->dial) {
			static uint16_t const contact[4] = { 0, 1 << 12, 1 << 10, 1 << 11 };
			pins = (uint16_t) ((pins & ~0x1C00) | contact[s->reel >> 1 & 3]);
		}
		if (port == 4 && m->ports->tilt) {
			pins &= (uint16_t) ~reelPins(m);
		}
		if (port == 1 && m->ports->tilt && (s->tiltCmd & 0x80) && s->tiltCount >= 8 && !(s->tiltOut & 0x80)) {
			pins &= (uint16_t) ~TILT_OUT;
		}
		if (m->board->eeprom && port == m->board->eepromPort) {
			pins = (uint16_t) ((pins & ~(1u << m->board->eepromSda)) | (unsigned) s->eeprom.out << m->board->eepromSda);
		}
		if (m->ports->guard && port == guards[m->ports->guard - 1].port) {
			unsigned const pin = guards[m->ports->guard - 1].line;
			pins = (uint16_t) ((pins & ~(1u << pin)) | (unsigned) guardLine(m) << pin);
		}
		if (m->ports->unit[0] && port == 0 && !s->unit.out) {
			pins &= (uint16_t) ~(1u << (m->ports->unit[0] - 1));
		}
		if (m->ports->remote == 3 && port == 1) {
			pins = (uint16_t) ((pins & ~(1u << CODE_LINE)) | (unsigned) codeLine(s) << CODE_LINE);
		}
		if (m->ports->remote == 2 && port == 1) {
			pins = (uint16_t) ((pins & ~(1u << WAVE_LINE)) | (unsigned) s->waveLine << WAVE_LINE);
		}
		if (m->ports->radio && port == 0) {
			pins = (uint16_t) ((pins & ~(1u << RADIO_OUT)) | (unsigned) s->radioOut << RADIO_OUT);
			if (s->replyPhase == REPLY_OUT) {
				pins = (uint16_t) ((pins & ~(1u << REPLY_DATA)) | (unsigned) (s->replyByte >> 7) << REPLY_DATA);
			}
		}
		unsigned const camera = m->ports->camera[0];
		if (camera && port == (camera - 1) / 16) {
			pins = (uint16_t) ((pins & ~(1u << ((camera - 1) & 15))) | (unsigned) (s->camera.out && (!m->motionUnit || (s->dayClock.out && s->motion.out))) << ((camera - 1) & 15));
		}
		return (uint16_t) (portOut(s, port) | (pins & ~dir));
	}
	return s->sys[base + r];
}

// The CPU's clock from P_Clock_Ctrl (guide page 15): 12 MHz until FAST is set, then P_PLLN times 3 MHz
// (page 17), divided by 2 to the CLKDIV; 32768 Hz with C32K. Kept as how many machine cycles each of the
// CPU's takes.
static void scaleSet(struct GplState* s) {
	uint16_t const ctrl = s->sys[SYS_CLOCK];
	uint32_t hz = 12000000;
	if (ctrl & 0x4000) {
		hz = 32768;
	} else if (ctrl & 0x8000) {
		unsigned const mhz = (s->sys[SYS_PLLN] & 0x7F) * 3u;
		hz = (mhz < 12 ? 12 : mhz > 96 ? 96 : mhz) * 1000000u;
	}
	hz >>= ctrl & 7;
	s->cycleScale = (uint16_t) ((CLOCK + hz / 2) / hz);
}

static void clockSet(struct GplState* s) {
	scaleSet(s);
	timersSet(s);
}

// --- The NAND flash, as such chips work: small pages of 512 bytes and 16 spare, read straight after the
// address and on into the next page, or large ones of 2048 and 64, read after a 0x30 ---

static uint32_t nandPage(const struct Gpl* m) {
	return (m->board->flags & PLUG_BOARD_NAND_128) ? 2176 : (m->board->flags & PLUG_BOARD_NAND_2048) ? 2112 : 528;
}

// Where the address cycles sent point: the column, then the page
static void nandSeek(struct Gpl* m) {
	struct GplState* const s = &m->s;
	uint8_t const* const a = s->nandAddr;
	uint32_t column, page;
	if (m->board->flags & PLUG_BOARD_NAND_2048) {
		column = (a[0] | (uint32_t) a[1] << 8) & 0xFFF;
		page = a[2] | (uint32_t) a[3] << 8 | (uint32_t) a[4] << 16;
	} else {
		column = a[0] + (s->nandCmd == 0x01 ? 256u : s->nandCmd == 0x50 ? 512u : 0u);
		page = a[1] | (uint32_t) a[2] << 8 | (uint32_t) a[3] << 16;
	}
	s->nandAt = page * nandPage(m) + column;
}

static void nandProgram(struct Gpl* m, uint32_t page);
static void nandErase(struct Gpl* m, uint32_t block);

static void nandCommand(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	switch (v) {
	case 0x30: // a large page's read, after its address
	case 0xE0: // a new column in the page being read
		s->nandOut = 1;
		return;
	case 0x05:
		s->nandAddrN = 0;
		return;
	case 0x70:
		s->nandOut = 3;
		return;
	case 0x90:
		s->nandOut = 2;
		s->nandAt = 0;
		break;
	case 0xFF:
		s->nandOut = 0;
		break;
	case 0x10: // the page sent is written
		if (m->nandPool && (s->nandCmd == 0x80 || s->nandCmd == 0x85)) {
			nandProgram(m, s->nandAddr[2] | (uint32_t) s->nandAddr[3] << 8 | (uint32_t) s->nandAddr[4] << 16);
		}
		s->nandOut = 0;
		break;
	case 0xD0:
		if (m->nandPool && s->nandCmd == 0x60) {
			nandErase(m, (s->nandAddr[0] | (uint32_t) s->nandAddr[1] << 8 | (uint32_t) s->nandAddr[2] << 16) / 64);
		}
		s->nandOut = 0;
		break;
	case 0x80:
		memset(m->s.nandBuffer, 0xFF, sizeof m->s.nandBuffer);
		s->nandOut = 0;
		break;
	default:
		// Reads start at once on small pages; programs and erases are taken but change nothing without the pool
		s->nandOut = (v == 0x00 || v == 0x01 || v == 0x50) && !(m->board->flags & PLUG_BOARD_NAND_2048);
		break;
	}
	s->nandCmd = v;
	s->nandAddrN = 0;
	memset(s->nandAddr, 0, sizeof s->nandAddr);
}

static void nandAddress(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	if (s->nandCmd == 0x05) {
		// A new column: its two cycles over the old column's
		if (s->nandAddrN < 2) {
			s->nandAddr[s->nandAddrN++] = v;
			uint32_t const page = s->nandAt / nandPage(m);
			s->nandAt = page * nandPage(m) + ((s->nandAddr[0] | (uint32_t) s->nandAddr[1] << 8) & 0xFFF);
		}
		return;
	}
	if (s->nandAddrN < 5) {
		s->nandAddr[s->nandAddrN++] = v;
	}
	if (s->nandCmd != 0x90) {
		nandSeek(m);
	}
}

// The ID of a part of the board's size and pages: Toshiba's maker code and device codes for small pages
// (one dump's name keeps the ID it read, 98 76, and the games know Toshiba's codes), Samsung's 1 Gbit part
// and Hynix's 4 Gbit one for large pages, as MAME names the boards' parts. Loaders take Toshiba's for a ROM,
// without spare copies: a flash with the loader's copy in its second block is Samsung's.
static uint8_t nandId(const struct Gpl* m, uint32_t i) {
	uint32_t const mbytes = (m->nandSize / nandPage(m)) >> (m->board->flags & PLUG_BOARD_NAND_2048 ? 9 : 11);
	static const uint8_t samsung[] = {0xEC, 0xF1, 0x80, 0x15}, hynix[] = {0xAD, 0xDC, 0x80, 0x95};
	if (m->board->flags & PLUG_BOARD_NAND_2048) {
		return i < 4 ? (mbytes >= 512 ? hynix : samsung)[i] : 0;
	}
	bool const copies = m->nandSize >= 33 * nandPage(m) && !memcmp(m->nand, m->nand + 32 * nandPage(m), 512);
	return i == 0 ? (copies ? 0xEC : 0x98) : i == 1 ? (mbytes >= 128 ? 0x79 : 0x76) : 0;
}

static bool nandDead(const struct Gpl* m, uint32_t block) {
	return !m->nandPool || block >= GPL_NAND_BLOCKS || (block + 1) * 64 * nandPage(m) > m->nandSize;
}

// The dumps hold the bits that had flipped in the flash, which the programs put right from the check bytes in the
// spare part. Ours tell them that no page has any wrong, so it's done here
static void nandEccFind(struct Gpl* m) {
	uint32_t const size = nandPage(m), rows = m->nandSize / size;
	m->eccRow = ~0u;
	struct NandEcc* const e = rows >= 256 && size >= 2112 ? malloc(sizeof *e) : NULL;
	if (!e) {
		return;
	}
	nandEccInit(e, NAND_ECC_8);
	unsigned clean = 0, tried = 0;
	for (uint32_t i = 0; i < 256; i++) {
		uint8_t const* const page = m->nand + (size_t) (rows / 256 * i) * size;
		if (page[0] == 0xFF && !memcmp(page, page + 1, 511)) {
			continue;
		}
		tried++;
		clean += nandEccClean(e, page);
	}
	if (clean * 2 > tried) {
		m->ecc = e;
	} else {
		free(e);
	}
}

static uint8_t nandDumpByte(struct Gpl* m, uint32_t at) {
	uint32_t const size = nandPage(m), row = at / size;
	if (at >= m->nandSize) {
		return 0xFF;
	}
	if (!m->ecc || (size_t) (row + 1) * size > m->nandSize) {
		return m->nand[at];
	}
	if (m->eccRow != row) {
		memcpy(m->eccPage, m->nand + (size_t) row * size, size);
		nandEccCorrect(m->ecc, m->eccPage);
		m->eccRow = row;
	}
	return m->eccPage[at % size];
}

// A byte of it, from the pool if its block was rewritten
static uint8_t nandByteAt(struct Gpl* m, uint32_t at) {
	uint32_t const bytes = 64 * nandPage(m), block = at / bytes;
	uint8_t const slot = nandDead(m, block) ? 0 : m->s.nandSlot[block];
	return slot == 0xFF ? 0xFF : slot ? m->nandPool[(slot - 1u) * bytes + at % bytes] : nandDumpByte(m, at);
}

// The pool as the unit's save: after the blocks, a mark and each block's place, so that the frontend's file has all of it
static char const nandMark[16] = "arqPLUG flash 1";

static void nandKeep(struct Gpl* m) {
	if (m->nandPool) {
		memcpy(m->nandPool + m->nandPoolSize, nandMark, sizeof nandMark);
		memcpy(m->nandPool + m->nandPoolSize + sizeof nandMark, m->s.nandSlot, GPL_NAND_BLOCKS);
	}
}

static void nandRecall(struct Gpl* m) {
	m->nandRecalled = true;
	if (!m->nandPool || memcmp(m->nandPool + m->nandPoolSize, nandMark, sizeof nandMark)) {
		return;
	}
	memcpy(m->s.nandSlot, m->nandPool + m->nandPoolSize + sizeof nandMark, GPL_NAND_BLOCKS);
	memset(m->s.nandUsed, 0, sizeof m->s.nandUsed);
	for (unsigned i = 0; i < GPL_NAND_BLOCKS; i++) {
		uint8_t const slot = m->s.nandSlot[i];
		if (slot && slot != 0xFF) {
			if (slot > GPL_NAND_POOL || m->s.nandUsed[slot - 1]) {
				m->s.nandSlot[i] = 0xFF;
			} else {
				m->s.nandUsed[slot - 1] = true;
			}
		}
	}
}

static void nandErase(struct Gpl* m, uint32_t block) {
	if (nandDead(m, block)) {
		return;
	}
	uint8_t const slot = m->s.nandSlot[block];
	if (slot && slot != 0xFF) {
		m->s.nandUsed[slot - 1] = false;
	}
	m->s.nandSlot[block] = 0xFF;
	nandKeep(m);
}

static void nandProgram(struct Gpl* m, uint32_t page) {
	uint32_t const size = nandPage(m), bytes = 64 * size, block = page / 64;
	if (nandDead(m, block)) {
		return;
	}
	uint8_t slot = m->s.nandSlot[block];
	if (!slot || slot == 0xFF) {
		unsigned to = 0;
		while (to < GPL_NAND_POOL && m->s.nandUsed[to]) {
			to++;
		}
		if (to == GPL_NAND_POOL) {
			return;   // no room: lost
		}
		if (slot) {
			memset(m->nandPool + to * bytes, 0xFF, bytes);
		} else {
			memcpy(m->nandPool + to * bytes, m->nand + (size_t) block * bytes, bytes);
			for (unsigned i = 0; m->ecc && i < 64; i++) {
				nandEccCorrect(m->ecc, m->nandPool + to * bytes + i * size);
			}
		}
		m->s.nandUsed[to] = true;
		slot = m->s.nandSlot[block] = (uint8_t) (to + 1);
		nandKeep(m);
	}
	uint8_t* const p = m->nandPool + (slot - 1u) * bytes + page % 64 * size;
	for (uint32_t i = 0; i < size; i++) {
		p[i] &= m->s.nandBuffer[i];
	}
}

// A byte of a page to be written
static void nandWrite(struct Gpl* m, uint8_t v) {
	struct GplState* const s = &m->s;
	if (m->nandPool && (s->nandCmd == 0x80 || s->nandCmd == 0x85)) {
		if (!s->nandOut) {
			nandSeek(m);
			s->nandOut = 4;   // (only that the address is in)
		}
		uint32_t const column = s->nandAt++ % nandPage(m);
		m->s.nandBuffer[column] = v;
	}
}

static uint8_t nandRead(struct Gpl* m) {
	struct GplState* const s = &m->s;
	switch (s->nandOut) {
	case 1:
		return m->nandPool ? nandByteAt(m, s->nandAt++) : nandDumpByte(m, s->nandAt++);
	case 2:
		return nandId(m, s->nandAt++);
	case 3:
		return 0xE0; // ready, not write-protected, the last program or erase passed
	}
	return 0xFF;
}

static int dacChannel(const struct GplState* s, unsigned ch);

// The colour converter at 0x79F0: a dot's Y, Cb and Cr go in, each 0 to 255, and R, G and B come out at 0x79F4. A
// program unpacking JPEG pictures was the source, and the numbers are JPEG's own
enum { SYS_YUV = 0x1F0 };

static uint16_t colourPart(const struct GplState* s, unsigned part) {
	int const y = s->sys[SYS_YUV] & 0xFF, cb = (s->sys[SYS_YUV + 1] & 0xFF) - 128, cr = (s->sys[SYS_YUV + 2] & 0xFF) - 128;
	int const v = y + (part == 0 ? 359 * cr : part == 1 ? -88 * cb - 183 * cr : 454 * cb) / 256;
	return (uint16_t) (v < 0 ? 0 : v > 255 ? 255 : v);
}

static uint16_t sysRead(struct Gpl* m, unsigned r) {
	struct GplState* const s = &m->s;
	if (r >= SYS_YUV + 4 && r < SYS_YUV + 7) {
		return colourPart(s, r - SYS_YUV - 4);
	}
	if (r >= SYS_IOA && r < SYS_IOA + 0x28 && (r & 7) < 5) {
		return portRead(m, (r - SYS_IOA) >> 3, r & 7);
	}
	if (r >= SYS_TIMER_A && r < SYS_TIMER_A + 32 && (r & 7) == 4) {
		return timerCount(s, (r - SYS_TIMER_A) / 8);
	}
	if (r == SYS_CHA + 2 || r == SYS_CHB + 2) {
		unsigned const n = s->dac[r == SYS_CHB + 2].count;
		return (uint16_t) (s->sys[r] | n | (n == 15 ? 0x8000 : 0) | (n ? 0 : 0x4000));
	}
	if (r >= SYS_DMA && r < SYS_DMA + 0x20 && !(r & 7)) {
		unsigned const ch = (r - SYS_DMA) >> 3;
		bool const busy = dacChannel(s, ch) >= 0 && (s->sys[r + 3] | (s->sys[r + 6] & 0x3FF));
		return (uint16_t) (s->sys[r] | (busy ? 2 : 0) | (s->dmaQueued >> ch & 1) << 3);
	}
	if (r == SYS_MADC_DATA) {
		if (m->handheld && (s->sys[SYS_MADC_CTRL] & 7) < 4) {
			return handheldTouch(m, s->sys[SYS_MADC_CTRL] & 7);
		}
		if (m->motionUnit && ((s->sys[SYS_MADC_CTRL] & 7) == 2 || (s->sys[SYS_MADC_CTRL] & 7) == 3)) {
			return uprightTouch(m, s->sys[SYS_MADC_CTRL] & 7);
		}
		// Nothing is wired to the converter: every channel reads full scale, as a full battery would
		return 0xFFF0;
	}
	switch (r) {
	case SYS_DAC_PGA:
		// Bit 8 is waited on to go 1 and then 0 after the DAC's control is written; nothing says what it
		// follows, so it turns over at each read (MAME's lead)
		s->sys[SYS_DAC_PGA] ^= 0x100;
		return s->sys[SYS_DAC_PGA];
	case SYS_CACHE:
		// Bit 1 starts the cache's clearing and reads 1 until it's done, which here is at once
		return s->sys[SYS_CACHE] & (uint16_t) ~2;
	case SYS_STATE:
		// The power state: slow (1), fast (2) or 32768 Hz (3); a clock change takes no time here
		return (s->sys[SYS_CLOCK] & 0x4000) ? 3 : (s->sys[SYS_CLOCK] & 0x8000) ? 2 : 1;
	case SYS_RTC_BUSY:
		// The clock's registers take writes at once here
		return 0;
	case SYS_SPI_RX_STS:
		return (uint16_t) ((s->sys[r] & 0xC1F0) | (s->spiRxCount == 8 ? 0x200 : 0) | (s->spiRxCount & 7));
	case SYS_SPI_RX: {
		if (!s->spiRxCount) {
			return 0;
		}
		uint8_t const v = spiTake(s);
		return v;
	}
	case SYS_SPI_MISC:
		// Never busy, the transmit FIFO empty
		return (uint16_t) ((s->sys[r] & 0x300) | (s->spiRxCount == 8 ? 8 : 0) | (s->spiRxCount ? 4 : 0) | 3);
	case SYS_FUSE:
		// Read first by the boot ROM, which boots the flash only with bits 9-8 set and otherwise goes to a
		// path that never boots
		return 0x0300;
	case SYS_NF_CTRL:
		// NFBF: the flash is never busy here, and never ready where the board starts from SPI flash and has none
		return (m->board->flags & PLUG_BOARD_SPI) && !m->nand ? s->sys[r] & 0x7FFF : s->sys[r] | 0x8000;
	case SYS_NF_DATA:
		return nandRead(m);
	case SYS_ECC_ERR0:
	case SYS_ECC_ERR1:
		// No errors: the flash's bytes come as they were dumped
		return 0;
	case SYS_UART_DATA:
		m->linesKnown = false;
		return s->serialAt < s->serialSent ? wiredGunByte(m, s->serialAt++) : 0;
	case SYS_UART_STS: return s->serialAt < s->serialSent ? 0x2080 : 0x90; // sending is done at once; bit 13: bytes wait in the buffer, bit 4: it's empty
	case SYS_INT1:
		// P_INT_Status1 (guide page 52): of its sources only the serial port's (bit 11), the DMA's (bit 2) and external input A
		// (bit 0) are here
		return (uint16_t) ((serialLine(s) ? 0x800 : 0) | ((s->sys[SYS_DMA_INT] & 0xF) ? 4 : 0) | (s->sys[r] & 1));
	case SYS_INT2: {
		// P_INT_Status2: timers A-D's flags, TMAIF to TMDIF in bits 12-15, the time bases', TMBAIF to TMBCIF
		// in bits 8-10, and the RTC's: SCHIF, ALMIF and HMSIF in bits 2-0
		uint16_t const rtc = s->sys[SYS_RTC_STS];
		uint16_t v = (uint16_t) ((rtc & 0x100 ? 4 : 0) | (rtc & 0x400 ? 2 : 0) | (rtc & 0xF ? 1 : 0));
		for (unsigned i = 0; i < 3; i++) {
			v |= (uint16_t) ((s->sys[SYS_TB_A + i] >> 15) << (8 + i));
		}
		for (unsigned i = 0; i < 4; i++) {
			v |= (uint16_t) ((s->sys[SYS_TIMER_A + i * 8] >> 15) << (12 + i));
		}
		return v;
	}
	case SYS_INT3:
		// Not in the guide: the sound block at the bit that sends it to FIQ in P_INT_Priority3. A handler that
		// finds bits 2-0 clear returns without clearing anything.
		return (gplSoundIrq(&s->sound) || gplSoundFiq(&s->sound)) ? 4 : 0;
	}
	return s->sys[r];
}

static void gplWrite(struct Gpl* m, uint32_t a, uint16_t v);

// The system DMA's word addresses: the CPU's own below 0x20000, the chip-select space from there (MAME's lead)
static uint16_t dmaRead(struct Gpl* m, uint32_t a) {
	return a < 0x20000 ? gplBusRead(m, a) : csRead(m, a - 0x20000);
}

static void dmaWrite(struct Gpl* m, uint32_t a, uint16_t v) {
	if (a < 0x20000) {
		gplWrite(m, a, v);
	} else {
		csWrite(m, a - 0x20000, v);
	}
}

static int16_t mixed(int a, int b) {
	int const v = a + b;
	return (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

// The sound block's output with the DACs' on top: channel A on both sides, or with B on for stereo (bit 12 of
// P_CHB_Ctrl) A on the left and B on the right
static void soundOut(struct Gpl* m, int16_t left, int16_t right) {
	struct GplState const* const s = &m->s;
	int const a = (s->sys[SYS_CHA] & 0x2000) ? s->dac[0].level : 0;
	bool const stereo = (s->sys[SYS_CHB] & 0x3400) == 0x3000;
	left = mixed(left, a);
	right = mixed(right, stereo ? s->dac[1].level : a);
	if (m->soundFrames < m->soundMax) {
		m->sound[2 * m->soundFrames] = left;
		m->sound[2 * m->soundFrames + 1] = right;
		m->soundFrames++;
	}
}

// The sound block reads memory as the DMA does
#define SOUND_NAME(x) gplSound##x
#define SOUND_API static
#define SOUND_BUS struct Gpl
#define SOUND_STATE(m) (&(m)->s.sound)
#define SOUND_READ(m, a) dmaRead(m, (a) & 0x3FFFFF)
#define SOUND_OUT(m, l, r) soundOut(m, l, r)
#define SOUND_CHANNELS 32
#include "../spg2xx/sound.inc"

// A software-mode transfer (the GPL162002A/003A guide, chapter 19, whose DMA sits at 0x7B80): it runs while
// the channel is on and the count isn't 0, and is done here at once. The count is of reads, or of writes
// with WRITEREQ; a byte side takes two of them for each word. Requests from the peripherals (external
// mode) aren't followed.
// A copy or fill going up through plain memory, done in one go; false if it's any other kind
static bool dmaPlain(struct Gpl* m, uint32_t src, uint32_t dst, uint32_t n, bool fill) {
	uint32_t const reads = fill ? 1 : n;
	if (n > 0x4000000 - dst || reads > 0x4000000 - src) {
		return false;
	}
	uint16_t const* const from = src < 0x7000 && reads <= 0x7000 - src ? &m->s.ram[src] : gplRun(m, src, reads);
	bool const low = dst < 0x7000 && n <= 0x7000 - dst;
	uint16_t* const to = low ? &m->s.ram[dst] : (uint16_t*) (uintptr_t) gplRamRun(m, dst, n);
	// One that overwrites words it has yet to read goes a word at a time
	uintptr_t const f = (uintptr_t) from, t = (uintptr_t) to;
	if (!from || !to || (t < f + reads * sizeof *from && f < t + n * sizeof *to)) {
		return false;
	}
	if (!low) {
		ramWrite(m, to, from, n, fill);
	} else if (fill) {
		for (uint32_t i = 0; i < n; i++) {
			to[i] = *from;
		}
	} else {
		memcpy(to, from, n * sizeof *to);
	}
	return true;
}

static void dmaRun(struct Gpl* m, unsigned ch) {
	struct GplState* const s = &m->s;
	uint16_t* const d = &s->sys[SYS_DMA + ch * 8];
	uint16_t const ctrl = d[0];
	uint32_t count = d[3] | (uint32_t) (d[6] & 0x3FF) << 16;
	if (!(ctrl & 1) || (ctrl & 4) || !count) {
		return;
	}
	uint32_t src = d[1] | (uint32_t) (d[4] & 0x3FF) << 16, dst = d[2] | (uint32_t) (d[5] & 0x3FF) << 16;
	int const srcStep = (ctrl & 0x80) ? 0 : (ctrl & 0x20) ? -1 : 1;
	int const dstStep = (ctrl & 0x40) ? 0 : (ctrl & 0x10) ? -1 : 1;
	unsigned const per = (ctrl & ((ctrl & 0x8000) ? 0x2000 : 0x1000)) ? 2 : 1;
	uint32_t n = (count + per - 1) / per;
	if (per == 1 && dstStep == 1 && srcStep >= 0 && dmaPlain(m, src, dst, n, !srcStep)) {
		src += srcStep ? n : 0;
		dst += n;
		n = 0;
	}
	for (; n; n--) {
		uint16_t v = dmaRead(m, src & 0x3FFFFFF);
		// A byte-wide side (SRCBYTE, or TARBYTE for a write request) gives or takes two bytes for each word,
		// the low first. From memory that packs the low bytes of two words into one.
		if (per == 2 && !(ctrl & 0x8000)) {
			src += (uint32_t) srcStep;
			v = (uint16_t) ((v & 0xFF) | (dmaRead(m, src & 0x3FFFFFF) & 0xFF) << 8);
		}
		if (per == 2 && !dstStep && (ctrl & 0x8000)) {
			dmaWrite(m, dst & 0x3FFFFFF, v & 0xFF);
			v >>= 8;
		}
		dmaWrite(m, dst & 0x3FFFFFF, v);
		src += (uint32_t) srcStep;
		dst += (uint32_t) dstStep;
	}
	d[1] = (uint16_t) src;
	d[4] = (uint16_t) (src >> 16 & 0x3FF);
	d[2] = (uint16_t) dst;
	d[5] = (uint16_t) (dst >> 16 & 0x3FF);
	d[3] = d[6] = 0;
	s->sys[SYS_DMA_INT] |= (uint16_t) (1u << ch);
}

// The channel running on the SPI controller's requests (external mode, P_DMA_SEL's four bits a channel: 9
// to send, 10 to receive, as the boot ROM sets them), or -1
static int spiChannel(const struct GplState* s, unsigned request) {
	for (int ch = 0; ch < 4; ch++) {
		uint16_t const* const d = &s->sys[SYS_DMA + ch * 8];
		if ((d[0] & 5) == 5 && (d[3] | (d[6] & 0x3FF)) && (s->sys[SYS_DMA_SEL] >> (4 * ch) & 0xF) == request) {
			return ch;
		}
	}
	return -1;
}

// One word of such a channel, or a byte where its port side isn't byte wide
static void spiDmaStep(struct Gpl* m, unsigned ch, bool send) {
	struct GplState* const s = &m->s;
	uint16_t* const d = &s->sys[SYS_DMA + ch * 8];
	bool const pair = d[0] & (send ? 0x2000 : 0x1000);
	unsigned const mem = send ? 1 : 2;
	uint32_t at = d[mem] | (uint32_t) (d[mem + 3] & 0x3FF) << 16;
	if (send) {
		uint16_t const v = dmaRead(m, at);
		spiSend(m, (uint8_t) v);
		if (pair) {
			spiSend(m, (uint8_t) (v >> 8));
		}
		spiFlags(s, true);
	} else {
		uint16_t v = spiTake(s);
		if (pair) {
			v |= (uint16_t) (spiTake(s) << 8);
		}
		dmaWrite(m, at, v);
	}
	if (!(d[0] & (send ? 0x80 : 0x40))) {
		at += (d[0] & (send ? 0x20 : 0x10)) ? 0xFFFFFFFFu : 1u;
		d[mem] = (uint16_t) at;
		d[mem + 3] = (uint16_t) (at >> 16 & 0x3FF);
	}
	uint32_t count = d[3] | (uint32_t) (d[6] & 0x3FF) << 16;
	count -= count < 2 || !pair ? 1 : 2;
	d[3] = (uint16_t) count;
	d[6] = (uint16_t) (count >> 16);
	if (!count) {
		s->sys[SYS_DMA_INT] |= (uint16_t) (1u << ch);
	}
}

// Both directions as far as they go, at once. Where a channel is set to receive, even one that starts later,
// sending waits for room in the receive FIFO.
static void spiDma(struct Gpl* m) {
	struct GplState* const s = &m->s;
	bool paired = false;
	for (unsigned ch = 0; ch < 4; ch++) {
		paired |= (s->sys[SYS_DMA_SEL] >> (4 * ch) & 0xF) == 10;
	}
	for (;;) {
		int const in = spiChannel(s, 10), out = spiChannel(s, 9);
		if (in >= 0 && s->spiRxCount >= ((s->sys[SYS_DMA + in * 8] & 0x1000) ? 2 : 1)) {
			spiDmaStep(m, (unsigned) in, false);
		} else if (out >= 0 && (s->sys[SYS_SPI_CTRL] & 0x8000) && (!paired || s->spiRxCount <= 6)) {
			spiDmaStep(m, (unsigned) out, true);
		} else {
			return;
		}
	}
}

// The DAC a channel's transfers go to at the DAC's own pace, or -1
static int dacChannel(const struct GplState* s, unsigned ch) {
	unsigned const from = s->sys[SYS_DMA_SEL] >> (4 * ch) & 0xF;
	return (s->sys[SYS_DMA + ch * 8] & 5) != 5 ? -1 : from == 1 ? 0 : from == 7 ? 1 : -1;
}

static void dmaNextUp(struct GplState* s, unsigned ch) {
	memcpy(&s->sys[SYS_DMA + ch * 8 + 1], &s->dmaNext[ch][1], 6 * sizeof(uint16_t));
	s->dmaQueued &= (uint8_t) ~(1u << ch);
}

static void dacPut(struct GplState* s, unsigned x, uint16_t v) {
	struct GplDac* const d = &s->dac[x];
	if (d->count < 15) {
		d->fifo[(d->at + d->count++) & 15] = v;
	}
}

// Keeps the DACs' FIFOs full from the channels that feed them. A finished transfer interrupts if none is
// queued behind it, or at every one with bit 3 of P_DMA_Ctrl written 1.
static void dacFill(struct Gpl* m) {
	struct GplState* const s = &m->s;
	for (unsigned ch = 0; ch < 4; ch++) {
		uint16_t* const d = &s->sys[SYS_DMA + ch * 8];
		int const x = dacChannel(s, ch);
		while (x >= 0 && (d[3] | (d[6] & 0x3FF)) && s->dac[x].count < 15) {
			uint32_t const src = d[1] | (uint32_t) (d[4] & 0x3FF) << 16;
			dacPut(s, (unsigned) x, dmaRead(m, src));
			uint32_t const at = src + ((d[0] & 0x80) ? 0 : (d[0] & 0x20) ? 0xFFFFFFFFu : 1);
			uint32_t const count = (d[3] | (uint32_t) (d[6] & 0x3FF) << 16) - 1;
			d[1] = (uint16_t) at;
			d[4] = (uint16_t) (at >> 16 & 0x3FF);
			d[3] = (uint16_t) count;
			d[6] = (uint16_t) (count >> 16);
			if (!count) {
				bool const queued = s->dmaQueued >> ch & 1;
				if (!queued || (s->dmaEvery >> ch & 1)) {
					s->sys[SYS_DMA_INT] |= (uint16_t) (1u << ch);
				}
				if (queued) {
					dmaNextUp(s, ch);
				}
			}
		}
	}
}

static void dacStep(struct Gpl* m) {
	struct GplState* const s = &m->s;
	for (unsigned x = 0; x < 2; x++) {
		struct GplDac* const d = &s->dac[x];
		uint16_t* const ctrl = &s->sys[x ? SYS_CHB : SYS_CHA];
		if ((*ctrl & 0x2000) && d->count) {
			uint16_t const v = d->fifo[d->at];
			d->at = (d->at + 1) & 15;
			d->count--;
			d->level = (int16_t) ((s->sys[SYS_CHA] & 0x800) ? v : v ^ 0x8000);
		}
	}
	dacFill(m);
	for (unsigned x = 0; x < 2; x++) {
		uint16_t* const ctrl = &s->sys[x ? SYS_CHB : SYS_CHA];
		if ((*ctrl & 0x2000) && s->dac[x].count < (ctrl[2] >> 4 & 15)) {
			*ctrl |= 0x8000;
		}
	}
}

// The DACs' registers 0 to 2 written
static void dacWrite(struct Gpl* m, unsigned x, unsigned k, uint16_t v) {
	struct GplState* const s = &m->s;
	uint16_t* const r = &s->sys[x ? SYS_CHB : SYS_CHA];
	if (k == 0) {
		r[0] = (uint16_t) ((r[0] & 0x8000 & ~v) | (v & (x ? 0x7FFF : 0x7DFF)));
		dacSet(s);
	} else if (k == 1) {
		dacPut(s, x, v);
	} else {
		r[2] = v & 0xF0;
		if (v & 0x100) {
			memset(&s->dac[x], 0, sizeof s->dac[x]);
		}
	}
}

static void dmaWriteReg(struct Gpl* m, unsigned r, uint16_t v) {
	struct GplState* const s = &m->s;
	unsigned const ch = (r - SYS_DMA) >> 3, k = r & 7;
	if (k == 0 && (v & 0x200)) {
		// Software reset: the channel's registers back to 0
		memset(&s->sys[SYS_DMA + ch * 8], 0, 8 * sizeof s->sys[0]);
		s->dmaSets[ch] = 0;
		s->dmaQueued &= (uint8_t) ~(1u << ch);
		return;
	}
	uint16_t* const d = &s->sys[SYS_DMA + ch * 8];
	if (k && k < 7 && dacChannel(s, ch) >= 0 && (d[3] | (d[6] & 0x3FF))) {
		// One is running: these are the next one's, whole once its count's low word is written
		s->dmaNext[ch][k] = v;
		if (k == 3) {
			s->dmaQueued |= (uint8_t) (1u << ch);
		}
		return;
	}
	// BS (bit 1) and DBF (bit 3) only read
	s->sys[r] = k == 0 ? (uint16_t) (v & ~0xA) : v;
	if (k == 3 && !(d[0] & 1)) {
		// A second set before the channel starts waits behind the first
		if (s->dmaSets[ch] < 2 && ++s->dmaSets[ch] == 1) {
			memcpy(&s->dmaNext[ch][1], &d[1], 6 * sizeof(uint16_t));
		}
	}
	if (k == 0) {
		s->dmaEvery = (uint8_t) ((s->dmaEvery & ~(1u << ch)) | (v >> 3 & 1) << ch);
		if ((v & 1) && dacChannel(s, ch) >= 0 && s->dmaSets[ch] == 2) {
			for (unsigned i = 1; i < 7; i++) {
				uint16_t const first = s->dmaNext[ch][i];
				s->dmaNext[ch][i] = d[i];
				d[i] = first;
			}
			s->dmaQueued |= (uint8_t) (1u << ch);
		}
		if (v & 1) {
			s->dmaSets[ch] = 0;
		}
	}
	if (k == 0 || k == 3 || k == 6) {
		dmaRun(m, ch);
		dacFill(m);
		spiDma(m);
	}
}

// P_WatchDog_Ctrl: bit 15 turns it on, the low three bits halve its two seconds; A005 in the next register starts it again.
// Only the later cartridge handhelds get it. They use it to start a game or to go to sleep: they wait for the reset
static void watchdogSet(struct Gpl* m) {
	uint16_t const ctrl = m->s.sys[SYS_WATCHDOG];
	m->s.watchdog = m->handheld > 1 && (ctrl & 0x8000) ? m->s.clock + ((uint64_t) CLOCK * 2 >> (ctrl & 7)) : 0;
}

static void gplMapCheck(struct Gpl* m);

static void sysWrite(struct Gpl* m, unsigned r, uint16_t v) {
	if (r == SYS_WATCHDOG || (r == SYS_WATCHDOG + 1 && v == 0xA005)) {
		m->s.sys[r] = v;
		watchdogSet(m);
		return;
	}
	struct GplState* const s = &m->s;
	if (r >= SYS_DMA && r < SYS_DMA + 0x20) {
		dmaWriteReg(m, r, v);
		return;
	}
	if ((r >= SYS_CHA && r < SYS_CHA + 3) || (r >= SYS_CHB && r < SYS_CHB + 3)) {
		dacWrite(m, r >= SYS_CHB, r & 7, v);
		return;
	}
	switch (r) {
	case SYS_TIMER_E:
	case SYS_TIMER_E + 2:
		s->sys[r] = v;
		dacSet(s);
		return;
	case SYS_MADC_CTRL:
		// A manual conversion is ready at once (bits 15 and 7); bit 15 clears on writing 1
		s->sys[r] = (uint16_t) ((s->sys[r] & 0x8080 & ~(v & 0x8000)) | (v & 0x4007) | ((v & 0x40) ? 0x8080 : 0));
		return;
	case SYS_DMA_INT:
		s->sys[r] &= (uint16_t) ~v;
		return;
	case SYS_INT1:
		s->sys[r] &= (uint16_t) ~v; // external input A's; the others clear at their own sources here
		return;
	case SYS_INT2:
		return;
	case SYS_TB_A:
	case SYS_TB_B:
	case SYS_TB_C:
		timeBaseWrite(s, r - SYS_TB_A, v);
		timersSet(s);
		return;
	case SYS_TIMER_A:
	case SYS_TIMER_A + 8:
	case SYS_TIMER_A + 16:
	case SYS_TIMER_A + 24:
		// The flag clears with a 1 written to it
		s->sys[r] = (uint16_t) ((s->sys[r] & 0x8000 & ~v) | (v & 0x7FFF));
		timerSet(s, (r - SYS_TIMER_A) / 8);
		return;
	case SYS_TIMER_A + 2:
	case SYS_TIMER_A + 10:
	case SYS_TIMER_A + 18:
	case SYS_TIMER_A + 26:
		s->sys[r] = v;
		timerSet(s, (r - SYS_TIMER_A) / 8);
		return;
	case SYS_SPI_CTRL:
		if (v & 0x800) {
			s->spiRxAt = s->spiRxCount = 0;
		}
		s->sys[r] = v & (uint16_t) ~0x800;
		return;
	case SYS_SPI_TX_STS:
		s->sys[r] = (uint16_t) ((s->sys[r] & 0x8000 & ~v) | (v & 0x40F0));
		spiFlags(s, false);
		return;
	case SYS_SPI_RX_STS:
		s->sys[r] = (uint16_t) ((s->sys[r] & 0x8100 & ~v) | (v & 0x40F0));
		spiFlags(s, false);
		return;
	case SYS_SPI_TX:
		spiSend(m, (uint8_t) v);
		spiFlags(s, true);
		spiDma(m);
		return;
	case SYS_SPI_MISC:
		s->sys[r] = v & 0x300;
		return;
	case SYS_RTC_CTRL:
		rtcWrite(s, v);
		return;
	case SYS_NF_CMD:
		nandCommand(m, (uint8_t) v);
		s->sys[SYS_NF_INT] |= 0x8000;
		return;
	case SYS_NF_ADDR_H:
		// The address goes out at this write: cycle 1, then as many of 2 to 4 as bits are set in 12-9. The
		// guide has ADR2EN to ADR4EN in bits 9-11 (page 238), which the games set for four cycles; the boot
		// ROM sets bits 10-12 for the same four, so the count is what's taken here.
		{
			unsigned more = 0;
			for (unsigned b = 9; b <= 12; b++) {
				more += s->sys[SYS_NF_INT] >> b & 1;
			}
			uint8_t const cycle[4] = {(uint8_t) s->sys[SYS_NF_ADDR_L], (uint8_t) (s->sys[SYS_NF_ADDR_L] >> 8), (uint8_t) v,
			                          (uint8_t) (v >> 8)};
			for (unsigned i = 0; i <= more && i < 4; i++) {
				nandAddress(m, cycle[i]);
			}
		}
		s->sys[r] = v;
		s->sys[SYS_NF_INT] |= 0x8000;
		return;
	case SYS_NF_DATA:
		nandWrite(m, (uint8_t) v);
		return;
	case SYS_NF_INT:
		s->sys[r] = (uint16_t) ((s->sys[r] & 0x8000 & ~v) | (v & 0x7FFF));
		return;
	case SYS_RTC_STS:
		s->sys[r] &= (uint16_t) ~v;
		return;
	case SYS_SEC:
	case SYS_MIN:
	case SYS_ALARM_SEC:
	case SYS_ALARM_MIN:
		s->sys[r] = v & 0x3F;
		return;
	case SYS_HOUR:
	case SYS_ALARM_HOUR:
		s->sys[r] = v & 0x1F;
		return;
	case SYS_TB_RESET:
		for (unsigned i = 0; i < 3; i++) {
			tickSet(s, GPL_TICK_TB_A + i, timeBaseHz(i, s->sys[SYS_TB_A + i]));
		}
		return;
	case SYS_CLOCK:
	case SYS_PLLN:
		s->sys[r] = v;
		clockSet(s);
		return;
	}
	uint16_t const portB = s->sys[SYS_IOB + 1] & s->sys[SYS_IOB + 2];
	s->sys[r] = v;
	if (r >= SYS_IOA && r < SYS_IOA + 0x28 && !(r & 7)) {
		// A write to a port's data goes to its buffer, as on the SPG2xx
		s->sys[r + 1] = v;
	}
	if (r >= SYS_IOA && r < SYS_IOA + 5 && m->ports->unit[0]) {
		unitStep(m);
	}
	if (r >= SYS_IOA && r < SYS_IOA + 0x28 && m->board->eeprom) {
		eepromStep(m);
	}
	if (r >= SYS_IOA && r < SYS_IOA + 0x28 && m->ports->camera[0]) {
		cameraStep(m);
	}
	if (r >= SYS_IOA && r < SYS_IOA + 5 && m->ports->radio) {
		radioStep(m);
		replyStep(s);
	}
	if (r >= SYS_IOA && r < SYS_IOA + 5 && m->ports->remote == 1) {
		airStep(m);
	}
	if (r >= SYS_IOB && r < SYS_IOB + 5 && motionSensor(m) && !motionSelected(m)) {
		s->airN = 0;
	}
	if (r >= SYS_IOB && r < SYS_IOB + 5 && m->ports->remote == 2 && !waveSelected(m)) {
		s->airN = 0;
	}
	if (r >= SYS_IOB && r < SYS_IOD + 5 && (m->board->flags & PLUG_BOARD_PORTBD_BANK)) {
		gplMapCheck(m);
	}
	if (r >= SYS_IOA && r < SYS_IOA + 0x18 && m->ports->guard) {
		guardStep(m);
	}
	if (r >= SYS_IOB && r < SYS_IOB + 5 && m->ports->tilt) {
		tiltStep(m, portB);
	}
	if (r >= SYS_IOB && r < SYS_IOB + 5 && !flashSelected(m)) {
		// The SPI flash's command ends as its chip select rises
		s->flashN = 0;
	}
}

// The cycles a program's read of a register takes, from its first to the one the value comes on
#define STATUS_READ 4u

// The handheld's LCD panel (an ILI9341's commands): what goes out is written to 705B, then 7050 says which kind it is.
// Once a second the program asks for the panel's status, and starts the panel again if it isn't what it set
static uint8_t panelRead(struct GplState* s) {
	static uint8_t const status[5] = { 0, 0xB0, 0x53, 0x06, 0 };   // the first read is for nothing
	return s->panelCommand == 0x09 && s->panelReads < 5 ? status[s->panelReads++] : 0;
}

static uint16_t videoRead(struct Gpl* m, unsigned r) {
	if (r == 0x5C && m->motionUnit) return panelRead(&m->s);
	if (m->wiredGun && (r == V_PEN_X || r == V_PEN_Y)) { // the beam's place: dots at 13.5 MHz, and lines
		return r == V_PEN_X ? (uint16_t) (195 + ((unsigned) (m->aim[0] + 32768) * 605u >> 16))
		                    : (uint16_t) (12 + ((unsigned) (m->aim[1] + 32768) * 240u >> 16));
	}
	struct GplState* const s = &m->s;
	switch (r) {
	case V_LINE:
		return s->line;
	case V_IRQ_STS: {
		// A read still under way as the frame ends sees bit 11 before its interrupt comes, whose handler clears it:
		// programs wait for the bit with that interrupt on
		uint64_t const end = s->frameStart + (uint64_t) CLOCK * m->height / (60u * (m->height == 480 ? 525 : 262));
		bool const ends = !(m->board->flags & PLUG_BOARD_FRAME_END) && s->clock < end && s->clock + STATUS_READ * s->cycleScale >= end;
		return s->videoIrq | (ends ? 0x800 : 0);
	}
	case V_DMA_SIZE:
		return 0;
	case V_FB_GO:
		// Bit 15: ready for a picture to draw, which games wait for before asking for one. Bit 14: still drawing,
		// for which they leave their next picture to a later vertical blank.
		return s->tick[GPL_TICK_DRAW].period ? 0x4000 : 0x8000;
	case V_RANDOM:
		s->video[V_RANDOM] = (uint16_t) (s->video[V_RANDOM] * 25173u + 13849u);
		return s->video[V_RANDOM] & 0x7FFF;
	}
	return s->video[r];
}

// Kept in FB_PPU_GO, whose reads never show it: a picture was finished since the last vertical blank
enum { FB_DRAWN = 0x100 };

// Frame-buffer mode: draws a picture. How long it takes isn't documented: 3 ms here. One handheld's program asks
// for a picture late in each frame and swaps the buffers only if it's done by the vertical blank, which 4 ms is too
// long for; the other games keep the same pace from 2.5 to 10
static void drawStart(struct Gpl* m) {
	struct GplState* const s = &m->s;
	bool const vga = s->video[V_PPU] & 0x10;
	tickSet(s, GPL_TICK_DRAW, 333);
	gplDrawFrameBuffer(m, vga ? 640 : 320, vga ? 480 : 240);
}

static void videoWrite(struct Gpl* m, unsigned r, uint16_t v) {
	if (r == 0x50 && m->motionUnit && (v & 0xE0) == 0x80 && (v & 0x0C)) {
		m->s.panelCommand = (uint8_t) m->s.video[0x5B];
		m->s.panelReads = 0;
	}
	struct GplState* const s = &m->s;
	switch (r) {
	case V_IRQ_STS:
		s->videoIrq &= (uint16_t) ~v;
		return;
	case V_FB_GO:
		// With frame buffer mode on (P_PPU_Ctrl bit 7), 1 draws the picture into the buffer at FBO
		s->video[r] = (uint16_t) ((v & ~FB_DRAWN) | (s->video[r] & FB_DRAWN));
		if ((v & 1) && (s->video[V_PPU] & 0x80) && !s->tick[GPL_TICK_DRAW].period) {
			drawStart(m);
		}
		return;
	case V_DMA_SIZE: {
		// Sprite DMA: size + 1 words from the source into the sprite memory at the destination
		unsigned const dst = s->video[V_DMA_DST] & 0x3FF, n = (v & 0x3FF) + 1u;
		for (unsigned i = 0; i < n && dst + i < 0x400; i++) {
			gplWrite(m, 0x7400 + dst + i, gplBusRead(m, (uint16_t) (s->video[V_DMA_SRC] + i)));
		}
		s->videoIrq |= 4;
		return;
	}
	}
	s->video[r] = v;
}

// The chip selects' sizes and the bank, which the CPU's pages follow
static void gplMapCheck(struct Gpl* m) {
	uint16_t const* const sys = m->s.sys;
	m->romBank = romBank(m);
	uint64_t const key = 1ull << 63 | (uint64_t) m->romBank << 32 | (uint64_t) sys[SYS_MCS0] << 32 | (uint64_t) sys[SYS_MCS0 + 1] << 16 | sys[SYS_BANK];
	if (key != m->mapKey) {
		m->mapKey = key;
		memset(m->readPage, 0, sizeof m->readPage);
		memset(m->writePage, 0, sizeof m->writePage);
		memset(m->pageTried, 0, sizeof m->pageTried);
		if (m->jit) {
			unspJitMoved(m->jit);
		}
	}
}

// Finds a page the first time it's read, where all of it is in one place: chip selects, banks and sizes come in
// whole pages
static void gplMapPage(struct Gpl* m, unsigned page) {
	uint32_t const a = (uint32_t) page << 15;
	m->pageTried[page] = true;
	if (a < 0x20000 && m->bootRom) {
		m->readPage[page] = a < 0x18000 ? &m->bootRom[a - 0x8000] : NULL;
		return;
	}
	if (a >= 0x10000 && a < 0x20000) {
		return;
	}
	uint32_t const cs = a < 0x10000 ? a : a < 0x200000 ? a - 0x20000 : (m->s.sys[SYS_BANK] & 0x3Fu) * 0x200000 + (a - 0x200000) - 0x20000;
	if (m->csRam) {
		bool rom;
		uint16_t* const at = csRamAt(m, cs, &rom);
		if (!rom && !at) {
			m->readPage[page] = m->cartMask >= 0x7FFF ? cartAt(m, cs) : NULL;
			return;
		}
		if (!rom) {
			m->readPage[page] = m->writePage[page] = m->board->ramWords >= 0x8000 ? at : NULL;
			m->flagPage[page] = m->jit && m->writePage[page] ? m->codeFlags + (at - m->csRam) / UNSP_JIT_GRAIN : NULL;
			return;
		}
	}
	uint32_t const w = romAt(m, cs);
	if (!(m->board->flags & (PLUG_BOARD_PORTD_BANK | PLUG_BOARD_PORTA_BANK)) && m->romMask >= 0x7FFF && w + 0x8000 <= m->romWords) {
		m->readPage[page] = &m->rom[w];
	}
}

uint16_t gplBusRead(struct Gpl* m, uint32_t a) {
	struct GplState* const s = &m->s;
	a &= 0x3FFFFF;
	if (a < 0x7000) {
		return s->ram[a];
	}
	if (a < 0x8000) {
		m->linesKnown = m->quiet = false;
		switch (a >> 8 & 0xF) {
		case 0:
			return videoRead(m, a & 0xFF);
		case 1:
			return (s->video[V_RAM_BANK] & 1) ? s->turns[a & 0xFF] : s->rowScroll[a & 0xFF];
		case 2:
			return (s->video[V_RAM_BANK] & 1) ? s->turns[0x100 | (a & 0xFF)] : s->rowZoom[a & 0xFF];
		case 3:
			return s->palette[(s->video[V_PAL_CTRL] >> 2 & 3) << 8 | (a & 0xFF)];
		case 4: case 5: case 6: case 7:
			return s->sprites[(s->video[V_RAM_BANK] & 1) << 10 | (a & 0x3FF)];
		}
		if (a >= 0x7C00) {
			return gplSoundRead(m, a - 0x7C00);
		}
		if (a >= 0x7B80 && a < 0x7BC0) {
			return gplSoundRead(m, 0x400 + (a - 0x7B80));
		}
		return sysRead(m, a - 0x7800);
	}
	if (!m->pageTried[a >> 15]) {
		gplMapPage(m, a >> 15);
	}
	if (a < 0x20000 && m->bootRom) {
		// The boot ROM, booted from it: the chip's internal ROM fills 0x8000-0x17FFF
		return a < 0x18000 ? m->bootRom[a - 0x8000] : 0;
	}
	if (a < 0x10000) {
		// Booted from the chip selects, the upper half of page 0 shows that space's same words
		return csRead(m, a);
	}
	if (a < 0x20000) {
		return 0;
	}
	if (a < 0x200000) {
		return csRead(m, a - 0x20000);
	}
	return csRead(m, (s->sys[SYS_BANK] & 0x3Fu) * 0x200000 + (a - 0x200000) - 0x20000);
}

static void gplWrite(struct Gpl* m, uint32_t a, uint16_t v) {
	struct GplState* const s = &m->s;
	a &= 0x3FFFFF;
	if (a < 0x7000) {
		s->ram[a] = v;
		return;
	}
	if (a >= 0x8000) {
		if (!m->pageTried[a >> 15]) {
			gplMapPage(m, a >> 15);
		}
		if (a < 0x10000 && !m->bootRom) {
			csWrite(m, a, v);
		} else if (a >= 0x200000) {
			csWrite(m, (s->sys[SYS_BANK] & 0x3Fu) * 0x200000 + (a - 0x200000) - 0x20000, v);
		} else if (a >= 0x20000) {
			csWrite(m, a - 0x20000, v);
		}
		return;
	}
	m->linesKnown = m->quiet = false;
	switch (a >> 8 & 0xF) {
	case 0:
		videoWrite(m, a & 0xFF, v);
		return;
	case 1:
		*((s->video[V_RAM_BANK] & 1) ? &s->turns[a & 0xFF] : &s->rowScroll[a & 0xFF]) = v;
		return;
	case 2:
		*((s->video[V_RAM_BANK] & 1) ? &s->turns[0x100 | (a & 0xFF)] : &s->rowZoom[a & 0xFF]) = v;
		return;
	case 3:
		s->palette[(s->video[V_PAL_CTRL] >> 2 & 3) << 8 | (a & 0xFF)] = v;
		return;
	case 4: case 5: case 6: case 7:
		s->sprites[(s->video[V_RAM_BANK] & 1) << 10 | (a & 0x3FF)] = v;
		return;
	}
	if (a >= 0x7C00) {
		gplSoundWrite(m, a - 0x7C00, v);
	} else if (a >= 0x7B80 && a < 0x7BC0) {
		gplSoundWrite(m, 0x400 + (a - 0x7B80), v);
	} else {
		sysWrite(m, a - 0x7800, v);
		gplMapCheck(m);
	}
}

static inline uint16_t gplCpuRead(struct Gpl* m, uint32_t a) {
	if (a < 0x7000) {
		return m->s.ram[a];
	}
	uint16_t const* const page = m->readPage[a >> 15 & 127];
	return page ? page[a & 0x7FFF] : gplBusRead(m, a);
}

static inline void gplCpuWrite(struct Gpl* m, uint32_t a, uint16_t v) {
	if (a < 0x7000) {
		m->s.ram[a] = v;
		return;
	}
	uint16_t* const page = m->writePage[a >> 15 & 127];
	if (page) {
		codeCheck(m, &page[a & 0x7FFF], v);
		page[a & 0x7FFF] = v;
		return;
	}
	gplWrite(m, a, v);
}

static inline void gplLines(struct Gpl* m) {
	if (!m->linesKnown) {
		m->fiqLine = gplFiq(m);
		m->irqLines = (uint8_t) gplIrq(m);
		m->linesKnown = true;
		m->quiet = !m->fiqLine && !m->irqLines;
	}
}

static inline bool gplCpuFiq(struct Gpl* m) {
	gplLines(m);
	return m->fiqLine;
}

static inline unsigned gplCpuIrq(struct Gpl* m) {
	gplLines(m);
	return m->irqLines;
}

#define UNSP_NAME(x) gplCpu##x
#define UNSP_BUS struct Gpl
#define UNSP_READ(m, a) gplCpuRead(m, a)
#define UNSP_WRITE(m, a, v) gplCpuWrite(m, a, v)
#define UNSP_FIQ(m) gplCpuFiq(m)
#define UNSP_IRQ(m) gplCpuIrq(m)
#define UNSP_QUIET(m) ((m)->quiet)
#define UNSP_ISA 20
#include "../unsp/unsp.inc"

// A controller that sends pulses to a receiver on external input A (docs/notes/pulse-sender.md): a mark, then a
// short space for a 1 or a long one for a 0. A packet is ten data bits, sent inverted, and how many of those are 0,
// modulo 8; it goes out twice. Lengths are in microseconds
enum { PULSE_PORT = 4 }; // what struct PlugPorts gives for a button that sets a bit in the packet
enum { PULSE_MARK = 600, PULSE_ONE = 600, PULSE_ZERO = 1200, PULSE_GAP = 8000, PULSE_BITS = 13, PULSE_EDGES = 2 * PULSE_BITS + 2 };

static uint16_t pulseData(const struct Gpl* m) {
	uint16_t data = (uint16_t) (((m->s.pulseMode + 1) % 4) << 5); // what's on the grip: a sport's bat, or nothing
	for (unsigned i = 0; i < 12; i++) {
		if ((m->buttons >> i & 1) && m->ports->port[i] == PULSE_PORT) {
			data |= m->ports->mask[i];
		}
	}
	return data;
}

static void pulseWait(struct GplState* s, uint32_t us) {
	s->tick[GPL_TICK_PULSE].period = (uint64_t) (CLOCK / 1000000 * us) << 16;
	s->tick[GPL_TICK_PULSE].next = (s->clock << 16) + s->tick[GPL_TICK_PULSE].period;
}

// The next edge: an even one starts a mark, pulling the receiver's line low, and an odd one ends it
static void pulseTick(struct GplState* s) {
	unsigned const edge = s->pulseAt % PULSE_EDGES;
	// P_MINT_Ctrl bit 4 picks the rising edge
	if ((s->sys[SYS_MINT_CTRL] >> 4 & 1) == (edge & 1)) {
		s->sys[SYS_INT1] |= 1;
	}
	s->pulseAt++;
	if (!(edge & 1)) {
		pulseWait(s, PULSE_MARK);
	} else if (edge < 2 * PULSE_BITS) {
		pulseWait(s, (s->pulses >> (PULSE_BITS - 1 - edge / 2) & 1) ? PULSE_ONE : PULSE_ZERO);
	} else if (s->pulseAt < 2 * PULSE_EDGES) {
		pulseWait(s, PULSE_GAP);
	} else {
		s->tick[GPL_TICK_PULSE].period = 0;
	}
}

// Once a frame: sends while anything is held or has changed, and now and then for a program that has just started
static void pulseFrame(struct Gpl* m) {
	struct GplState* const s = &m->s;
	bool const held = m->buttons & PLUG_SELECT;
	if (held && !s->pulseHeld) {
		s->pulseMode = (uint8_t) ((s->pulseMode + 1) % 4);
	}
	s->pulseHeld = held;
	uint16_t const data = pulseData(m);
	if (s->pulseIdle < 30) {
		s->pulseIdle++;
	}
	if (s->tick[GPL_TICK_PULSE].period || (!(data & ~0x60) && data == s->pulseSaid && s->pulseIdle < 30)) {
		return;
	}
	unsigned zeros = 0;
	for (unsigned i = 0; i < 10; i++) {
		zeros += data >> i & 1;
	}
	s->pulses = (uint16_t) ((~data & 0x3FF) << 3 | (zeros & 7));
	s->pulseSaid = data;
	s->pulseAt = s->pulseIdle = 0;
	pulseWait(s, PULSE_GAP);
}

static void ticked(struct Gpl* m, unsigned which) {
	struct GplState* const s = &m->s;
	switch (which) {
	case GPL_TICK_TB_A:
	case GPL_TICK_TB_B:
	case GPL_TICK_TB_C:
		s->sys[SYS_TB_A + which - GPL_TICK_TB_A] |= 0x8000;
		break;
	case GPL_TICK_SOUND:
		airTick(s, m->ports->remote == 2);
		gplSoundSample(m);
		break;
	case GPL_TICK_DAC:
		dacStep(m);
		break;
	case GPL_TICK_DRAW:
		s->tick[which].period = 0;
		s->video[V_FB_GO] |= FB_DRAWN;
		return;
	case GPL_TICK_PULSE:
		pulseTick(s);
		break;
	case GPL_TICK_RTC:
		rtcStep(s);
		break;
	default:
		s->sys[SYS_TIMER_A + (which - GPL_TICK_TIMER_A) * 8] |= 0x8000;
		break;
	}
}

static void runTo(struct Gpl* m, uint64_t until) {
	struct GplState* const s = &m->s;
	gplMapCheck(m);
	while (s->clock < until) {
		m->linesKnown = m->quiet = false;
		uint64_t next = until;
		for (unsigned i = 0; i < GPL_TICKS; i++) {
			if (s->tick[i].period) {
				uint64_t const at = (s->tick[i].next + 0xFFFF) >> 16;
				if (at < next) {
					next = at;
				}
			}
		}
		s->tickArmed = false;
		while (s->clock < next && !s->tickArmed) {
			if (m->jit && !gplCpuDue(m, &s->cpu)) {
				uint64_t const left = (next - s->clock + s->cycleScale - 1) / s->cycleScale;
				bool tail;
				s->clock += (uint64_t) unspJitRun(m->jit, &s->cpu, left < 1 << 30 ? (uint32_t) left : 1 << 30, &tail) * s->cycleScale;
				while (tail && s->clock < next && !s->tickArmed) {
					s->clock += (uint64_t) gplCpuStep(m, &s->cpu) * s->cycleScale;
				}
				if (s->clock >= next || s->tickArmed) {
					break;
				}
			}
			s->clock += (uint64_t) gplCpuStep(m, &s->cpu) * s->cycleScale;
		}
		for (unsigned i = 0; i < GPL_TICKS; i++) {
			struct GplTick* const t = &s->tick[i];
			while (t->period && t->next <= s->clock << 16) {
				t->next += t->period;
				ticked(m, i);
			}
		}
	}
}

bool gplInterpret;
unsigned gplHelpers = 2;

bool gplInit(struct Gpl* m, const uint16_t* rom, uint32_t words, const struct PlugBoard* board,
             const struct PlugPorts* ports) {
	memset(m, 0, sizeof *m);
	m->board = board;
	m->ports = ports;
	m->rom = rom;
	m->romWords = words;
	uint32_t size = 1;
	while (size < words && size < 0x8000000) {
		size <<= 1;
	}
	m->romMask = size - 1;
	memcpy(m->pins, ports->idle, sizeof m->pins);
	// A new EEPROM comes erased, or formatted by the factory
	static uint8_t const blank[sizeof ports->formatted];
	bool const formatted = memcmp(ports->formatted, blank, sizeof blank);
	memset(m->s.eeprom.data, formatted ? 0 : 0xFF, sizeof m->s.eeprom.data);
	if (formatted) {
		memcpy(m->s.eeprom.data, ports->formatted, sizeof ports->formatted);
	}
	m->width = 320;
	m->height = 240;
	if (board->flags & (PLUG_BOARD_CS1_RAM | PLUG_BOARD_NAND | PLUG_BOARD_SPI)) {
		m->csRamWords = board->ramWords + (board->flags & PLUG_BOARD_CS1_RAM ? 0 : 0x10000);
		m->csRam = calloc(m->csRamWords, sizeof *m->csRam);
		if (!m->csRam) {
			return false;
		}
	}
	if (!gplInterpret) {
		struct UnspJitMemory const memory = { m->s.ram, m->csRam, m->csRamWords, m->readPage, m->writePage, m->flagPage };
		m->jit = unspJitNew(&memory);
		m->codeFlags = m->jit ? unspJitFlags(m->jit) : NULL;
	}
	return true;
}

void gplCart(struct Gpl* m, const uint16_t* rom, uint32_t words) {
	uint32_t size = 1;
	while (size <= words / 2) {
		size <<= 1;
	}
	m->cart = rom;
	m->cartMask = size - 1;
	m->mapKey = 0;
}

void gplNand(struct Gpl* m, const uint8_t* nand, uint32_t size, const uint16_t* bootRom) {
	m->nand = nand;
	m->nandSize = size;
	nandEccFind(m);
	m->bootRom = bootRom;
	if (!bootRom) {
		// Nobody has read out the GPL16258VB's boot ROM: in its place the vectors alone, which gplReset sets
		m->ownBootRom = calloc(0x10000, sizeof *m->ownBootRom);
		m->bootRom = m->ownBootRom;
	}
}

void gplSpi(struct Gpl* m, const uint8_t* flash, uint32_t size, const uint16_t* bootRom) {
	m->flash = flash;
	m->flashSize = size;
	m->bootRom = bootRom;
}

// What the GPL16250VA's boot ROM is seen to do, for a chip whose boot ROM isn't to hand: the clock set as
// on its flash path (0x8400, PLLN 16); the first block of the flash holding a header ("PGandnand", the
// next block tried up to eight); the chip selects set from header words 5-9; its pages (header byte 0x18)
// copied to the address in header words 10-11, past the registers; and a start there plus 0x20.
// Interrupts go to the 22 words of jumps that the boot block copies into RAM, at 0x6FEA or 0x2FEA: the
// vectors point at those.
static void nandStart(struct Gpl* m) {
	m->s.sys[SYS_PLLN] = 0x10;
	m->s.sys[SYS_CLOCK] = 0x8400;
	clockSet(&m->s);
	uint32_t const page = nandPage(m), data = (m->board->flags & PLUG_BOARD_NAND_2048) ? 2048 : 512;
	uint32_t const block = (m->board->flags & PLUG_BOARD_NAND_2048) ? 64 * page : 32 * page;
	for (uint32_t at = 0; at < 8 * block && at + page <= m->nandSize; at += block) {
		uint8_t const* const h = m->nand + at;
		if (memcmp(h, "PGandnand", 9)) {
			continue;
		}
		uint32_t const dest = (h[0x14] | (uint32_t) h[0x15] << 8 | (uint32_t) h[0x16] << 16 | (uint32_t) h[0x17] << 24) & 0x3FFFFF;
		for (unsigned i = 0; i < 5; i++) {
			m->s.sys[SYS_MCS0 + i] = (uint16_t) (h[0x0A + 2 * i] | h[0x0B + 2 * i] << 8);
		}
		gplMapCheck(m);
		uint16_t table = 0;
		for (uint32_t p = 0; p < h[0x18] && at + (p + 1) * page <= m->nandSize; p++) {
			uint8_t const* const b = m->nand + at + p * page;
			for (uint32_t i = 0; i < data / 2; i++) {
				uint16_t const w = (uint16_t) (b[2 * i] | b[2 * i + 1] << 8);
				uint32_t const a = dest + p * (data / 2) + i;
				if (a >= 0x7000 && a < 0x8000) {
					continue;
				}
				gplWrite(m, a, w);
				if (i && (w == 0x2FEA || w == 0x6FEA) && gplBusRead(m, a - 1) == 0x950A) {
					table = w;
				}
			}
		}
		// Or a second stage, which the boot block loads, copies them: its LD R2 has the address
		for (uint32_t i = at; !table && i + 4 <= m->nandSize && i < at + 0x100000; i += 2) {
			uint8_t const* const b = m->nand + i;
			if (b[0] == 0x0A && b[1] == 0x95 && b[2] == 0xEA && (b[3] == 0x2F || b[3] == 0x6F)) {
				table = (uint16_t) (b[3] << 8 | b[2]);
			}
		}
		table = table ? table : 0x6FEA;
		for (unsigned v = 0; v < 11; v++) {
			m->ownBootRom[0x7FF5 + v] = (uint16_t) (table + 2 * v);
		}
		m->s.cpu.r[UNSP_SR] = (uint16_t) ((dest + 0x20) >> 16 & 0x3F);
		m->s.cpu.r[UNSP_PC] = (uint16_t) (dest + 0x20);
		return;
	}
}

void gplFree(struct Gpl* m) {
	teamFree(m->team);
	m->team = NULL;
	free(m->apart);
	m->apart = NULL;
	m->teamTried = false;
	unspJitFree(m->jit);
	m->jit = NULL;
	free(m->csRam);
	m->csRam = NULL;
	free(m->nandPool);
	m->nandPool = NULL;
	free(m->ecc);
	m->ecc = NULL;
	free(m->ownBootRom);
	m->ownBootRom = NULL;
}

void gplReset(struct Gpl* m) {
	struct GplState* const s = &m->s;
	uint64_t const clock = s->clock;
	uint8_t eeprom[I2CMEM_MAX];
	memcpy(eeprom, s->eeprom.data, sizeof eeprom);
	memset(s, 0, sizeof *s);
	s->clock = clock;
	memcpy(s->eeprom.data, eeprom, sizeof eeprom);
	i2cMemReset(&s->eeprom, m->board->eeprom ? m->board->eeprom : 512);
	i2cMemReset(&s->camera, 256);
	cameraReset(&s->camera);
	motionReset(m);
	unitReset(m);
	nandRecall(m);
	m->nandRecalled = false;
	airReset(s);
	s->radioAsked = GUN_HELLO;
	// TimeBaseA is on after reset (guide page 80), and the CPU runs at 12 MHz, P_PLLN at 16 (page 17)
	s->sys[SYS_TB_A] = 0x2000;
	s->sys[SYS_PLLN] = 0x10;
	clockSet(s);
	// Two address cycles after the first, as the guide's reset value has (page 238)
	s->sys[SYS_NF_INT] = 0x0C00;
	// Bank 1: the banked window carries straight on from the chip selects below 0x200000 (MAME's reset
	// value; games put their heap there without writing the bank)
	s->sys[SYS_BANK] = 1;
	s->sys[SYS_MADC_CTRL] = 0x0080;
	s->video[V_RANDOM] = 0x1418;
	m->mapKey = 0;
	gplMapCheck(m);
	gplSoundReset(&s->sound);
	// The sound block mixes at 70312.5 Hz, as the SPG2xx's does
	s->tick[GPL_TICK_SOUND].period = ((uint64_t) CLOCK << 17) / 140625;
	s->tick[GPL_TICK_SOUND].next = (s->clock << 16) + s->tick[GPL_TICK_SOUND].period;
	gplCpuReset(m, &s->cpu);
	if (m->ownBootRom) {
		nandStart(m);
	}
}

bool gplStickUsed(const struct Gpl* m) {
	const struct PlugPorts* const p = m->ports;
	return m->handheld || m->wiredGun || p->tilt || p->across[0] || p->camera[0] || p->radio || p->remote || (m->s.video[V_TG_CTRL1] & 1);
}

void gplButtons(struct Gpl* m, uint16_t buttons, const int16_t stick[2]) {
	m->buttons = buttons;
	memcpy(m->aim, stick, sizeof m->aim);
	if (motionSensor(m) && !m->ports->mask[0] && (buttons & 15)) { // with no D-pad of its own, ours tilts it all the way
		m->aim[0] = (int16_t) ((buttons & PLUG_LEFT) ? -32768 : (buttons & PLUG_RIGHT) ? 32767 : stick[0]);
		m->aim[1] = (int16_t) ((buttons & PLUG_UP) ? -32768 : (buttons & PLUG_DOWN) ? 32767 : stick[1]);
	}
	if (m->ports->tilt) {
		tiltMoved(m);
	}
	if (motionSensor(m) && m->ports->mask[0]) {
		motionFlicked(m);
	}
	memcpy(m->pins, m->ports->idle, sizeof m->pins);
	for (unsigned i = 0; i < 12; i++) {
		if ((buttons >> i & 1) && m->ports->port[i] < 3 && !m->ports->row[i]) {
			m->pins[m->ports->port[i]] ^= m->ports->mask[i];
		}
	}
}

// The camera in a light gun, on the sensor port: what it sees through its infrared filter, into the buffer
// at TG_FBSADDR as brightness in each word's top byte, TG_H_WIDTH words (each two columns of a 4:3 view) by
// TG_V_WIDTH lines; then the frame's interrupt (bit 6). The games trace the outlines of small bright spots
// in it, marking them with bit 0, and give up on any outline longer than 64. Here the spots are a sensor
// bar's two lights, centred when the gun points at the screen's centre and moving against its aim; their
// size, spacing and travel are this emulator's choice.
static void sensorFrame(struct Gpl* m) {
	struct GplState* const s = &m->s;
	uint32_t const to = ((uint32_t) s->video[V_TG_FBSADDR + 1] << 16 | s->video[V_TG_FBSADDR]) & 0x7FFFFFF;
	int const words = s->video[V_TG_H_WIDTH] & 0x3FF, lines = s->video[V_TG_V_WIDTH] & 0x3FF;
	int const cx = words / 2 - m->aim[0] * words / 3 / 32768, cy = lines / 2 - m->aim[1] * lines / 3 / 32768;
	int const apart = words / 8;
	if (m->ports->camera[0]) {
		// A whole camera (RGB565): the player's hand, dark against a lit wall, which goes where the stick points.
		// The program takes a dark picture for a covered lens
		int const hx = words / 2 + m->aim[0] * words / 3 / 32768, hy = lines / 2 + m->aim[1] * lines / 3 / 32768;
		int const r = lines / 8;
		for (int v = 0; v < lines; v++) {
			for (int u = 0; u < words; u++) {
				bool const hand = (u - hx) * (u - hx) + (v - hy) * (v - hy) < r * r;
				gplGraphicsWrite(m, to + (uint32_t) (v * words + u), hand ? 0x4208 : 0xC618);
			}
		}
		s->videoIrq |= 0x40;
		return;
	}
	for (int v = 0; v < lines; v++) {
		for (int u = 0; u < words; u++) {
			bool lit = false;
			for (int side = -1; side <= 1; side += 2) {
				int const du = u - (cx + side * apart), dv = v - cy;
				lit |= du >= -1 && du <= 0 && dv >= -1 && dv <= 1;
			}
			gplGraphicsWrite(m, to + (uint32_t) (v * words + u), lit ? 0xFF00 : 0);
		}
	}
	s->videoIrq |= 0x40;
}

// A stand for toys, on port A: pin 7 falls with one there, pins 9, 14 and 15 are its number (4, 2, 1), low for a
// one, and pin 4 falls once it's locked in. R puts the next toy on and L the one before, with none between the last
// and the first. The program wants the number to settle before the lock
enum { FIGURES = 6, FIGURE_LOCKS = 60 };

static void figureFrame(struct Gpl* m) {
	struct GplState* const s = &m->s;
	bool const next = m->buttons & PLUG_R, last = m->buttons & PLUG_L;
	if (next != last && !s->figureHeld) {
		s->figure = (uint8_t) ((s->figure + (next ? 1 : FIGURES)) % (FIGURES + 1));
		s->figureFrames = 0;
	} else if (s->figureFrames < FIGURE_LOCKS) {
		s->figureFrames++;
	}
	s->figureHeld = next || last;
	unsigned const n = s->figure;
	unsigned const low = n ? 0x80 | (n & 4) << 7 | (n & 2) << 13 | (n & 1) << 15 | (s->figureFrames == FIGURE_LOCKS ? 0x10 : 0) : 0;
	m->pins[0] = (uint16_t) ((m->pins[0] | 0xC290) & ~low);
}

size_t gplRunFrame(struct Gpl* m, uint32_t* picture, int16_t* sound, size_t soundMax) {
	struct GplState* const s = &m->s;
	m->picture = picture;
	m->sound = sound;
	m->soundMax = soundMax;
	m->soundFrames = 0;
	uint64_t const start = s->clock;
	s->frameStart = start;
	if (m->ports->remote == 3) {
		codeFrame(m);
	}
	if (!m->nandRecalled) {   // the frontend has put its save there since the unit was made
		nandRecall(m);
	}
	if (m->wiredGun) {
		s->serialAt = 0;
		s->serialSent = ++s->serialBeat % 32 == 1 ? 4 : 3;
		m->linesKnown = false;
	}
	if (m->ports->port[4] == PULSE_PORT) {
		pulseFrame(m);
	}
	if (m->figureStand) {
		figureFrame(m);
	}
	if (m->board->flags & PLUG_BOARD_FRAME_END) {
		// These games' vblank handler spins until the frame-end interrupt, on the same line, has been served, so it
		// has to come after vblank's and get in while that handler runs
		s->videoIrq |= 0x800;
		struct Unsp* const c = &s->cpu;
		if (c->inIrq == 1 && !c->inFiq && c->irqEnabled && !(s->videoIrq & 1) && (s->video[V_IRQ_EN] & 0x800)) {
			gplCpuCall(m, c, 0xFFF8 + 5);
			c->inIrq++;
		}
	}
	bool const vga = s->video[V_PPU] & 0x10;
	unsigned const lines = vga ? 525 : 262;
	m->width = vga ? 640 : 320;
	m->height = vga ? 480 : 240;
	for (unsigned line = 0; line < lines; line++) {
		s->line = (uint16_t) line;
		if (!line && !s->video[V_IRQ_EN]) {
			// With all of its interrupts off the flags last as long as the blanking does: one program waits for them
			// to come and go twice before it turns any on, and never clears them itself (inferred from it alone)
			s->videoIrq &= (uint16_t) ~0x801;
		}
		if (line && line == (s->video[V_IRQ_LINE] & 0x3FF)) {
			s->videoIrq |= 2;
		}
		if (line == m->height) {
			// Vblank (bit 0) and the frame's end (bit 11), which games read with vblank's (MAME's lead). In
			// frame-buffer mode some ask for their next picture at bit 11
			s->videoIrq |= (m->board->flags & PLUG_BOARD_FRAME_END) ? 0 : 0x800;
			// In frame-buffer mode vblank's comes only with a new picture. Two games swap their buffers at each one
			// without a look, and count frame ends for two to a picture
			if (!(s->video[V_PPU] & 0x80) || (s->video[V_FB_GO] & FB_DRAWN)) {
				s->videoIrq |= 1;
			}
			s->video[V_FB_GO] &= (uint16_t) ~FB_DRAWN;
			if (s->video[V_TG_CTRL1] & 1) {
				sensorFrame(m);
			}
		}
		runTo(m, start + (uint64_t) CLOCK * (line + 1) / (60u * lines));
		if (line < m->height) {
			gplDrawLine(m, line);
		}
	}
	if (m->board->flags & PLUG_BOARD_LCD_160) {
		for (unsigned y = 0; y < 128; y++) {
			memmove(&m->picture[y * 160], &m->picture[y * m->width], 160 * sizeof *m->picture);
		}
		m->width = 160;
		m->height = 128;
	}
	if (m->motionUnit) {
		motionFrame(m);
	}
	if (m->ports->tilt || m->ports->dial) {
		s->reel = (uint8_t) (s->reel + reelTurn(m) * (m->ports->dial ? 1 : REEL_STEPS));
	}
	if (s->watchdog && s->clock >= s->watchdog) {   // the chip starts again, with its memory as it was
		static uint16_t kept[0x7000];
		memcpy(kept, s->ram, sizeof kept);
		gplReset(m);
		memcpy(s->ram, kept, sizeof kept);
	}
	return m->soundFrames;
}

void gplLoaded(struct Gpl* m) {
	struct GplState* const s = &m->s;
	gplCpuLoaded(&s->cpu);
	if (m->jit) {
		unspJitFlush(m->jit);
	}
	gplSoundLoaded(&s->sound);
	i2cMemLoaded(&s->eeprom);
	i2cMemLoaded(&s->camera);
	s->camera.size = 256;
	s->camera.address &= 255;
	i2cMemLoaded(&s->dayClock);
	i2cMemLoaded(&s->motion);
	s->dayClock.size = s->motion.size = 256;
	s->dayClock.address &= 255;
	s->motion.address &= 255;
	i2cMemLoaded(&s->unit);
	s->unit.size = I2CMEM_MAX;
	if (s->radioBits > 16) {
		s->radioBits = 0;
	}
	if (s->line >= 525) {
		s->line = 0;
	}
	for (unsigned i = 0; i < GPL_NAND_BLOCKS; i++) {
		if (s->nandSlot[i] > GPL_NAND_POOL) {
			s->nandSlot[i] = 0xFF;
		}
	}
	m->nandRecalled = true;
	nandKeep(m);
	for (unsigned x = 0; x < 2; x++) {
		s->dac[x].at &= 15;
		s->dac[x].count &= 15;
	}
	scaleSet(s);
	for (unsigned i = 0; i < GPL_TICKS; i++) {
		uint64_t const now = s->clock << 16;
		if (s->tick[i].period && s->tick[i].period < (uint64_t) 16 << 16) {
			s->tick[i].period = 0;
		}
		if (s->tick[i].period && (s->tick[i].next + ((uint64_t) CLOCK << 16) < now || s->tick[i].next > now + s->tick[i].period)) {
			s->tick[i].next = now + s->tick[i].period;
		}
	}
}
