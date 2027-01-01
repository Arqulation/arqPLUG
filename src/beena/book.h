/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// A cartridge's book, from the page scans in its archive: numbered pictures, the cover first and then each opening's left
// and right page. They are unpacked by a thread of their own, a pair at a time, as they're large

struct BeenaBook;
struct PlugReader;

// The pages, NULL if the archive has none; with a reader, its cards instead, which needn't have pictures
struct BeenaBook* beenaBookOpen(const char* path, const struct PlugReader* reader);
void beenaBookClose(struct BeenaBook* b);
// The book in place of the picture, which goes small into a corner, with the pen at x and y (-32768 to 32767)
void beenaBookDraw(struct BeenaBook* b, unsigned opening, int x, int y, bool down, uint32_t* picture, unsigned width, unsigned height);
// A card held over the picture, with its number
void beenaCardDraw(struct BeenaBook* b, unsigned card, bool reading, uint32_t* picture, unsigned width, unsigned height);
// The pen alone, over the television's picture
void beenaPenDraw(int x, int y, bool down, uint32_t* picture, unsigned width, unsigned height);
// Waits for the pages asked for last (for tests)
void beenaBookWait(struct BeenaBook* b);
