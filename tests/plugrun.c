/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Headless runner: plugrun <set.zip|set.7z> <frames> [picture.ppm]
// Loads a set (its parent's archive beside it for a split clone) and runs it for a number of frames,
// printing a CRC of each frame's picture and, at the end, of all the sound, and writes the last picture
// as a PPM. PLUG_PPM_EVERY=n with a picture name writes every nth frame as <name>-<frame>.ppm too;
// PLUG_REGIONS=1 prints each region the set loaded, its size and its CRC.
#include "plug.h"

#include <stdio.h>
#include <stdlib.h>
#include <zlib.h>

static struct Plug plug;

static bool writePicture(const char* path) {
	FILE* const out = fopen(path, "wb");
	if (!out) {
		return false;
	}
	fprintf(out, "P6\n%u %u\n255\n", plug.width, plug.height);
	for (unsigned i = 0; i < plug.width * plug.height; i++) {
		uint32_t const c = plug.picture[i];
		uint8_t const rgb[3] = { (uint8_t) (c >> 16), (uint8_t) (c >> 8), (uint8_t) c };
		fwrite(rgb, 1, 3, out);
	}
	return fclose(out) == 0;
}

int main(int argc, char** argv) {
	if (argc < 3) {
		fprintf(stderr, "plugrun <set.zip|set.7z> <frames> [picture.ppm]\n");
		return 2;
	}
	if (!plugLoad(&plug, argv[1])) {
		fprintf(stderr, "%s: %s\n", argv[1], plug.game.problem);
		return 1;
	}
	fprintf(stderr, "set %08x, %s%s\n", plug.game.set->name, plugFamilyInfo(plug.family)->name,
		plug.game.badDumps ? ", with bad dumps" : "");
	for (int r = 0; getenv("PLUG_REGIONS") && r < PLUG_REGIONS; r++) {
		const struct PlugRegionData* const d = &plug.game.region[r];
		if (d->data) {
			fprintf(stderr, "region %s %x %08lx\n", plugRegionNames[r], d->size, crc32(0, d->data, d->size));
		}
	}
	unsigned long const frames = strtoul(argv[2], NULL, 10);
	const char* const every = getenv("PLUG_PPM_EVERY");
	unsigned long const step = every ? strtoul(every, NULL, 10) : 0;
	uLong sound = crc32(0, Z_NULL, 0);
	for (unsigned long f = 0; f < frames; f++) {
		plugRunFrame(&plug);
		uLong const picture = crc32(0, (const Bytef*) plug.picture, (uInt) (plug.width * plug.height * sizeof(uint32_t)));
		sound = crc32(sound, (const Bytef*) plug.sound, (uInt) (plug.soundFrames * 2 * sizeof(int16_t)));
		printf("%lu %08lx\n", f, picture);
		if (step && argc > 3 && (f + 1) % step == 0) {
			char name[4096];
			snprintf(name, sizeof name, "%s-%05lu.ppm", argv[3], f + 1);
			writePicture(name);
		}
	}
	printf("sound %08lx\n", sound);
	bool const ok = argc <= 3 || writePicture(argv[3]);
	plugUnload(&plug);
	return ok ? 0 : 1;
}
