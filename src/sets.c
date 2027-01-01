/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// A set loaded as MAME loads it: each region made and filled, each file found by its CRC and size in the
// set's archive or its parent's (a split set's clone holds only the files that differ, a merged parent
// holds its clones'), and spread over its region. Archives are read with RetroArch's archive code
// (arqulators-archive), so a set may be a .zip or a .7z.

#include "sets.h"

#include <file/archive_file.h>

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#include "sets.inc"

const size_t plugSetCount = sizeof plugSets / sizeof *plugSets;

uint32_t plugNameCrc(const char* name, size_t n) {
	char lower[256];
	if (n > sizeof lower) {
		return 0;
	}
	for (size_t i = 0; i < n; i++) {
		lower[i] = (char) tolower((unsigned char) name[i]);
	}
	return (uint32_t) crc32(0, (const Bytef*) lower, (uInt) n);
}

// The length of a file name without its .zip or .7z
static size_t stem(const char* base) {
	size_t const n = strlen(base);
	if (n > 4 && (!strcasecmp(base + n - 4, ".zip") || !strcasecmp(base + n - 3, ".7z"))) {
		return n - (base[n - 4] == '.' ? 4 : 3);
	}
	return n;
}

static const struct PlugSet* setByCrc(uint32_t crc) {
	for (size_t i = 0; i < plugSetCount; i++) {
		if (plugSets[i].name == crc) {
			return &plugSets[i];
		}
	}
	return NULL;
}

const struct PlugSet* plugSetByName(const char* path) {
	const char* const slash = strrchr(path, '/');
	const char* const base = slash ? slash + 1 : path;
	return setByCrc(plugNameCrc(base, stem(base)));
}

// --- Archives ---

struct Member {
	char* name;
	uint32_t size, crc;
};

struct Archive {
	char path[4096];
	struct Member* members;
	size_t count;
};

static int listOne(const char* name, const char* exts, const uint8_t* cdata, unsigned cmode, uint32_t csize,
	uint32_t size, uint32_t crc, struct archive_extract_userdata* userdata) {
	(void) exts;
	(void) cdata;
	(void) cmode;
	(void) csize;
	struct Archive* const a = userdata->cb_data;
	size_t const n = strlen(name);
	if (!n || name[n - 1] == '/' || name[n - 1] == '\\') {
		return 1;
	}
	struct Member* const grown = realloc(a->members, (a->count + 1) * sizeof *grown);
	if (!grown) {
		return 0;
	}
	a->members = grown;
	a->members[a->count] = (struct Member) { strdup(name), size, crc };
	a->count += a->members[a->count].name != NULL;
	return 1;
}

static void archiveClose(struct Archive* a) {
	for (size_t i = 0; i < a->count; i++) {
		free(a->members[i].name);
	}
	free(a->members);
	memset(a, 0, sizeof *a);
}

// Every member's name, size and CRC, from the archive's directory (nothing is unpacked)
static bool archiveOpen(struct Archive* a, const char* path) {
	memset(a, 0, sizeof *a);
	if (snprintf(a->path, sizeof a->path, "%s", path) >= (int) sizeof a->path) {
		return false;
	}
	struct archive_extract_userdata userdata;
	memset(&userdata, 0, sizeof userdata);
	userdata.cb_data = a;
	userdata.list_only = true;
	snprintf(userdata.archive_path, sizeof userdata.archive_path, "%s", path);
	file_archive_transfer_t state;
	memset(&state, 0, sizeof state);
	state.type = ARCHIVE_TRANSFER_INIT;
	bool ok = true;
	while (file_archive_parse_file_iterate(&state, &ok, path, NULL, listOne, &userdata) == 0) {
	}
	if (!ok || !a->count) {
		archiveClose(a);
		return false;
	}
	return true;
}

static int archiveFind(const struct Archive* a, uint32_t crc, uint32_t size) {
	for (size_t i = 0; i < a->count; i++) {
		if (a->members[i].crc == crc && a->members[i].size == size) {
			return (int) i;
		}
	}
	return -1;
}

