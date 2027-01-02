/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Headless runner: plugrun <set.zip|set.7z> <frames> [picture.ppm]
// Loads a set (its parent's archive beside it for a split clone) and runs it for a number of frames,
// printing a CRC of each frame's picture and, at the end, of all the sound, and writes the last picture
// as a PPM. PLUG_PPM_EVERY=n with a picture name writes every nth frame as <name>-<frame>.ppm too;
// PLUG_REGIONS=1 prints each region the set loaded, its size and its CRC; PLUG_WAV=file writes the
// sound as a WAV. PLUG_INPUT="frame:buttons:x:y,..." holds Plug's buttons (hex) and stick from each
// frame on, and PLUG_INPUT2 the second player's. PLUG_STATE_SAVE=frame:file writes a save state before that frame, and PLUG_STATE_LOAD=file
// starts from one, its frames numbered on from where it was saved (so <frames> is still the last one).
// PLUG_RUN_AHEAD=n runs n more frames after each and goes back, as a frontend's run-ahead does: nothing may change by it.
// PLUG_RESET=frame resets the unit before that frame, as the player's reset does.
// PLUG_PLAIN_SPEECH=1 leaves a speech chip's voice without its smoothing filter.
// PLUG_CLOCK=n is the time a unit's clock starts at, in seconds from 1 January 2005.
// PLUG_TIME=1 prints the milliseconds a frame takes, PLUG_INTERPRET=1 turns the recompiler off and PLUG_HELPERS=n
// sets how many threads may help the GPL16250 draw, 0 for none.
#include "gpl/gpl.h"
#include "plug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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

static void put32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
	p[2] = (uint8_t) (v >> 16);
	p[3] = (uint8_t) (v >> 24);
}

// A 16-bit stereo WAV's header for `bytes` of samples
static void wavHeader(FILE* out, uint32_t bytes) {
	uint32_t const rate = (uint32_t) (plugFamilyInfo(plug.family)->soundRate + 0.5);
	uint8_t h[44] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
		              0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a' };
	put32(h + 4, 36 + bytes);
	put32(h + 24, rate);
	put32(h + 28, rate * 4);
	put32(h + 40, bytes);
	fseek(out, 0, SEEK_SET);
	fwrite(h, 1, sizeof h, out);
}

static bool saveState(const char* path) {
	size_t const size = plugStateSize(&plug);
	uint8_t* const data = malloc(size);
	FILE* const f = data ? fopen(path, "wb") : NULL;
	bool ok = false;
	if (f) {
		plugSave(&plug, data);
		ok = fwrite(data, 1, size, f) == size;
		ok = fclose(f) == 0 && ok;
	}
	free(data);
	return ok;
}

// The set's save memory from or to the file a variable names
static void keptMemory(const char* variable, const char* how) {
	size_t size;
	void* const data = getenv(variable) ? plugMemory(&plug, PLUG_MEMORY_SAVE, &size) : NULL;
	FILE* const f = data ? fopen(getenv(variable), how) : NULL;
	if (f) {
		size_t const n = *how == 'r' ? fread(data, 1, size, f) : fwrite(data, 1, size, f);
		fprintf(stderr, "%s: %zu of %zu bytes\n", variable, n, size);
		fclose(f);
	}
}

static bool loadState(const char* path) {
	size_t const size = plugStateSize(&plug);
	uint8_t* const data = malloc(size);
	FILE* const f = data ? fopen(path, "rb") : NULL;
	bool ok = false;
	if (f) {
		ok = fread(data, 1, size, f) == size && plugLoadState(&plug, data, size);
		fclose(f);
	}
	free(data);
	return ok;
}

