/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "plug.h"

#include "scramble.h"
#include "gpl/gpl.h"
#include "spg2xx/spg2xx.h"
#include "xavix/xavix.h"
#include "elan/elan.h"
#include "spg29x/spg29x.h"
#include "xavix2/xavix2.h"
#include "vt1682/vt1682.h"
#include "z80tv/z80tv.h"
#include "trkfldch/trkfldch.h"
#include "monkey/monkey.h"
#include "titan/titan.h"
#include "beena/beena.h"
#include "beena/book.h"
#include "gparm/gparm.h"
#include "w90/w90.h"
#include "pollux/pollux.h"
#include "pcf8563.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The families' screens, frame rates and sound rates: NTSC televisions, placeholders until each family's
// video and sound are written from its chip's documents.
static const struct PlugFamilyInfo families[PLUG_FAMILIES] = {
	[PLUG_FAMILY_SPG2XX] = { "SPG2xx", 320, 240, 60.0, 70312.5 },
	[PLUG_FAMILY_SPG110] = { "SPG110", 320, 240, 60.0, 70312.5 },
	[PLUG_FAMILY_GPL16250] = { "GPL16250", 320, 240, 60.0, 70312.5 },
	[PLUG_FAMILY_XAVIX] = { "XaviX", XAV_WIDTH, XAV_HEIGHT, 60.0, 21477272.0 / 512 },
	[PLUG_FAMILY_ELAN] = { "Elan", ELAN_WIDTH, ELAN_HEIGHT, 60.0, ELAN_SOUND_RATE },
	[PLUG_FAMILY_VT1682] = { "VT1682", VT_WIDTH, VT_HEIGHT, 60.0, 48000 },
	[PLUG_FAMILY_SPG29X] = { "SPG29x", S29_MAX_WIDTH, S29_MAX_HEIGHT, 60000.0 / 1001, S29_SOUND_RATE },
	[PLUG_FAMILY_XAVIX2] = { "XaviX 2", X2_WIDTH, X2_HEIGHT, 60.0, X2_SOUND_RATE },
	[PLUG_FAMILY_GPARM] = { "GeneralPlus ARM", 320, 240, 60.0, 70312.5 },
	[PLUG_FAMILY_POLLUX] = { "Pollux", PLX_WIDTH, PLX_HEIGHT, 60.0, PLX_SOUND_RATE },
	[PLUG_FAMILY_BEENA] = { "Beena", BEENA_WIDTH, BEENA_HEIGHT, 60.0, 44100 },
	[PLUG_FAMILY_OTHER] = { "plug-and-play", 320, 240, 60.0, 48000 },
};

const struct PlugFamilyInfo* plugFamilyInfo(enum PlugFamily family) {
	return family < PLUG_FAMILIES ? &families[family] : NULL;
}

