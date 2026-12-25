/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "sdcard.h"

#include <stddef.h>
#include <string.h>

// The controller's registers and flags are by the names in its maker's driver header; the card's side is
// the SD specification's (a standard capacity card, so addresses are in bytes).
enum { R_TX = 0x00, R_RX = 0x04, R_COMMAND = 0x08, R_ARGUMENT = 0x0C, R_RESPONSE = 0x10, R_STATUS = 0x14 };
enum {
	S_COMMAND_DONE = 0x04, S_DATA_DONE = 0x08, S_RESPONSE = 0x40, S_RX_FULL = 0x80, S_TX_EMPTY = 0x100,
	S_TIMEOUT = 0x200, S_DATA_ERROR = 0x400, S_PRESENT = 0x1000,
};
enum { C_RUN = 0x80, C_DATA = 0x100, C_WAKE = 0x800 };
enum { RCA = 0x1234 };

static void put16(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
}

static void put32(uint8_t* p, uint32_t v) {
	put16(p, v);
	put16(p + 2, v >> 16);
}

// The blank card: a partition table, and in its one partition an empty FAT16 file system
static void blankSector(uint32_t n, uint8_t* out) {
	enum { START = 64, SIZE = SD_SECTORS - START, FAT = 128 };
	memset(out, 0, 512);
	if (n == 0) {
		uint8_t* const e = out + 446;
		e[1] = 2;       // (the cylinder fields, for 64 heads of 32 sectors)
		e[2] = 1;
		e[4] = 6;       // FAT16
		e[5] = 63;
		e[6] = 32;
		e[7] = 63;
		put32(e + 8, START);
		put32(e + 12, SIZE);
	} else if (n == START) {
		static uint8_t const jump[3] = { 0xEB, 0x3C, 0x90 };
		memcpy(out, jump, 3);
		memcpy(out + 3, "ARQPLUG ", 8);
		put16(out + 11, 512);
		out[13] = 4;    // sectors a cluster
		put16(out + 14, 1);
		out[16] = 2;
		put16(out + 17, 512);
		out[21] = 0xF8;
		put16(out + 22, FAT);
		put16(out + 24, 32);
		put16(out + 26, 64);
		put32(out + 28, START);
		put32(out + 32, SIZE);
		out[36] = 0x80;
		out[38] = 0x29;
		put32(out + 39, 0x20000101);
		memcpy(out + 43, "NO NAME    FAT16   ", 19);
	} else if (n == START + 1 || n == START + 1 + FAT) {
		put32(out, 0xFFFFFFF8);
		return;
	} else {
		return;
	}
	put16(out + 510, 0xAA55);
}

static void sectorRead(struct SdCard* c) {
	uint32_t const n = c->sector;
	c->at = 0;
	c->length = 512;
	if (n >= SD_SECTORS) memset(c->buffer, 0, 512);
	else if (c->slot[n]) memcpy(c->buffer, c->pool[c->slot[n] - 1], 512);
	else blankSector(n, c->buffer);
}

static void sectorWrite(struct SdCard* c) {
	uint32_t const n = c->sector;
	if (n < SD_SECTORS && !c->slot[n] && c->used < SD_POOL) c->slot[n] = (uint16_t) ++c->used;
	if (n >= SD_SECTORS || !c->slot[n]) {
		c->status |= S_DATA_ERROR;   // the card, or what can be kept of it, is full
		return;
	}
	memcpy(c->pool[c->slot[n] - 1], c->buffer, 512);
}

static void respond(struct SdCard* c, uint32_t v) {
	c->resp[0] = v;
	c->respAt = 0;
	c->respCount = 1;
}