int main(int argc, char** argv) {
	if (argc < 3) {
		fprintf(stderr, "plugrun <set.zip|set.7z> <frames> [picture.ppm]\n");
		return 2;
	}
	gplInterpret = getenv("PLUG_INTERPRET") != NULL;
	if (getenv("PLUG_HELPERS")) {
		gplHelpers = (unsigned) atoi(getenv("PLUG_HELPERS"));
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
	plug.plainSpeech = getenv("PLUG_PLAIN_SPEECH") != NULL;
	const char* const every = getenv("PLUG_PPM_EVERY");
	unsigned long const step = every ? strtoul(every, NULL, 10) : 0;
	uLong sound = crc32(0, Z_NULL, 0);
	double spent = 0; // milliseconds in the frames themselves, for PLUG_TIME
	unsigned long ran = 0;
	FILE* const wav = getenv("PLUG_WAV") ? fopen(getenv("PLUG_WAV"), "wb") : NULL;
	uint32_t wavBytes = 0;
	if (wav) {
		wavHeader(wav, 0);
	}
	const char* input = getenv("PLUG_INPUT");
	const char* second = getenv("PLUG_INPUT2");
	const char* const load = getenv("PLUG_STATE_LOAD");
	if (getenv("PLUG_CLOCK")) {
		plugClock(&plug, (uint32_t) strtoul(getenv("PLUG_CLOCK"), NULL, 10));
	}
	if (load && !loadState(load)) {
		fprintf(stderr, "%s: not a state of this set\n", load);
		return 1;
	}
	keptMemory("PLUG_MEMORY_LOAD", "rb");   // a save file, as a frontend puts it in before the first frame
	const char* const save = getenv("PLUG_STATE_SAVE");
	unsigned long const saveAt = save ? strtoul(save, NULL, 10) : 0;
	int const ahead = getenv("PLUG_RUN_AHEAD") ? atoi(getenv("PLUG_RUN_AHEAD")) : 0;
	size_t const aheadSize = plugStateSize(&plug);
	uint8_t* const aheadState = ahead ? malloc(aheadSize) : NULL;
	for (unsigned long f = load ? (unsigned long) plug.frame : 0; f < frames; f++) {
		if (save && f == saveAt && strchr(save, ':') && !saveState(strchr(save, ':') + 1)) {
			fprintf(stderr, "%s: can't be written\n", save);
			return 1;
		}
		if (getenv("PLUG_RESET") && f == strtoul(getenv("PLUG_RESET"), NULL, 10)) {   // the player's reset, before that frame
			plugReset(&plug);
		}
		unsigned long from;
		unsigned buttons;
		int x, y, used;
		static const char* typed = (const char*) 1;   // PLUG_TYPE="frame:keys,...": Plug's typed keys (hex)
		if (typed == (const char*) 1) typed = getenv("PLUG_TYPE");
		unsigned long at;
		unsigned long long keys;
		int length;
		while (typed && sscanf(typed, "%lu:%llx%n", &at, &keys, &length) == 2 && at <= f) {
			plug.typed = keys;
			typed = typed[length] ? typed + length + 1 : NULL;
		}
		while (input && sscanf(input, "%lu:%x:%d:%d%n", &from, &buttons, &x, &y, &used) == 4 && from <= f) {
			plug.buttons = (uint16_t) buttons;
			plug.stick[0] = (int16_t) x;
			plug.stick[1] = (int16_t) y;
			input += used + (input[used] == ',');
		}
		while (second && sscanf(second, "%lu:%x:%d:%d%n", &from, &buttons, &x, &y, &used) == 4 && from <= f) {
			plug.buttons2 = (uint16_t) buttons;
			plug.stick2[0] = (int16_t) x;
			plug.stick2[1] = (int16_t) y;
			second += used + (second[used] == ',');
		}
		struct timespec before, after;
		clock_gettime(CLOCK_MONOTONIC, &before);
		plugRunFrame(&plug);
		clock_gettime(CLOCK_MONOTONIC, &after);
		spent += (double) (after.tv_sec - before.tv_sec) * 1e3 + (double) (after.tv_nsec - before.tv_nsec) / 1e6;
		ran++;
		uLong const picture = crc32(0, (const Bytef*) plug.picture, (uInt) (plug.width * plug.height * sizeof(uint32_t)));
		sound = crc32(sound, (const Bytef*) plug.sound, (uInt) (plug.soundFrames * 2 * sizeof(int16_t)));
		printf("%lu %08lx\n", f, picture);
		if (wav) {
			wavBytes += (uint32_t) fwrite(plug.sound, 4, plug.soundFrames, wav) * 4;
		}
		if (step && argc > 3 && (f + 1) % step == 0) {
			char name[4096];
			snprintf(name, sizeof name, "%s-%05lu.ppm", argv[3], f + 1);
			writePicture(name);
		}
		if (aheadState) {
			plugSave(&plug, aheadState);
			for (int i = 0; i < ahead; i++) plugRunFrame(&plug);
			if (!plugLoadState(&plug, aheadState, aheadSize)) return 1;
		}
	}
	printf("sound %08lx\n", sound);
	if (getenv("PLUG_TIME") && ran) {
		fprintf(stderr, "%.3f ms a frame\n", spent / (double) ran);
	}
	if (wav) {
		wavHeader(wav, wavBytes);
		fclose(wav);
	}
	bool const ok = argc <= 3 || writePicture(argv[3]);
	keptMemory("PLUG_MEMORY_SAVE", "wb");
	free(aheadState);
	plugUnload(&plug);
	return ok ? 0 : 1;
}
