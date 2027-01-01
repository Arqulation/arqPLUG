/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// The error correction of the NAND boards' pages. A dump holds the flash as it was read, bits that had
// flipped included, and the chip puts them right from the parity in the spare bytes. BCH codes, worked
// out from the dumps; each takes a page's 2048 bytes in chunks, some of the spare ones with them:
// eight bits in each of four chunks of 515 bytes (or eight in a page of 4096), sixteen in each of two of 1024 and 4, or twenty-four in
// each of two of 1024 and 6, or of four in a page of 4096, or twelve in each of eight of 516 in such a page.

enum NandEccKind { NAND_ECC_8, NAND_ECC_16, NAND_ECC_24, NAND_ECC_24_LARGE, NAND_ECC_12_LARGE, NAND_ECC_8_LARGE, NAND_ECC_KINDS };

struct NandEccCode;

struct NandEcc {
	const struct NandEccCode* code;
	uint64_t table[256][6];                  // the division's, by a byte
	uint16_t power[16383 * 2], log[16384];   // the field's
};

void nandEccInit(struct NandEcc* e, enum NandEccKind kind);
// The bytes a page needs to have for the code
unsigned nandEccBytes(const struct NandEcc* e);
// How many of them are its data
unsigned nandEccPage(const struct NandEcc* e);
// Whether every chunk of the page matches its parity
bool nandEccClean(const struct NandEcc* e, const uint8_t* page);
// Corrects a page in place and returns the bits put right. A chunk with more wrong than the code can place is left
// as it is
unsigned nandEccCorrect(const struct NandEcc* e, uint8_t* page);
