/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef ARQ_PLUG_TYPING_H
#define ARQ_PLUG_TYPING_H

#include "plug.h"

// The units' own keyboards on the screen, for a player with only a pad: each kind's page for Arqulators' on-screen
// keyboard (osk.h)

// Gives it the kind's page, or none
void typingUse(enum PlugKeyboard kind);
// Adds the keys held on it to the unit's keys and buttons
void typingAdd(struct Plug* p);

#endif