// A member's bytes, malloc'd, checked against its CRC; NULL when it couldn't be unpacked
static uint8_t* archiveRead(const struct Archive* a, int index) {
	char inner[4096 + 512];
	if (snprintf(inner, sizeof inner, "%s#%s", a->path, a->members[index].name) >= (int) sizeof inner) {
		return NULL;
	}
	void* data = NULL;
	int64_t length = 0;
	if (!file_archive_compressed_read(inner, &data, NULL, &length) || length != (int64_t) a->members[index].size ||
		(uint32_t) crc32(0, data, (uInt) length) != a->members[index].crc) {
		free(data);
		return NULL;
	}
	return data;
}

// The archive (.zip or .7z) in the folder holding `beside` whose name, in any case, has this CRC
static bool findBeside(const char* beside, uint32_t nameCrc, char* path, size_t size) {
	char folder[4096];
	const char* const slash = strrchr(beside, '/');
	size_t const n = slash ? (size_t) (slash - beside) : 1;
	if (n >= sizeof folder) {
		return false;
	}
	memcpy(folder, slash ? beside : ".", n);
	folder[n] = 0;
	DIR* const dir = opendir(folder);
	if (!dir) {
		return false;
	}
	bool found = false;
	for (struct dirent* e; !found && (e = readdir(dir));) {
		size_t const s = stem(e->d_name);
		found = s != strlen(e->d_name) && plugNameCrc(e->d_name, s) == nameCrc &&
			snprintf(path, size, "%s/%s", folder, e->d_name) < (int) size;
	}
	closedir(dir);
	return found;
}

uint8_t* plugBesideFile(const char* path, const char* name, uint32_t crc, uint32_t size) {
	char found[4096 + 256];
	struct Archive a;
	memset(&a, 0, sizeof a);
	if (!findBeside(path, plugNameCrc(name, strlen(name)), found, sizeof found) || !archiveOpen(&a, found)) {
		return NULL;
	}
	int const at = archiveFind(&a, crc, size);
	uint8_t* const data = at >= 0 ? archiveRead(&a, at) : NULL;
	archiveClose(&a);
	return data;
}

// --- Loading ---

// A file's bytes spread over its region, `group` at a time with `skip` passed over after each, each
// group reversed where the step says; `from` is where in the file (of `fileSize` bytes) this step's bytes start
static void spread(struct PlugRegionData* r, const struct PlugStep* s, const uint8_t* file, uint32_t from,
	uint32_t fileSize) {
	uint32_t const group = s->group ? s->group : 1;
	uint32_t at = s->offset;
	for (uint32_t i = 0; i + group <= s->length || (group == 1 && i < s->length); i += group) {
		for (uint32_t j = 0; j < group; j++) {
			uint32_t const source = from + i + ((s->flags & PLUG_ROM_SWAP) ? group - 1 - j : j);
			if (at + j < r->size && source < fileSize) {
				r->data[at + j] = file[source];
			}
		}
		at += group + s->skip;
	}
}

// MAME keeps a big-endian region's words in the host's order: on a little-endian host, each reversed
static void toLittleEndian(struct PlugRegionData* r, unsigned width) {
	for (uint32_t i = 0; i + width <= r->size; i += width) {
		for (unsigned j = 0; j < width / 2; j++) {
			uint8_t const t = r->data[i + j];
			r->data[i + j] = r->data[i + width - 1 - j];
			r->data[i + width - 1 - j] = t;
		}
	}
}

void plugGameFree(struct PlugGame* g) {
	for (int i = 0; i < PLUG_REGIONS; i++) {
		free(g->region[i].data);
	}
	memset(g, 0, sizeof *g);
}