// A command from the controller. One the card doesn't know gets no answer, and the controller times out
static void command(struct SdCard* c, uint32_t v) {
	unsigned const n = v & 0x3F;
	bool const app = c->app;
	uint32_t const now = c->state << 9 | 0x100 | (app || n == 55 ? 0x20 : 0);   // the card status of most answers
	c->status &= S_PRESENT;
	c->status |= S_COMMAND_DONE;
	c->respAt = c->respCount = 0;
	c->app = 0;
	if (n != 12) c->at = c->length = 0;
	switch (n) {
	case 0:
		c->state = 0;
		return;
	case 2: case 9: case 10: {
		static uint32_t const cid[4] = { 0x00415141, 0x52515344, 0x10000000, 0x01014101 };
		static uint32_t const csd[4] = { 0x00260032, 0x5B5980FF, 0xEDB6FF80, 0x0A400001 };
		memcpy(c->resp, n == 9 ? csd : cid, sizeof c->resp);
		c->respCount = 4;
		if (n == 2) c->state = 2;
		return;
	}
	case 3:
		c->state = 3;
		respond(c, (uint32_t) RCA << 16 | 0x500);
		return;
	case 6:
		respond(c, now);
		if (app) return;   // the bus width
		memset(c->buffer, 0, 64);   // the functions it can switch to: none but what it does already
		c->buffer[1] = 100;
		for (unsigned i = 2; i < 14; i += 2) c->buffer[i] = 0x80, c->buffer[i + 1] = 0x01;
		c->at = 0;
		c->length = 64;
		break;
	case 7:
		if (c->arg >> 16 != RCA) {
			c->state = 3;
			break;
		}
		respond(c, now);
		c->state = 4;
		return;
	case 8: respond(c, c->arg & 0xFFF); return;
	case 12: case 16: case 23: case 32: case 33: case 38: case 42: case 55:
		respond(c, now);
		c->app = n == 55;
		if (n == 12) c->at = c->length = 0;
		return;
	case 13:
		respond(c, now);
		if (!app) return;
		memset(c->buffer, 0, 64);
		c->buffer[0] = 0x80;   // four data lines
		c->at = 0;
		c->length = 64;
		break;
	case 17: case 18:
		respond(c, now);
		c->sector = c->arg / 512;
		c->many = n == 18;
		c->writing = 0;
		sectorRead(c);
		break;
	case 24: case 25:
		respond(c, now);
		c->sector = c->arg / 512;
		c->many = n == 25;
		c->writing = 1;
		c->at = 0;
		c->length = 512;
		break;
	case 41:
		if (!app) break;
		c->state = 1;
		respond(c, 0x80FF8000);   // ready, 2.7 to 3.6 V, standard capacity
		return;
	case 51: {
		static uint8_t const scr[8] = { 0x02, 0x25, 0x80 };
		if (!app) break;
		respond(c, now);
		memcpy(c->buffer, scr, 8);
		c->at = 0;
		c->length = 8;
		break;
	}
	default: break;
	}
	if (!c->respCount) {
		c->status |= S_TIMEOUT | S_RESPONSE;
		return;
	}
	if (n != 17 && n != 18 && n != 24 && n != 25) c->many = c->writing = 0;
	if (v & C_DATA) c->status |= S_DATA_DONE;
}

uint32_t sdRegRead(struct SdCard* c, uint32_t reg) {
	switch (reg) {
	case R_RX: {
		if (c->writing || c->at + 4 > c->length) return 0;
		uint8_t const* const p = c->buffer + c->at;
		uint32_t const v = p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
		c->at += 4;
		if (c->at == c->length && c->many) {
			c->sector++;
			sectorRead(c);
		}
		return v;
	}
	case R_ARGUMENT: return c->arg;
	case R_RESPONSE: return c->respAt < c->respCount ? c->resp[c->respAt++] : c->resp[0];
	case R_STATUS:
		return c->status | S_PRESENT | S_TX_EMPTY | (c->respAt < c->respCount ? S_RESPONSE : 0)
		     | (!c->writing && c->at < c->length ? S_RX_FULL : 0);
	default: return 0;
	}
}

void sdRegWrite(struct SdCard* c, uint32_t reg, uint32_t v) {
	switch (reg) {
	case R_TX:
		if (!c->writing || c->at + 4 > c->length) return;
		put32(c->buffer + c->at, v);
		c->at += 4;
		if (c->at < c->length) return;
		sectorWrite(c);
		if (c->many) {
			c->sector++;
			c->at = 0;
		}
		return;
	case R_COMMAND:
		if (v & C_WAKE) c->status |= S_COMMAND_DONE;   // the clocks a card needs before its first command
		if (v & C_RUN) command(c, v);
		return;
	case R_ARGUMENT: c->arg = v; return;
	case R_STATUS: c->status &= ~v; return;
	default: return;
	}
}

// Switched off and on: the card keeps what it holds
void sdReset(struct SdCard* c) {
	memset(c, 0, offsetof(struct SdCard, used));
}

// A crafted state's places brought into range
void sdLoaded(struct SdCard* c) {
	if (c->length > sizeof c->buffer) c->length = sizeof c->buffer;
	c->length &= ~3u;
	c->at &= ~3u;
	if (c->at > c->length) c->at = c->length;
	if (c->respCount > 4) c->respCount = 4;
	if (c->used > SD_POOL) c->used = SD_POOL;
	for (uint32_t i = 0; i < SD_SECTORS; i++) if (c->slot[i] > SD_POOL) c->slot[i] = 0;
}