// Frees what a failed load got and says why
static bool loadFail(struct Plug* p, const char* why) {
	plugGameFree(&p->game);
	free(p->bootRom);
	p->bootRom = NULL;
	snprintf(p->game.problem, sizeof p->game.problem, "%s", why);
	return false;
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
			return loadFail(p, "the set has no program ROM");
		}
		// MAME's µ'nSP map is big-endian, so its regions hold each word high byte first: turned around once
		// here for the CPU to read them as host words
		for (uint32_t i = 0; swap && i + 1 < rom->size; i += 2) {
			uint8_t const t = rom->data[i];
			rom->data[i] = rom->data[i + 1];
			rom->data[i + 1] = t;
		}
		if (!plugUnscramble((uint16_t*) rom->data, rom->size / 2, (enum PlugScramble) p->game.set->scramble)) {
			return loadFail(p, "the program ROM can't be unscrambled");
		}
		p->spg = malloc(sizeof *p->spg);
		if (!p->spg) {
			return loadFail(p, "out of memory");
		}
		if (!spgInit(p->spg, (uint16_t*) rom->data, rom->size / 2, &plugBoards[p->game.set->board],
		             &plugPorts[p->game.set->input],
		             p->game.set->serialPort,
		             p->game.set->pulse ? &plugPulses[p->game.set->pulse] : NULL, p->game.set->portChip,
		             p->game.set->pen ? &plugPens[p->game.set->pen] : NULL,
		             p->game.set->keys ? &plugKeys[p->game.set->keys] : NULL,
		             p->family == PLUG_FAMILY_SPG110)) {
			free(p->spg);
			p->spg = NULL;
			return loadFail(p, "out of memory");
		}
		p->touch = p->game.set->pen || (p->game.set->portChip & (PLUG_CHIP_TOUCH | PLUG_CHIP_CAMERA));
		if (p->game.set->portChip & PLUG_CHIP_DESK) {
			p->keyboard = PLUG_KEYBOARD_LAPTOP;
			p->spg->deskLayout = p->game.set->name == plugNameCrc("vtechtvsgr", 10) ? 1 : p->game.set->name == plugNameCrc("vtechtvssp", 10) ? 2 : 0;
		}
		// Battery-kept RAM that the set gives first contents for, as a board leaves the factory
		struct PlugRegionData const* const nvram = &p->game.region[PLUG_R_NVRAM];
		if (nvram->size && p->spg->ram) {
			size_t const most = (size_t) p->spg->board->ramWords * 2;
			memcpy(p->spg->ram, nvram->data, nvram->size < most ? nvram->size : most);
		}
	} else if (p->family == PLUG_FAMILY_GPL16250) {
		struct PlugRegionData* const rom = &p->game.region[PLUG_R_MAINCPU];
		bool const nand = (plugBoards[p->game.set->board].flags & PLUG_BOARD_NAND) != 0;
		bool const spi = (plugBoards[p->game.set->board].flags & PLUG_BOARD_SPI) != 0;
		if (spi || (nand && !(plugBoards[p->game.set->board].flags & PLUG_BOARD_GPL_B))) {
			// The GPL16250VA's boot ROM, which loads the program from the flash: MAME's device archive
			free(p->bootRom);
			p->bootRom = plugBesideFile(path, "gpl16250va", 0xFC4D0E32, 0x20000);
			if (!p->bootRom) {
				p->bootRom = plugBesideFile(path, "gpl16250va", 0x975ECE00, 0x20000);
			}
			if (!p->bootRom) {
				return loadFail(p, "the chip's boot ROM, gpl16250va.zip, isn't beside the set");
			}
		}
		struct PlugRegionData const* const pages = &p->game.region[p->game.region[PLUG_R_NANDROM].size ? PLUG_R_NANDROM : PLUG_R_NAND];
		if (nand && pages->size < 2) {
			return loadFail(p, "the set has no NAND flash");
		}
		if (!nand && rom->size < 2) {
			return loadFail(p, "the set has no program ROM");
		}
		for (uint32_t i = 0; i + 1 < rom->size; i += 2) {
			uint8_t const t = rom->data[i];
			rom->data[i] = rom->data[i + 1];
			rom->data[i + 1] = t;
		}
		if (!plugUnscramble((uint16_t*) rom->data, rom->size / 2, (enum PlugScramble) p->game.set->scramble)) {
			return loadFail(p, "the program ROM can't be unscrambled");
		}
		p->gpl = malloc(sizeof *p->gpl);
		if (!p->gpl || !gplInit(p->gpl, (const uint16_t*) rom->data, rom->size / 2, &plugBoards[p->game.set->board],
		                        &plugPorts[p->game.set->input])) {
			if (p->gpl) {
				gplFree(p->gpl);
			}
			free(p->gpl);
			p->gpl = NULL;
			return loadFail(p, "out of memory");
		}
		p->touch = plugPorts[p->game.set->input].across[0] != 0;
		// A software list's dump is loaded as it is, which leaves its words already in host order
		struct PlugRegionData const* const cart = &p->game.region[PLUG_R_CART];
		if (cart->size >= 2) {
			gplCart(p->gpl, (const uint16_t*) cart->data, cart->size / 2);
		}
		p->gpl->motionUnit = p->game.set->name == plugNameCrc("pocketmr", 8);
		p->gpl->figureStand = p->game.set->name == plugNameCrc("beambox", 7);
		p->gpl->wiredGun = p->game.set->name == plugNameCrc("lazertag", 8);
		p->touch = p->touch || p->gpl->wiredGun || p->gpl->motionUnit;
		if (p->game.set->machine == plugNameCrc("mobigo", 6) || p->game.set->machine == plugNameCrc("mobigo2", 7)) {
			p->gpl->handheld = p->game.set->machine == plugNameCrc("mobigo2", 7) ? 3 : p->game.set->name == plugNameCrc("mobigof", 7) ? 2 : 1;
			p->touch = true;
			p->keyboard = PLUG_KEYBOARD_HANDHELD;
		}
		if (nand) {
			gplNand(p->gpl, pages->data, pages->size, (const uint16_t*) p->bootRom);
			if (p->gpl->handheld == 3 || p->gpl->motionUnit) {   // one hands a chosen game over through the flash, one saves to it
				p->gpl->nandPoolSize = GPL_NAND_POOL * 64 * (p->gpl->board->flags & PLUG_BOARD_NAND_128 ? 2176 : 2112);
				p->gpl->nandPool = calloc(1, p->gpl->nandPoolSize + GPL_NAND_MAP);
				if (!p->gpl->nandPool) {
					p->gpl->nandPoolSize = 0;
				}
			}
		}
		if (spi) {
			gplSpi(p->gpl, rom->data, rom->size, (const uint16_t*) p->bootRom);
		}
		// An SPI flash beside the program ROM, its words turned as the ROM's are
		struct PlugRegionData* const beside = &p->game.region[PLUG_R_SPI];
		if (!spi && beside->size >= 2) {
			for (uint32_t i = 0; i + 1 < beside->size; i += 2) {
				uint8_t const t = beside->data[i];
				beside->data[i] = beside->data[i + 1];
				beside->data[i + 1] = t;
			}
			p->gpl->flash = beside->data;
			p->gpl->flashSize = beside->size;
		}
	} else if (p->family == PLUG_FAMILY_XAVIX) {
		struct PlugRegionData const* const rom = &p->game.region[PLUG_R_BIOS];
		if (rom->size < 2) {
			return loadFail(p, "the set has no program ROM");
		}
		p->xav = malloc(sizeof *p->xav);
		if (!p->xav || !xavInit(p->xav, rom->data, rom->size, p->game.set->name, p->game.set->machine, p->game.set->ports,
		                       &plugPorts[p->game.set->input])) {
			free(p->xav);
			p->xav = NULL;
			return loadFail(p, "out of memory");
		}
		struct PlugRegionData const* const cart = &p->game.region[PLUG_R_CART];
		if (cart->size && !xavCart(p->xav, cart->data, cart->size, plugBoards[p->game.set->board].eeprom)) {
			xavFree(p->xav);
			free(p->xav);
			p->xav = NULL;
			return loadFail(p, "out of memory");
		}
		struct PlugRegionData const* const extra = &p->game.region[PLUG_R_EXTRA];
		xavExtra(p->xav, extra->data, extra->size);
		struct PlugRegionData const* const drawings = &p->game.region[PLUG_R_DATA];
		if (p->xav->flash && drawings->size) {
			memcpy(p->xav->flash, drawings->data, drawings->size < XAV_FLASH ? drawings->size : XAV_FLASH);
		}
		// An EEPROM the set gives first contents for, as the board leaves the factory
		struct PlugRegionData const* const i2c = &p->game.region[PLUG_R_I2CMEM];
		if (i2c->size && p->xav->extraEeprom == 2) {
			memcpy(p->xav->s.eeprom64.data, i2c->data, i2c->size < I2CMEM64_MAX ? i2c->size : I2CMEM64_MAX);
		} else if (i2c->size) {
			memcpy(p->xav->s.eeprom.data, i2c->data, i2c->size < I2CMEM_MAX ? i2c->size : I2CMEM_MAX);
		}
		p->fps = p->xav->pal ? 50.0 : 60.0;
		p->touch = p->xav->gun != 0;
		p->keyboard = p->xav->keyboard ? PLUG_KEYBOARD_LAPTOP : PLUG_KEYBOARD_NONE;
	} else if (p->family == PLUG_FAMILY_VT1682) {
		struct PlugRegionData const* const rom = &p->game.region[PLUG_R_MAINROM];
		struct PlugRegionData const* const eeprom = &p->game.region[PLUG_R_SEEPROM];
		if (rom->size < 0x80000) {
			return loadFail(p, "the set has no program ROM");
		}
		p->vt = malloc(sizeof *p->vt);
		if (!p->vt || !vtInit(p->vt, rom->data, rom->size, p->game.set->machine, p->game.set->init,
		                      p->game.set->ports, eeprom->data, eeprom->size)) {
			free(p->vt);
			p->vt = NULL;
			return loadFail(p, "out of memory");
		}
		p->keyboard = p->vt->link ? PLUG_KEYBOARD_LINKED : p->vt->eeprom > I2CMEM_MAX ? PLUG_KEYBOARD_TOY : PLUG_KEYBOARD_NONE;
		p->fps = p->vt->pal ? 50.007 : 60.0;
	} else if (p->family == PLUG_FAMILY_ELAN) {
		// The program ROM, or the quiz console's built-in one, which it runs with no cartridge in
		struct PlugRegionData const* rom = &p->game.region[PLUG_R_BIOS];
		if (rom->size < 0x2000) {
			rom = &p->game.region[PLUG_R_MAINCPU];
		}
		if (rom->size < 0x2000) {
			return loadFail(p, "the set has no program ROM");
		}
		p->elan = malloc(sizeof *p->elan);
		if (!p->elan || !elanInit(p->elan, rom->data, rom->size, p->game.set->machine, p->game.set->init,
		                          p->game.set->ports, &plugPorts[p->game.set->input])) {
			free(p->elan);
			p->elan = NULL;
			return loadFail(p, "out of memory");
		}
		p->fps = p->elan->fps;
		p->touch = p->elan->gun;
	} else if (p->family == PLUG_FAMILY_XAVIX2) {
		struct PlugRegionData const* const rom = &p->game.region[PLUG_R_MAINCPU];
		if (rom->size < 0x100) {
			return loadFail(p, "the set has no program ROM");
		}
		p->x2 = malloc(sizeof *p->x2);
		if (!p->x2 || !x2Init(p->x2, rom->data, rom->size, p->game.set->name, p->game.set->ports)) {
			free(p->x2);
			p->x2 = NULL;
			return loadFail(p, "out of memory");
		}
		p->fps = x2Rate(p->x2);
		p->keyboard = x2Letters(p->x2) ? PLUG_KEYBOARD_KANA : PLUG_KEYBOARD_NONE;
	} else if (p->family == PLUG_FAMILY_SPG29X) {
		struct PlugRegionData const* const bios = &p->game.region[PLUG_R_BIOS];
		struct PlugRegionData const* const nand = &p->game.region[PLUG_R_NAND];
		struct PlugRegionData const* const ext = &p->game.region[PLUG_R_EXTROM];
		struct PlugRegionData const* const in = &p->game.region[PLUG_R_SPG290];
		struct PlugRegionData const* const seeprom = &p->game.region[PLUG_R_SEEPROM];
		if (!bios->size && !nand->size && !ext->size) {
			return loadFail(p, "the set has no program ROM");
		}
		p->s29 = malloc(sizeof *p->s29);
		if (!p->s29 || !s29Init(p->s29, bios->size ? bios->data : NULL, bios->size, nand->size ? nand->data : NULL,
		                        nand->size, ext->size ? ext->data : NULL, ext->size, in->size ? in->data : NULL, in->size,
		                        seeprom->size ? seeprom->data : NULL, seeprom->size)) {
			free(p->s29);
			p->s29 = NULL;
			return loadFail(p, "out of memory");
		}
		p->touch = p->s29->i2cBytes;   // the light-gun units: a press aims there and pulls the trigger
		p->fps = 60000.0 / 1001;
	} else if (p->family == PLUG_FAMILY_OTHER && (p->game.set->machine == plugNameCrc("tvgame", 6) ||
	                                              p->game.set->machine == plugNameCrc("mmahjong", 8))) {
		bool const mahjong = p->game.set->machine == plugNameCrc("mmahjong", 8);
		struct PlugRegionData const* const rom = &p->game.region[PLUG_R_MAINCPU];
		struct PlugRegionData const* const tiles = &p->game.region[PLUG_R_TILES];
		if (rom->size < 0x1000 || (mahjong && tiles->size < 0x800)) {
			return loadFail(p, "the set has no program ROM");
		}
		p->ztv = malloc(sizeof *p->ztv);
		if (!p->ztv || !z80tvInit(p->ztv, mahjong ? Z80TV_MAHJONG : Z80TV_GAME, rom->data, rom->size, tiles->data, tiles->size)) {
			free(p->ztv);
			p->ztv = NULL;
			return loadFail(p, "out of memory");
		}
		p->fps = p->ztv->fps;
	} else if (p->family == PLUG_FAMILY_OTHER && p->game.set->machine == plugNameCrc("trkfldch", 8)) {
		struct PlugRegionData const* const rom = &p->game.region[PLUG_R_MAINCPU];
		if (rom->size < 0x10000) {
			return loadFail(p, "the set has no program ROM");
		}
		p->trk = malloc(sizeof *p->trk);
		// (MAME gives one set another's ports)
		uint32_t const own = plugNameCrc("senspid", 7), ports = p->game.set->name == own ? own : p->game.set->ports;
		if (!p->trk || !trkInit(p->trk, rom->data, rom->size, ports)) {
			free(p->trk);
			p->trk = NULL;
			return loadFail(p, "out of memory");
		}
		p->fps = 60.0;
	} else if (p->family == PLUG_FAMILY_OTHER && (p->game.set->machine == plugNameCrc("myaatari", 8) ||
	                                              p->game.set->machine == plugNameCrc("mk3b_soc", 8))) {
		struct PlugRegionData const* const nor = &p->game.region[PLUG_R_NORFLASH];
		struct PlugRegionData const* const rom = nor->size ? nor : &p->game.region[PLUG_R_MAINCPU];
		if (rom->size < 0x10000) {
			return loadFail(p, "the set has no program ROM");
		}
		static struct { char const* set; enum MonkeyPads pads; } const units[] = {
			{ "kuniotv", MONKEY_PADS_SERIAL }, { "rs70_648", MONKEY_PADS_MEGA }, { "myaatari", MONKEY_PADS_WIRED }, { "afbp4", MONKEY_PADS_OWN },
		};
		enum MonkeyPads pads = MONKEY_PADS_SCANNED;
		for (size_t i = 0; i < sizeof units / sizeof *units; i++) {
			if (p->game.set->name == plugNameCrc(units[i].set, strlen(units[i].set))) pads = units[i].pads;
		}
		p->monkey = malloc(sizeof *p->monkey);
		if (!p->monkey || !monkeyInit(p->monkey, rom->data, rom->size, pads)) {
			free(p->monkey);
			p->monkey = NULL;
			return loadFail(p, "out of memory");
		}
		p->fps = 60.0;
	} else if (p->family == PLUG_FAMILY_BEENA) {
		struct PlugRegionData const* const r = p->game.region;
		if (r[PLUG_R_MAINCPU].size < 0x20000) {
			return loadFail(p, "the set has no start-up ROM");
		}
		p->beena = malloc(sizeof *p->beena);
		if (!p->beena || !beenaInit(p->beena, r[PLUG_R_MAINCPU].data, r[PLUG_R_MIDIPCM].size >= 0x8000 ? r[PLUG_R_MIDIPCM].data : NULL)) {
			free(p->beena);
			p->beena = NULL;
			return loadFail(p, "out of memory");
		}
		beenaRom(p->beena, r[PLUG_R_MAINBOARD_ROM].data, r[PLUG_R_MAINBOARD_ROM].size, 8);
		beenaRom(p->beena, r[PLUG_R_FLASH_ROM].data, r[PLUG_R_FLASH_ROM].size, 10);
		beenaRom(p->beena, r[PLUG_R_CART].data, r[PLUG_R_CART].size, r[PLUG_R_MAINBOARD_ROM].size ? 10 : 0);
		static uint16_t const car[6] = { PLUG_LEFT, PLUG_DOWN, PLUG_RIGHT, PLUG_X, PLUG_B, PLUG_A }, three[6] = { PLUG_A, PLUG_B, PLUG_X };
		p->beena->keys = r[PLUG_R_MAINBOARD_ROM].size ? car : r[PLUG_R_FLASH_ROM].size ? three : NULL;
		for (const struct PlugReader* c = plugReaders; c->set; c++) {
			if (c->set == p->game.set->name) p->beena->reader = c;
		}
		p->book = p->beena->keys ? NULL : beenaBookOpen(path, NULL);
		p->cards = p->beena->reader ? beenaBookOpen(path, p->beena->reader) : NULL;
		p->touch = !p->beena->keys;
		p->fps = 60.0;
	} else if (p->family == PLUG_FAMILY_OTHER && p->game.set->machine == plugNameCrc("titan_soc", 9)) {
		struct PlugRegionData const* const serial = &p->game.region[PLUG_R_SERIAL];
		struct PlugRegionData const* const rom = serial->size ? serial : &p->game.region[PLUG_R_FLASH];
		if (rom->size < 0x10000) {
			return loadFail(p, "the set has no program ROM");
		}
		p->titan = malloc(sizeof *p->titan);
		if (!p->titan || !titanInit(p->titan, rom->data, rom->size, serial->size ? 16 << 20 : 2 << 20)) {
			free(p->titan);
			p->titan = NULL;
			return loadFail(p, "out of memory");
		}
		if (serial->size) {
			titanNand(p->titan, p->game.region[PLUG_R_FLASH].data, p->game.region[PLUG_R_FLASH].size);
		}
		p->keyboard = PLUG_KEYBOARD_KEYPAD;
		p->fps = 60.0;
	} else if (p->family == PLUG_FAMILY_GPARM && p->game.set->name == plugNameCrc("kidizmb", 7)) {   // listed there, but another chip
		struct PlugRegionData const* const nand = &p->game.region[PLUG_R_NAND];
		p->w90 = malloc(sizeof *p->w90);
		if (!p->w90 || !w90Init(p->w90, nand->data, nand->size)) {
			bool const none = !p->w90;
			free(p->w90);
			p->w90 = NULL;
			return loadFail(p, none ? "out of memory" : "the set has no program ROM");
		}
		p->fps = 60.0;
	} else if (p->family == PLUG_FAMILY_POLLUX) {
		struct PlugRegionData const* const nand = &p->game.region[PLUG_R_BIOS];
		struct PlugRegionData const* const cart = &p->game.region[PLUG_R_CART];
		if (nand->size != (size_t) PLX_BLOCKS * PLX_BLOCK) {
			return loadFail(p, "the console's own archive is missing: put it beside the cartridge's");
		}
		p->plx = malloc(sizeof *p->plx);
		if (!p->plx || !plxInit(p->plx, nand->data, nand->size, cart->data, cart->size)) {
			free(p->plx);
			p->plx = NULL;
			return loadFail(p, "out of memory");
		}
		p->fps = 60.0;
	} else if (p->family == PLUG_FAMILY_GPARM) {
		struct PlugRegionData const* const spi = &p->game.region[PLUG_R_SPI];
		struct PlugRegionData const* const nand = &p->game.region[PLUG_R_NAND];
		if (spi->size < 0x1000 && nand->size < 0x1000) {
			return loadFail(p, "the set has no flash");
		}
		p->gparm = malloc(sizeof *p->gparm);
		if (!p->gparm || !gpArmInit(p->gparm, spi->size ? spi->data : NULL, spi->size, nand->size ? nand->data : NULL, nand->size,
		                                p->game.set->portChip & PLUG_CHIP_CLOCK, p->game.set->portChip & PLUG_CHIP_BUS_TURNED,
		                                p->game.set->portChip & PLUG_CHIP_CARD, p->game.set->portChip & PLUG_CHIP_ON_ITS_SIDE,
		                                p->game.set->portChip & PLUG_CHIP_OTHER_SIDE, p->game.set->portChip & PLUG_CHIP_CELL,
		                                p->game.set->portChip & PLUG_CHIP_LOCK, p->game.set->portChip & PLUG_CHIP_FRAME_PULSE,
		                                p->game.set->portChip & (PLUG_CHIP_LENS | PLUG_CHIP_LENS_BESIDE),
		                                p->game.set->pen ? &plugPens[p->game.set->pen] : NULL,
		                                p->game.set->pins ? &plugPins[p->game.set->pins] : NULL)) {
			free(p->gparm);
			p->gparm = NULL;
			return loadFail(p, "out of memory");
		}
		p->gparm->cameraBeside = p->game.set->portChip & PLUG_CHIP_LENS_BESIDE;
		p->touch = p->game.set->pen || (p->gparm->pins && p->gparm->pins->chip >= 4 && p->gparm->pins->chip != 7);
		p->keyboard = p->gparm->typing ? PLUG_KEYBOARD_LAPTOP : PLUG_KEYBOARD_NONE;
		p->fps = 60.0;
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
	if (p->gpl) {
		gplFree(p->gpl);
	}
	free(p->gpl);
	p->gpl = NULL;
	p->touch = false;
	if (p->xav) {
		xavFree(p->xav);
	}
	free(p->xav);
	p->xav = NULL;
	if (p->vt) {
		vtFree(p->vt);
	}
	free(p->vt);
	p->vt = NULL;
	if (p->elan) {
		elanFree(p->elan);
	}
	free(p->elan);
	p->elan = NULL;
	if (p->x2) {
		x2Free(p->x2);
	}
	free(p->x2);
	p->x2 = NULL;
	if (p->s29) {
		s29Free(p->s29);
	}
	free(p->s29);
	p->s29 = NULL;
	free(p->ztv);
	p->ztv = NULL;
	if (p->monkey) monkeyFree(p->monkey);
	free(p->monkey);
	p->monkey = NULL;
	beenaBookClose(p->book);
	beenaBookClose(p->cards);
	p->book = p->cards = NULL;
	if (p->beena) beenaFree(p->beena);
	free(p->beena);
	p->beena = NULL;
	if (p->titan) titanFree(p->titan);
	free(p->titan);
	p->titan = NULL;
	free(p->w90);
	p->w90 = NULL;
	if (p->plx) plxFree(p->plx);
	free(p->plx);
	p->plx = NULL;
	free(p->trk);
	p->trk = NULL;
	if (p->gparm) {
		gpArmFree(p->gparm);
	}
	free(p->gparm);
	p->gparm = NULL;
	free(p->bootRom);
	p->bootRom = NULL;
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
	if (p->gpl) {
		gplReset(p->gpl);
	}
	if (p->xav) {
		xavReset(p->xav, false);
	}
	if (p->vt) {
		vtReset(p->vt);
	}
	if (p->elan) {
		elanReset(p->elan);
	}
	if (p->s29) {
		s29Reset(p->s29);
	}
	if (p->x2) {
		x2Reset(p->x2);
	}
	if (p->trk) {
		trkReset(p->trk);
	}
	if (p->w90) {
		w90Reset(p->w90);
		p->width = W90_WIDTH;
		p->height = W90_HEIGHT;
	}
	if (p->plx) {   // what it has written to its flash stays
		plxReset(p->plx);
	}
	if (p->gparm) {
		gpArmReset(p->gparm);
	}
	if (p->monkey) {
		monkeyReset(p->monkey);
		p->width = p->monkey->width;
		p->height = p->monkey->height;
	}
	if (p->beena) {
		beenaReset(p->beena);
	}
	if (p->titan) {
		titanReset(p->titan);
		p->width = TITAN_WIDTH;
		p->height = TITAN_HEIGHT;
	}
	if (p->ztv) {
		z80tvReset(p->ztv);
		p->width = p->ztv->width;
		p->height = p->ztv->height;
	}
}