// How many of a set's dumped files an archive holds, and how many it has in all
static unsigned held(const struct PlugSet* s, const struct Archive* a, bool own, unsigned* total) {
	unsigned found = 0;
	*total = 0;
	for (unsigned i = 0; i < s->count; i++) {
		const struct PlugStep* const t = &plugSteps[s->first + i];
		if (own && (s->flags & PLUG_SET_CART) && t->region != PLUG_R_CART) {
			continue;
		}
		if (t->op == PLUG_STEP_LOAD && !(t->flags & PLUG_ROM_NODUMP)) {
			(*total)++;
			found += archiveFind(a, t->crc, t->fileSize) >= 0;
		}
	}
	return found;
}

// A renamed archive's set: the one with every dumped file in it, the most files where several have
static const struct PlugSet* setByContents(const struct Archive* a) {
	const struct PlugSet* best = NULL;
	unsigned bestCount = 0;
	for (size_t i = 0; i < plugSetCount; i++) {
		unsigned total;
		unsigned const found = held(&plugSets[i], a, true, &total);
		if (total && found == total && total > bestCount) {
			best = &plugSets[i];
			bestCount = total;
		}
	}
	return best;
}

static int byName(const void* a, const void* b) {
	return strcasecmp((*(const struct Member* const*) a)->name, (*(const struct Member* const*) b)->name);
}

void* plugPicture(const char* path, unsigned n, size_t* size) {
	static char some;
	struct Archive a;
	if (!archiveOpen(&a, path)) {
		return NULL;
	}
	const struct Member** const pictures = malloc(a.count * sizeof *pictures);
	size_t count = 0;
	for (size_t i = 0; pictures && i < a.count; i++) {
		size_t const length = strlen(a.members[i].name);
		if (length > 8 && !strncmp(a.members[i].name, "0 - ", 4) && !strcasecmp(a.members[i].name + length - 4, ".png") && a.members[i].size < 64u << 20) {
			pictures[count++] = &a.members[i];
		}
	}
	void* data = NULL;
	if (n < count) {
		qsort(pictures, count, sizeof *pictures, byName);
		if (size) {
			*size = pictures[n]->size;
			data = archiveRead(&a, (int) (pictures[n] - a.members));
		} else {
			data = &some;
		}
	}
	free(pictures);
	archiveClose(&a);
	return data;
}

void* plugFile(const char* path, uint32_t crc, size_t* size) {
	struct Archive a;
	void* data = NULL;
	if (!archiveOpen(&a, path)) {
		return NULL;
	}
	for (size_t i = 0; i < a.count && !data; i++) {
		if (a.members[i].crc == crc && a.members[i].size < 64u << 20) {
			*size = a.members[i].size;
			data = archiveRead(&a, (int) i);
		}
	}
	archiveClose(&a);
	return data;
}

static bool fail(struct PlugGame* g, struct Archive* archives, const char* why) {
	const struct PlugSet* const set = g->set;
	plugGameFree(g);
	g->set = set;
	snprintf(g->problem, sizeof g->problem, "%s", why);
	archiveClose(&archives[0]);
	archiveClose(&archives[1]);
	return false;
}

