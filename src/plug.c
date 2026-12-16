/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "plug.h"

#include <string.h>

// The families' screens, frame rates and sound rates: NTSC televisions, placeholders until each family's
// video and sound are written from its chip's documents.
static const struct PlugFamilyInfo families[PLUG_FAMILIES] = {
	[PLUG_FAMILY_SPG2XX] = { "SPG2xx", 320, 240, 60.0, 48000 },
	[PLUG_FAMILY_SPG110] = { "SPG110", 320, 240, 60.0, 48000 },
	[PLUG_FAMILY_GPL16250] = { "GPL16250", 320, 240, 60.0, 48000 },
	[PLUG_FAMILY_XAVIX] = { "XaviX", 256, 240, 60.0, 48000 },
	[PLUG_FAMILY_ELAN] = { "Elan", 256, 240, 60.0, 48000 },
	[PLUG_FAMILY_VT1682] = { "VT1682", 256, 240, 60.0, 48000 },
	[PLUG_FAMILY_SPG29X] = { "SPG29x", 320, 240, 60.0, 48000 },
	[PLUG_FAMILY_XAVIX2] = { "XaviX 2", 320, 240, 60.0, 48000 },
	[PLUG_FAMILY_GPARM] = { "GeneralPlus ARM", 320, 240, 60.0, 48000 },
	[PLUG_FAMILY_OTHER] = { "plug-and-play", 320, 240, 60.0, 48000 },
};

const struct PlugFamilyInfo* plugFamilyInfo(enum PlugFamily family) {
	return family < PLUG_FAMILIES ? &families[family] : NULL;
}

bool plugLoad(struct Plug* p, const char* path) {
	memset(p, 0, sizeof *p);
	if (!plugGameLoad(&p->game, path)) {
		return false;
	}
	p->family = (enum PlugFamily) p->game.set->family;
	plugReset(p);
	return true;
}

void plugUnload(struct Plug* p) {
	plugGameFree(&p->game);
}

void plugReset(struct Plug* p) {
	memset(p->picture, 0, sizeof p->picture);
	p->width = families[p->family].width;
	p->height = families[p->family].height;
	p->soundFrames = 0;
	p->frame = 0;
	p->soundCarry = 0;
}

void plugRunFrame(struct Plug* p) {
	// No family runs yet: a black screen and silence, as long as a frame lasts
	const struct PlugFamilyInfo* const f = &families[p->family];
	double const samples = f->soundRate / f->fps + p->soundCarry;
	size_t const whole = (size_t) samples;
	p->soundCarry = samples - (double) whole;
	p->soundFrames = whole < PLUG_SOUND_FRAMES ? whole : PLUG_SOUND_FRAMES;
	memset(p->sound, 0, p->soundFrames * 2 * sizeof *p->sound);
	p->frame++;
}

void* plugMemory(struct Plug* p, enum PlugMemory which, size_t* size) {
	(void) p;
	(void) which;
	*size = 0;
	return NULL;
}

// A state: "PLUG", its version, the set's name CRC, the frame count and the sound's carry, then the
// machine's
enum { STATE_VERSION = 1, STATE_SIZE = 4 + 4 + 4 + 8 + 8 };

size_t plugStateSize(const struct Plug* p) {
	(void) p;
	return STATE_SIZE;
}

static void put32(uint8_t* at, uint32_t v) {
	for (int i = 0; i < 4; i++) {
		at[i] = (uint8_t) (v >> 8 * i);
	}
}

static uint32_t get32(const uint8_t* at) {
	return (uint32_t) at[0] | (uint32_t) at[1] << 8 | (uint32_t) at[2] << 16 | (uint32_t) at[3] << 24;
}

void plugSave(const struct Plug* p, uint8_t* data) {
	memcpy(data, "PLUG", 4);
	put32(data + 4, STATE_VERSION);
	put32(data + 8, p->game.set->name);
	put32(data + 12, (uint32_t) p->frame);
	put32(data + 16, (uint32_t) (p->frame >> 32));
	memcpy(data + 20, &p->soundCarry, 8);
}

bool plugLoadState(struct Plug* p, const uint8_t* data, size_t size) {
	if (size < plugStateSize(p) || memcmp(data, "PLUG", 4) || get32(data + 4) != STATE_VERSION ||
		get32(data + 8) != p->game.set->name) {
		return false;
	}
	double carry;
	memcpy(&carry, data + 20, 8);
	// A crafted state's carry brought into range
	if (!(carry >= 0 && carry < 1)) {
		carry = 0;
	}
	p->frame = get32(data + 12) | (uint64_t) get32(data + 16) << 32;
	p->soundCarry = carry;
	return true;
}
