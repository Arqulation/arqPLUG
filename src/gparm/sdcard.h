/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// The SD card controller at C00A0000 with a blank card of 64 MB in it, for the units whose own card was never
// dumped and that wait minutes for it. Only the sectors written are kept, up to SD_POOL of them.
enum { SD_SECTORS = 64 * 2048, SD_POOL = 2048 };

struct SdCard {
	uint32_t status;               // the controller's flags (sdRegRead)
	uint32_t arg;
	uint32_t resp[4];              // the response, first word first
	uint32_t respAt, respCount;
	uint32_t state;                // the card's own: 0 idle, 1 ready, 2 identified, 3 stand-by, 4 transfer
	uint32_t app;                  // the next command is an application's (after CMD55)
	uint32_t sector;               // of the transfer under way
	uint32_t at, length;           // the buffer's place and end; at the end nothing is left to move
	uint32_t writing, many;
	uint32_t used;                 // of the pool
	uint8_t buffer[512];
	uint16_t slot[SD_SECTORS];     // where a written sector is in the pool, plus 1
	uint8_t pool[SD_POOL][512];
};

void sdReset(struct SdCard* c);
void sdLoaded(struct SdCard* c);
uint32_t sdRegRead(struct SdCard* c, uint32_t reg);
void sdRegWrite(struct SdCard* c, uint32_t reg, uint32_t v);