bool plugGameLoad(struct PlugGame* g, const char* path) {
	memset(g, 0, sizeof *g);
	struct Archive archives[2];
	memset(archives, 0, sizeof archives);
	if (!archiveOpen(&archives[0], path)) {
		return fail(g, archives, "the set's archive couldn't be read (a .zip or .7z)");
	}
	g->set = plugSetByName(path);
	// An archive named for a set but holding none of its files: another set of the same name, such as a
	// cartridge
	unsigned total;
	if (!g->set || (!held(g->set, &archives[0], false, &total) && total)) {
		const struct PlugSet* const byContents = setByContents(&archives[0]);
		g->set = byContents ? byContents : g->set;
	}
	if (!g->set) {
		return fail(g, archives, "this archive isn't one of the sets arqPLUG knows (by MAME 0.289's names and files)");
	}
	char parent[4096 + 256];
	if (g->set->parent && findBeside(path, g->set->parent, parent, sizeof parent)) {
		archiveOpen(&archives[1], parent);
	}
	unsigned missing = 0;
	uint8_t* file = NULL; // the last file found, which a continue or reload reads more of
	uint32_t position = 0, fileSize = 0;
	struct PlugRegionData* region = NULL;
	unsigned regionFlags = 0;
	int regionIndex = -1;
	for (unsigned i = 0; i <= g->set->count; i++) {
		const struct PlugStep* const s = i < g->set->count ? &plugSteps[g->set->first + i] : NULL;
		// A big-endian region is put in order once its last file is in
		if (region && (!s || s->op == PLUG_STEP_REGION) && (regionFlags & (PLUG_REGION_BE16 | PLUG_REGION_BE32))) {
			toLittleEndian(region, (regionFlags & PLUG_REGION_BE16) ? 2 : 4);
		}
		if (!s) {
			break;
		}
		switch (s->op) {
		case PLUG_STEP_REGION:
			regionIndex = s->region;
			region = &g->region[s->region];
			free(region->data);
			region->data = malloc(s->length ? s->length : 1);
			region->size = s->length;
			regionFlags = s->flags;
			if (!region->data) {
				free(file);
				return fail(g, archives, "out of memory");
			}
			memset(region->data, (int) (s->crc & 0xFF), s->length);
			break;
		case PLUG_STEP_LOAD: {
			free(file);
			file = NULL;
			position = 0;
			if (s->flags & PLUG_ROM_NODUMP) {
				break;
			}
			// A file that is all of its region becomes the region: the largest is over 2 GB, too much to hold twice
			bool const whole = !(s->flags & ~(unsigned) PLUG_ROM_BADDUMP) && !s->skip && !s->offset && s->length == region->size &&
			                   s->fileSize == region->size && (i + 1 == g->set->count || s[1].op == PLUG_STEP_REGION);
			if (whole) {
				free(region->data);
				region->data = NULL;
			}
			for (int z = 0; z < 2 && !file; z++) {
				int const at = archives[z].count ? archiveFind(&archives[z], s->crc, s->fileSize) : -1;
				file = at >= 0 ? archiveRead(&archives[z], at) : NULL;
			}
			if (!file) {
				missing++;
				if (whole) {
					region->size = 0;
				}
				break;
			}
			g->badDumps += (s->flags & PLUG_ROM_BADDUMP) != 0;
			if (whole) {
				region->data = file;
				file = NULL;
				break;
			}
			fileSize = s->fileSize;
			spread(region, s, file, 0, fileSize);
			position = s->length;
			break;
		}
		case PLUG_STEP_CONTINUE:
			if (file) {
				spread(region, s, file, position, fileSize);
			}
			position += s->length;
			break;
		case PLUG_STEP_RELOAD:
			if (file) {
				spread(region, s, file, 0, fileSize);
			}
			break;
		case PLUG_STEP_IGNORE:
			position += s->length;
			break;
		case PLUG_STEP_FILL:
			for (uint32_t k = 0; k < s->length && s->offset + k < region->size; k++) {
				region->data[s->offset + k] = (uint8_t) s->crc;
			}
			break;
		case PLUG_STEP_COPY: {
			const struct PlugRegionData* const from = &g->region[s->flags];
			if ((int) s->flags == regionIndex || !from->data) {
				break;
			}
			for (uint32_t k = 0; k < s->length && s->offset + k < region->size && s->crc + k < from->size; k++) {
				region->data[s->offset + k] = from->data[s->crc + k];
			}
			break;
		}
		}
	}
	free(file);
	if (missing) {
		char why[256];
		snprintf(why, sizeof why, "%u of the set's files %s missing (from its archive and its parent's beside it)", missing,
			missing == 1 ? "is" : "are");
		return fail(g, archives, why);
	}
	archiveClose(&archives[0]);
	archiveClose(&archives[1]);
	return true;
}