void plugClock(struct Plug* p, uint32_t seconds) {
	if (p->beena) {
		p->beena->s.began = seconds - (uint32_t) (p->beena->s.frames / 60);
	}
	// Two units' programs only show the time and the weekday, which one counts from Monday, and take 99 for the year as the
	// mark of a clock that has been set
	bool const rotom = p->gparm && p->game.set->name == plugNameCrc("rotom2", 6);
	uint8_t* const r = p->gpl && p->gpl->motionUnit ? p->gpl->s.dayClock.data : p->gparm && p->gparm->clockChip ? p->gparm->s.clock.data : NULL;
	if (r) {
		pcf8563Set(r, seconds);
		if (p->gpl) r[6] = (uint8_t) ((r[6] + 6) % 7);
		if (p->gpl || rotom) r[8] = 0x99;
	} else if (p->gparm && p->gparm->oldNand) {
		ds1337Set(p->gparm->s.clock.data, seconds);
	}
}

bool plugSecondPlayer(const struct Plug* p) {
	return p->xav && (p->xav->gun == 1 || xavSecondHears(p->xav));
}

bool plugStickUsed(const struct Plug* p) {
	const struct PlugSet* const set = p->game.set;
	if (p->beena) {
		return !p->beena->keys;
	}
	if (p->spg) {
		const struct PlugBoard* const b = &plugBoards[set->board];
		return b->stickX || b->stickY || b->pedals || p->spg->pen ||
			(p->spg->portChip & (PLUG_CHIP_MOUSE | PLUG_CHIP_TOUCH | PLUG_CHIP_CAMERA | PLUG_CHIP_DESK));
	}
	if (p->gpl) {
		return gplStickUsed(p->gpl);
	}
	if (p->xav) {
		return p->xav->camera || p->xav->feet || p->xav->drawing || p->xav->mouse || p->xav->gun || p->xav->bat;
	}
	if (p->elan) {
		return p->elan->gun;
	}
	if (p->x2) {
		return x2Hands(p->x2);
	}
	if (p->s29) {
		return p->s29->i2cBytes; // the light-gun units' camera
	}
	if (p->vt) {
		return p->vt->eeprom > I2CMEM_MAX; // the keyboard toys' mouse
	}
	if (p->gparm) {
		return p->touch || (p->gparm->pins && p->gparm->pins->mouse);
	}
	return false;
}

