/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "plug.h"

#include "scramble.h"
#include "spg2xx/spg2xx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The families' screens, frame rates and sound rates: NTSC televisions, placeholders until each family's
// video and sound are written from its chip's documents.
static const struct PlugFamilyInfo families[PLUG_FAMILIES] = {
	[PLUG_FAMILY_SPG2XX] = { "SPG2xx", 320, 240, 60.0, 70312.5 },
	[PLUG_FAMILY_SPG110] = { "SPG110", 320, 240, 60.0, 70312.5 },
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
	p->fps = plugBoards[p->game.set->board].flags & PLUG_BOARD_PAL ? 50.0 : families[p->family].fps;
	if (p->family == PLUG_FAMILY_SPG2XX || p->family == PLUG_FAMILY_SPG110) {
		// A cartridge's ROM takes the program ROM's place. A software list's dump is loaded as it is, which
		// leaves its words already in host order
		bool const cart = p->game.region[PLUG_R_CART].size != 0;
		struct PlugRegionData const* rom = &p->game.region[cart ? PLUG_R_CART : PLUG_R_MAINCPU];
		bool swap = !cart;
		if (rom->size < 2) {
			// a flash chip's region, which MAME has big-endian: already in host words once loaded
			rom = &p->game.region[PLUG_R_FLASH];
			swap = false;
		}
		if (rom->size < 2) {
			snprintf(p->game.problem, sizeof p->game.problem, "the set has no program ROM");
			plugGameFree(&p->game);
			return false;
		}
		// MAME's µ'nSP map is big-endian, so its regions hold each word high byte first: turned around once
		// here for the CPU to read them as host words
		for (uint32_t i = 0; swap && i + 1 < rom->size; i += 2) {
			uint8_t const t = rom->data[i];
			rom->data[i] = rom->data[i + 1];
			rom->data[i + 1] = t;
		}
		if (!plugUnscramble((uint16_t*) rom->data, rom->size / 2, (enum PlugScramble) p->game.set->scramble)) {
			snprintf(p->game.problem, sizeof p->game.problem, "the program ROM can't be unscrambled");
			plugGameFree(&p->game);
			return false;
		}
		p->spg = malloc(sizeof *p->spg);
		if (!p->spg) {
			snprintf(p->game.problem, sizeof p->game.problem, "out of memory");
			plugGameFree(&p->game);
			return false;
		}
		if (!spgInit(p->spg, (uint16_t*) rom->data, rom->size / 2, &plugBoards[p->game.set->board],
		             &plugPorts[p->game.set->input],
		             p->game.set->serialPort,
		             p->game.set->pulse ? &plugPulses[p->game.set->pulse] : NULL, p->game.set->portChip,
		             p->family == PLUG_FAMILY_SPG110)) {
			snprintf(p->game.problem, sizeof p->game.problem, "out of memory");
			free(p->spg);
			p->spg = NULL;
			plugGameFree(&p->game);
			return false;
		}
		// Battery-kept RAM that the set gives first contents for, as a board leaves the factory
		struct PlugRegionData const* const nvram = &p->game.region[PLUG_R_NVRAM];
		if (nvram->size && p->spg->ram) {
			size_t const most = (size_t) p->spg->board->ramWords * 2;
			memcpy(p->spg->ram, nvram->data, nvram->size < most ? nvram->size : most);
		}
	}
	plugReset(p);
	return true;
}

void plugUnload(struct Plug* p) {
	if (p->spg) {
		spgFree(p->spg);
	}
	free(p->spg);
	p->spg = NULL;
	plugGameFree(&p->game);
}

void plugReset(struct Plug* p) {
	memset(p->picture, 0, sizeof p->picture);
	p->width = families[p->family].width;
	p->height = families[p->family].height;
	p->soundFrames = 0;
	p->frame = 0;
	p->soundCarry = 0;
	if (p->spg) {
		spgReset(p->spg);
	}
}

void plugRunFrame(struct Plug* p) {
	if (p->spg) {
		spgButtons(p->spg, p->buttons, p->stick);
		p->soundFrames = spgRunFrame(p->spg, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->frame++;
		return;
	}
	// A family not written yet: silence, as long as a frame lasts
	const struct PlugFamilyInfo* const f = &families[p->family];
	double const samples = f->soundRate / p->fps + p->soundCarry;
	size_t const whole = (size_t) samples;
	p->soundCarry = samples - (double) whole;
	p->soundFrames = whole < PLUG_SOUND_FRAMES ? whole : PLUG_SOUND_FRAMES;
	memset(p->sound, 0, p->soundFrames * 2 * sizeof *p->sound);
	p->frame++;
}

void* plugMemory(struct Plug* p, enum PlugMemory which, size_t* size) {
	if (p->spg) {
		if (which == PLUG_MEMORY_SAVE) {
			// What the board keeps: its EEPROM, or its RAM if a battery keeps that
			if (p->spg->board->flags & PLUG_BOARD_MICROWIRE) {
				*size = sizeof p->spg->s.microwire.data;
				return p->spg->s.microwire.data;
			}
			if (p->spg->board->eeprom) {
				*size = p->spg->s.eeprom.size;
				return p->spg->s.eeprom.data;
			}
			if (p->spg->board->flags & PLUG_BOARD_RAM_SAVED) {
				*size = p->spg->board->ramWords * 2;
				return p->spg->ram;
			}
			*size = 0;
			return NULL;
		}
		*size = sizeof p->spg->s.ram;
		return p->spg->s.ram;
	}
	*size = 0;
	return NULL;
}

// A state: "PLUG", its version, the set's name CRC, the frame count and the sound's carry, then the
// machine's
enum { STATE_VERSION = 2, STATE_SIZE = 4 + 4 + 4 + 8 + 8 };

size_t plugStateSize(const struct Plug* p) {
	return STATE_SIZE + (p->spg ? sizeof p->spg->s + p->spg->board->ramWords * 2 : 0);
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
	if (p->spg) {
		memcpy(data + STATE_SIZE, &p->spg->s, sizeof p->spg->s);
		memcpy(data + STATE_SIZE + sizeof p->spg->s, p->spg->ram, p->spg->board->ramWords * 2);
	}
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
	if (p->spg) {
		memcpy(&p->spg->s, data + STATE_SIZE, sizeof p->spg->s);
		memcpy(p->spg->ram, data + STATE_SIZE + sizeof p->spg->s, p->spg->board->ramWords * 2);
		spgLoaded(p->spg);
	}
	return true;
}
