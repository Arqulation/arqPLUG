/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>

// The clock chip of several boards, a PCF8563 (device byte A2): registers 2 to 8 are the seconds, minutes,
// hours, day, weekday, month and year, in BCD. A second further:
static inline uint8_t bcdNext(uint8_t v) {
	return (uint8_t) ((v & 15) == 9 ? (v & 0xF0) + 0x10 : v + 1);
}

static inline void pcf8563Second(uint8_t* r) {
	static uint8_t const days[] = { 0x31, 0x28, 0x31, 0x30, 0x31, 0x30, 0x31, 0x31, 0x30, 0x31, 0x30, 0x31 };
	if (r[0] & 0x20) return;   // stopped, to be set
	if ((r[2] & 0x7F) < 0x59) { r[2] = bcdNext(r[2] & 0x7F) | (r[2] & 0x80); return; }
	r[2] &= 0x80;   // (bit 7: the time isn't to be trusted, set as the chip gets its power)
	if ((r[3] & 0x7F) < 0x59) { r[3] = bcdNext(r[3] & 0x7F); return; }
	r[3] = 0;
	if ((r[4] & 0x3F) < 0x23) { r[4] = bcdNext(r[4] & 0x3F); return; }
	r[4] = 0;
	r[6] = (r[6] & 7) < 6 ? (r[6] & 7) + 1 : 0;
	unsigned const month = (r[7] >> 4 & 1) * 10u + (r[7] & 15), year = (r[8] >> 4) * 10u + (r[8] & 15);
	uint8_t const last = month == 2 && !(year & 3) ? 0x29 : days[month >= 1 && month <= 12 ? month - 1 : 0];
	if ((r[5] & 0x3F) < last) { r[5] = bcdNext(r[5] & 0x3F); return; }
	r[5] = 1;
	if ((r[7] & 0x1F) < 0x12) { r[7] = bcdNext(r[7] & 0x1F) | (r[7] & 0x80); return; }
	r[7] = 1 | (r[7] & 0x80);
	r[8] = r[8] < 0x99 ? bcdNext(r[8]) : 0;
}

static inline uint8_t bcdOf(uint32_t v) {
	return (uint8_t) (v / 10 << 4 | v % 10);
}

// Set to a time, in seconds from 1 January 2005, as if its battery had kept it
static inline void pcf8563Set(uint8_t* r, uint32_t seconds) {
	static uint8_t const length[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	uint32_t days = seconds / 86400, year = 5, month = 0;
	seconds %= 86400;
	r[0] &= 0xDF;
	r[2] = bcdOf(seconds % 60);
	r[3] = bcdOf(seconds / 60 % 60);
	r[4] = bcdOf(seconds / 3600);
	r[6] = (uint8_t) ((days + 6) % 7);   // that day was a Saturday
	while (days >= (year & 3 ? 365u : 366u)) days -= year++ & 3 ? 365 : 366;
	for (;; month++) {
		uint32_t const n = length[month] + (month == 1 && !(year & 3));
		if (days < n) break;
		days -= n;
	}
	r[5] = bcdOf(days + 1);
	r[7] = bcdOf(month + 1);
	r[8] = bcdOf(year % 100);
}

// The DS1337's (device byte D0): registers 0 to 6 are the seconds, minutes, hours, weekday from 1, day, month and year
static inline void ds1337Second(uint8_t* r) {
	uint8_t c[9] = { 0, 0, r[0], r[1], r[2], r[4], (uint8_t) ((r[3] + 6) % 7), r[5], r[6] };
	pcf8563Second(c);
	r[0] = c[2] & 0x7F;
	r[1] = c[3];
	r[2] = c[4];
	r[3] = c[6] + 1;
	r[4] = c[5];
	r[5] = c[7];
	r[6] = c[8];
}

static inline void ds1337Set(uint8_t* r, uint32_t seconds) {
	uint8_t c[9] = { 0 };
	pcf8563Set(c, seconds);
	r[0] = c[2];
	r[1] = c[3];
	r[2] = c[4];
	r[3] = c[6] + 1;
	r[4] = c[5];
	r[5] = c[7];
	r[6] = c[8];
}
