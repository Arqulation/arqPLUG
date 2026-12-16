/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What arqPLUG adds to the shared app (app-hooks.h has what each hook is for).

#include "app-hooks.h"
#include "rc_consoles.h"

// The plug-and-play sets have no console of their own among the achievements' consoles, so achievements
// stay off in the app.
static uint32_t cheevosConsole(const uint8_t* data, size_t size) {
	(void) data;
	(void) size;
	return RC_CONSOLE_UNKNOWN;
}

const struct AppHooks appHooks = {
	.cheevosConsole = cheevosConsole,
};