void plugRunFrame(struct Plug* p) {
	if (p->spg) {
		p->spg->plainSpeech = p->plainSpeech;
		p->spg->typed = p->typed;
		spgButtons(p->spg, p->buttons, p->stick);
		p->soundFrames = spgRunFrame(p->spg, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->frame++;
		return;
	}
	if (p->gpl) {
		p->gpl->typed = p->typed;
		gplButtons(p->gpl, p->buttons, p->stick);
		p->soundFrames = gplRunFrame(p->gpl, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = p->gpl->width;
		p->height = p->gpl->height;
		if (p->gpl->motionUnit && p->width == 320 && p->height == 240) {   // a quarter turn to the left
			memcpy(p->gpl->turned, p->picture, sizeof p->gpl->turned);
			for (unsigned y = 0; y < 240; y++) for (unsigned x = 0; x < 320; x++) p->picture[(319 - x) * 240 + y] = p->gpl->turned[y * 320 + x];
			p->width = 240;
			p->height = 320;
		}
		p->frame++;
		return;
	}
	if (p->xav) {
		p->xav->typed = p->typed;
		xavButtons(p->xav, p->buttons, p->stick);
		xavSecond(p->xav, p->buttons2, p->stick2);
		p->soundFrames = xavRunFrame(p->xav, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = p->xav->width;
		p->frame++;
		return;
	}
	if (p->vt) {
		p->vt->typed = p->typed;
		vtButtons(p->vt, p->buttons, p->stick);
		p->soundFrames = vtRunFrame(p->vt, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->frame++;
		return;
	}
	if (p->elan) {
		elanButtons(p->elan, p->buttons, p->stick);
		p->soundFrames = elanRunFrame(p->elan, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->frame++;
		return;
	}
	if (p->x2) {
		p->x2->typed = p->typed;
		x2Buttons(p->x2, p->buttons, p->stick);
		p->soundFrames = x2RunFrame(p->x2, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = p->x2->width;
		p->height = p->x2->height;
		p->frame++;
		return;
	}
	if (p->s29) {
		s29Buttons(p->s29, p->buttons, p->stick);
		p->soundFrames = s29RunFrame(p->s29, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = p->s29->width;
		p->height = p->s29->height;
		p->frame++;
		return;
	}
	if (p->w90) {
		w90Buttons(p->w90, p->buttons);
		p->soundFrames = w90RunFrame(p->w90, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = W90_WIDTH;
		p->height = W90_HEIGHT;
		p->frame++;
		return;
	}
	if (p->plx) {
		static const uint16_t keys[12] = { PLX_UP, PLX_DOWN, PLX_LEFT, PLX_RIGHT, PLX_A, PLX_B, PLX_HINT, PLX_LIGHT, PLX_L, PLX_R, PLX_PAUSE, PLX_MENU };
		p->plx->keys = 0;
		for (unsigned i = 0; i < 12; i++) {
			if (p->buttons >> i & 1) p->plx->keys |= keys[i];
		}
		if (p->buttons & PLUG_L2) p->plx->keys |= PLX_POWER;
		p->soundFrames = plxRunFrame(p->plx, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->frame++;
		return;
	}
	if (p->gparm) {
		p->gparm->typed = p->typed;
		gpArmButtons(p->gparm, p->buttons, p->stick);
		p->soundFrames = gpArmRunFrame(p->gparm, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = p->gparm->width;
		p->height = p->gparm->height;
		p->frame++;
		return;
	}
	if (p->trk) {
		trkButtons(p->trk, p->buttons);
		p->soundFrames = trkRunFrame(p->trk, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->frame++;
		return;
	}
	if (p->monkey) {
		p->monkey->buttons = p->buttons;
		p->soundFrames = monkeyRunFrame(p->monkey, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = p->monkey->width;
		p->height = p->monkey->height;
		p->frame++;
		return;
	}
	if (p->beena) {
		p->beena->buttons = p->buttons;
		p->beena->stick[0] = p->stick[0];
		p->beena->stick[1] = p->stick[1];
		p->soundFrames = beenaRunFrame(p->beena, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->width = p->beena->width;
		p->height = p->beena->height;
		const struct BeenaState* const s = &p->beena->s;
		if (s->onBook && !p->book) {
			beenaPenDraw(s->pen[0], s->pen[1], p->buttons & (PLUG_A | PLUG_POINT), p->picture, p->width, p->height);
		} else if (!s->onBook && s->penShown && !(p->buttons & PLUG_POINT)) {
			beenaPenDraw(s->pen[0], s->pen[1], p->buttons & PLUG_A, p->picture, p->width, p->height);
		} else if (s->onBook) {
			beenaBookDraw(p->book, s->page, s->pen[0], s->pen[1], p->buttons & (PLUG_A | PLUG_POINT), p->picture, p->width, p->height);
			if (getenv("PLUG_BOOK_WAIT")) beenaBookWait(p->book);
		}
		if (p->cards && s->reader.shown) {
			beenaCardDraw(p->cards, s->reader.card, s->reader.stage, p->picture, p->width, p->height);
			if (getenv("PLUG_BOOK_WAIT")) beenaBookWait(p->cards);
		}
		p->frame++;
		return;
	}
	if (p->titan) {
		p->titan->buttons = p->buttons;
		p->titan->typed = p->typed;
		p->soundFrames = titanRunFrame(p->titan, p->picture, p->sound, PLUG_SOUND_FRAMES);
		p->frame++;
		return;
	}
	if (p->ztv) {
		z80tvButtons(p->ztv, p->buttons);
		p->soundFrames = z80tvRunFrame(p->ztv, p->picture, p->sound, PLUG_SOUND_FRAMES);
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
	if (p->xav) {
		if (which == PLUG_MEMORY_SAVE) {
			if (p->xav->extraEeprom == 2) {
				*size = sizeof p->xav->s.eeprom64.data;
				return p->xav->s.eeprom64.data;
			}
			if (p->xav->cartEeprom) {
				*size = p->xav->cartEeprom;
				return p->xav->s.cartEeprom.data;
			}
			if (p->xav->flash) {
				*size = XAV_FLASH;
				return p->xav->flash;
			}
			if (p->xav->eeprom) {
				*size = p->xav->eeprom;
				return p->xav->s.eeprom.data;
			}
			if (p->xav->nvram) {
				*size = 0x1000;
				return p->xav->s.ram + 0x3000;
			}
			*size = 0;
			return NULL;
		}
		*size = sizeof p->xav->s.ram;
		return p->xav->s.ram;
	}
	if (p->vt) {
		if (which == PLUG_MEMORY_SAVE) {
			if (p->vt->flash) {
				*size = VT_FLASH;
				return p->vt->flash;
			}
			*size = p->vt->eeprom;
			return p->vt->eeprom > I2CMEM_MAX ? p->vt->s.eeprom64.data : p->vt->eeprom ? p->vt->s.eeprom.data : NULL;
		}
		*size = sizeof p->vt->s.ram;
		return p->vt->s.ram;
	}
	if (p->x2) {
		if (which == PLUG_MEMORY_SAVE) {
			return x2Eeprom(p->x2, size);
		}
		*size = sizeof p->x2->s.ram;
		return p->x2->s.ram;
	}
	if (p->s29 && which == PLUG_MEMORY_SAVE && (p->s29->i2cBytes || p->s29->eepromB)) {   // the boards with an EEPROM
		*size = p->s29->s.eeprom.size;
		return p->s29->s.eeprom.data;
	}
	if (p->s29 && which != PLUG_MEMORY_SAVE) {
		*size = p->s29->ramSize;
		return p->s29->ram;
	}
	if (p->w90 && which != PLUG_MEMORY_SAVE) {
		*size = W90_SDRAM;
		return p->w90->s.sdram;
	}
	if (p->plx) {
		*size = which == PLUG_MEMORY_SAVE ? sizeof *p->plx->flash : PLX_RAM;
		return which == PLUG_MEMORY_SAVE ? (void*) p->plx->flash : p->plx->ram;
	}
	if (p->monkey && which != PLUG_MEMORY_SAVE) {
		*size = p->monkey->sdramSize;
		return p->monkey->sdram;
	}
	if (p->beena) {
		*size = which == PLUG_MEMORY_SAVE ? p->beena->s.eeprom.size : BEENA_RAM;
		return which == PLUG_MEMORY_SAVE ? p->beena->s.eeprom.data : p->beena->ram;
	}
	if (p->titan && which != PLUG_MEMORY_SAVE) {
		*size = p->titan->sdramSize;
		return p->titan->sdram;
	}
	if (p->trk && which != PLUG_MEMORY_SAVE) {
		*size = sizeof p->trk->s.ram;
		return p->trk->s.ram;
	}
	if (p->ztv && which != PLUG_MEMORY_SAVE) {
		*size = p->ztv->kind == Z80TV_GAME ? 0x4000 : 0x400;
		return p->ztv->s.ram;
	}
	if (p->elan && which != PLUG_MEMORY_SAVE) {
		*size = sizeof p->elan->s.ram;
		return p->elan->s.ram;
	}
	if (p->gparm && p->gparm->sdram && which == PLUG_MEMORY_SAVE && p->gparm->flashSize) {   // these programs save to their flash
		*size = p->gparm->flashSize;
		return p->gparm->flash;
	}
	if (p->gpl && which == PLUG_MEMORY_SAVE && p->gpl->nandPool) {
		*size = p->gpl->nandPoolSize + GPL_NAND_MAP;
		return p->gpl->nandPool;
	}
	if (p->gpl && which == PLUG_MEMORY_SAVE) {
		*size = p->gpl->board->eeprom;
		return p->gpl->board->eeprom ? p->gpl->s.eeprom.data : NULL;
	}
	if (p->gpl) {
		*size = sizeof p->gpl->s.ram;
		return p->gpl->s.ram;
	}
	*size = 0;
	return NULL;
}

// A state: "PLUG", its version, the set's name CRC, the frame count and the sound's carry, then the
// machine's
enum { STATE_VERSION = 3, STATE_SIZE = 4 + 4 + 4 + 8 + 8 };

size_t plugStateSize(const struct Plug* p) {
	return STATE_SIZE + (p->spg ? sizeof p->spg->s + p->spg->board->ramWords * 2 : 0) +
	       (p->gpl ? sizeof p->gpl->s + (p->gpl->csRam ? p->gpl->csRamWords * 2 : 0) + p->gpl->nandPoolSize : 0) +
	       (p->xav ? sizeof p->xav->s + p->xav->extRamSize : 0) + (p->vt ? sizeof p->vt->s + (p->vt->flash ? VT_FLASH : 0) : 0) +
	       (p->elan ? sizeof p->elan->s : 0) + (p->x2 ? sizeof p->x2->s : 0) +
	       (p->s29 ? sizeof p->s29->s + p->s29->ramSize : 0) + (p->ztv ? sizeof p->ztv->s : 0) +
	       (p->trk ? sizeof p->trk->s : 0) + (p->monkey ? sizeof p->monkey->s + p->monkey->sdramSize + MONKEY_VRAM : 0) +
	       (p->beena ? sizeof p->beena->s + BEENA_RAM : 0) +
	       (p->plx ? sizeof p->plx->s + PLX_RAM + sizeof *p->plx->flash : 0) + (p->w90 ? sizeof p->w90->s : 0) + (p->titan ? sizeof p->titan->s + p->titan->sdramSize : 0) + (p->gparm ? sizeof p->gparm->s + GPARM_SDRAM + p->gparm->spiSize + p->gparm->nandPoolSize
	                                                                    + (p->gparm->card ? sizeof *p->gparm->card : 0) : 0);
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
	if (p->gpl) {
		memcpy(data + STATE_SIZE, &p->gpl->s, sizeof p->gpl->s);
		if (p->gpl->csRam) {
			memcpy(data + STATE_SIZE + sizeof p->gpl->s, p->gpl->csRam, p->gpl->csRamWords * 2);
		}
		if (p->gpl->nandPool) {
			memcpy(data + STATE_SIZE + sizeof p->gpl->s + (p->gpl->csRam ? p->gpl->csRamWords * 2 : 0), p->gpl->nandPool, p->gpl->nandPoolSize);
		}
	}
	if (p->xav) {
		memcpy(data + STATE_SIZE, &p->xav->s, sizeof p->xav->s);
		if (p->xav->extRam) {
			memcpy(data + STATE_SIZE + sizeof p->xav->s, p->xav->extRam, p->xav->extRamSize);
		}
	}
	if (p->vt) {
		memcpy(data + STATE_SIZE, &p->vt->s, sizeof p->vt->s);
		if (p->vt->flash) {
			memcpy(data + STATE_SIZE + sizeof p->vt->s, p->vt->flash, VT_FLASH);
		}
	}
	if (p->elan) {
		memcpy(data + STATE_SIZE, &p->elan->s, sizeof p->elan->s);
	}
	if (p->x2) {
		memcpy(data + STATE_SIZE, &p->x2->s, sizeof p->x2->s);
	}
	if (p->s29) {
		memcpy(data + STATE_SIZE, &p->s29->s, sizeof p->s29->s);
		memcpy(data + STATE_SIZE + sizeof p->s29->s, p->s29->ram, p->s29->ramSize);
	}
	if (p->ztv) {
		memcpy(data + STATE_SIZE, &p->ztv->s, sizeof p->ztv->s);
	}
	if (p->monkey) {
		memcpy(data + STATE_SIZE, &p->monkey->s, sizeof p->monkey->s);
		memcpy(data + STATE_SIZE + sizeof p->monkey->s, p->monkey->sdram, p->monkey->sdramSize);
		memcpy(data + STATE_SIZE + sizeof p->monkey->s + p->monkey->sdramSize, p->monkey->vram, MONKEY_VRAM);
	}
	if (p->beena) {
		memcpy(data + STATE_SIZE, &p->beena->s, sizeof p->beena->s);
		memcpy(data + STATE_SIZE + sizeof p->beena->s, p->beena->ram, BEENA_RAM);
	}
	if (p->titan) {
		memcpy(data + STATE_SIZE, &p->titan->s, sizeof p->titan->s);
		memcpy(data + STATE_SIZE + sizeof p->titan->s, p->titan->sdram, p->titan->sdramSize);
	}
	if (p->trk) {
		memcpy(data + STATE_SIZE, &p->trk->s, sizeof p->trk->s);
	}
	if (p->w90) {   // its flash as well, as written
		memcpy(data + STATE_SIZE, &p->w90->s, sizeof p->w90->s);
	}
	if (p->plx) {   // and what it has written to its flash
		memcpy(data + STATE_SIZE, &p->plx->s, sizeof p->plx->s);
		memcpy(data + STATE_SIZE + sizeof p->plx->s, p->plx->ram, PLX_RAM);
		memcpy(data + STATE_SIZE + sizeof p->plx->s + PLX_RAM, p->plx->flash, sizeof *p->plx->flash);
	}
	if (p->gparm) {   // the flash too: these programs write their saves to it
		memcpy(data + STATE_SIZE, &p->gparm->s, sizeof p->gparm->s);
		memcpy(data + STATE_SIZE + sizeof p->gparm->s, p->gparm->sdram, GPARM_SDRAM);
		uint8_t* const flash = data + STATE_SIZE + sizeof p->gparm->s + GPARM_SDRAM;
		if (p->gparm->spi) memcpy(flash, p->gparm->spi, p->gparm->spiSize);
		if (p->gparm->nandPool) memcpy(flash + p->gparm->spiSize, p->gparm->nandPool, p->gparm->nandPoolSize);
		if (p->gparm->card) memcpy(flash + p->gparm->spiSize + p->gparm->nandPoolSize, p->gparm->card, sizeof *p->gparm->card);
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
	if (p->gpl) {
		memcpy(&p->gpl->s, data + STATE_SIZE, sizeof p->gpl->s);
		if (p->gpl->csRam) {
			memcpy(p->gpl->csRam, data + STATE_SIZE + sizeof p->gpl->s, p->gpl->csRamWords * 2);
		}
		if (p->gpl->nandPool) {
			memcpy(p->gpl->nandPool, data + STATE_SIZE + sizeof p->gpl->s + (p->gpl->csRam ? p->gpl->csRamWords * 2 : 0), p->gpl->nandPoolSize);
		}
		gplLoaded(p->gpl);
	}
	if (p->xav) {
		memcpy(&p->xav->s, data + STATE_SIZE, sizeof p->xav->s);
		if (p->xav->extRam) {
			memcpy(p->xav->extRam, data + STATE_SIZE + sizeof p->xav->s, p->xav->extRamSize);
		}
		xavLoaded(p->xav);
	}
	if (p->vt) {
		memcpy(&p->vt->s, data + STATE_SIZE, sizeof p->vt->s);
		if (p->vt->flash) {
			memcpy(p->vt->flash, data + STATE_SIZE + sizeof p->vt->s, VT_FLASH);
		}
		vtLoaded(p->vt);
	}
	if (p->elan) {
		memcpy(&p->elan->s, data + STATE_SIZE, sizeof p->elan->s);
		elanLoaded(p->elan);
	}
	if (p->x2) {
		memcpy(&p->x2->s, data + STATE_SIZE, sizeof p->x2->s);
		x2Loaded(p->x2);
	}
	if (p->w90) {
		memcpy(&p->w90->s, data + STATE_SIZE, sizeof p->w90->s);
	}
	if (p->plx) {
		memcpy(&p->plx->s, data + STATE_SIZE, sizeof p->plx->s);
		plxLoading(p->plx, data + STATE_SIZE + sizeof p->plx->s);
		memcpy(p->plx->ram, data + STATE_SIZE + sizeof p->plx->s, PLX_RAM);
		memcpy(p->plx->flash, data + STATE_SIZE + sizeof p->plx->s + PLX_RAM, sizeof *p->plx->flash);
		plxLoaded(p->plx);
	}
	if (p->gparm) {
		memcpy(&p->gparm->s, data + STATE_SIZE, sizeof p->gparm->s);
		gpArmLoading(p->gparm, data + STATE_SIZE + sizeof p->gparm->s);
		memcpy(p->gparm->sdram, data + STATE_SIZE + sizeof p->gparm->s, GPARM_SDRAM);
		uint8_t const* const flash = data + STATE_SIZE + sizeof p->gparm->s + GPARM_SDRAM;
		if (p->gparm->spi) memcpy(p->gparm->spi, flash, p->gparm->spiSize);
		if (p->gparm->nandPool) memcpy(p->gparm->nandPool, flash + p->gparm->spiSize, p->gparm->nandPoolSize);
		if (p->gparm->card) memcpy(p->gparm->card, flash + p->gparm->spiSize + p->gparm->nandPoolSize, sizeof *p->gparm->card);
		gpArmLoaded(p->gparm);
	}
	if (p->s29) {
		memcpy(&p->s29->s, data + STATE_SIZE, sizeof p->s29->s);
		memcpy(p->s29->ram, data + STATE_SIZE + sizeof p->s29->s, p->s29->ramSize);
		s29Loaded(p->s29);
	}
	if (p->ztv) {
		memcpy(&p->ztv->s, data + STATE_SIZE, sizeof p->ztv->s);
		z80tvLoaded(p->ztv);
	}
	if (p->monkey) {
		memcpy(&p->monkey->s, data + STATE_SIZE, sizeof p->monkey->s);
		memcpy(p->monkey->sdram, data + STATE_SIZE + sizeof p->monkey->s, p->monkey->sdramSize);
		memcpy(p->monkey->vram, data + STATE_SIZE + sizeof p->monkey->s + p->monkey->sdramSize, MONKEY_VRAM);
		monkeyLoaded(p->monkey);
	}
	if (p->beena) {
		memcpy(&p->beena->s, data + STATE_SIZE, sizeof p->beena->s);
		memcpy(p->beena->ram, data + STATE_SIZE + sizeof p->beena->s, BEENA_RAM);
		beenaLoaded(p->beena);
	}
	if (p->titan) {
		memcpy(&p->titan->s, data + STATE_SIZE, sizeof p->titan->s);
		memcpy(p->titan->sdram, data + STATE_SIZE + sizeof p->titan->s, p->titan->sdramSize);
		titanLoaded(p->titan);
	}
	if (p->trk) {
		memcpy(&p->trk->s, data + STATE_SIZE, sizeof p->trk->s);
		trkLoaded(p->trk);
	}
	return true;
}
