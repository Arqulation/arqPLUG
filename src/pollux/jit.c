/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "jit-internal.h"
#include "codemem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef PLX_NATIVE
#include <sys/mman.h>
#endif
#include <unistd.h>

// Blocks: from an address to the first instruction that leaves it, or that the interpreter always runs, and never past the
// end of a 4K page, so each is in one page of memory. A backend (a64/backend.c) compiles them; without one, or where the host lets
// nobody make code, they become operations that C runs (ops/backend.c)

void plxDecode(struct Inst*, uint32_t address, uint32_t opcode, bool thumb);
bool plx_instEndsBlock(const struct Inst*);

static FILE* perfMap;

void jitNameCode(const void* start, const void* end, const char* name) {
	if (perfMap && end > start) {
		fprintf(perfMap, "%lx %lx %s\n", (unsigned long) (uintptr_t) start, (unsigned long) ((const uint8_t*) end - (const uint8_t*) start), name);
		fflush(perfMap);
	}
}

static bool compileBlock(struct PlxJit* j, int core, struct Block* b, const struct Inst* insts, struct JitLink* links, int* linkCount) {
#ifdef PLX_NATIVE
	if (j->native) {
		codeMemWrite();
		bool const ok = backendCompile(j, core, b, insts, links, linkCount);
		codeMemRun();
		return ok;
	}
#endif
	return opsCompile(j, core, b, insts, links, linkCount);
}

static void patchJump(const struct PlxJit* j, uint8_t* site, const void* target) {
#ifdef PLX_NATIVE
	if (j->native) {
		codeMemWrite();
		backendPatchJump(site, target);
		codeMemRun();
		return;
	}
#endif
	opsPatchJump(site, target);
}

static void freeCode(struct PlxJit* j) {
#ifdef PLX_NATIVE
	if (j->native) {
		munmap(j->code, CODE_SIZE);
		j->code = NULL;
	}
#endif
	free(j->code);
	j->code = NULL;
	j->native = false;
}

// The memory for code, and a backend that can use it
static bool startCode(struct PlxJit* j, bool native) {
#ifdef PLX_NATIVE
	if (native) {
		void* const code = mmap(NULL, CODE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, CODEMEM_FLAGS, -1, 0);
		if (code != MAP_FAILED) {
			j->code = code;
			j->codeEnd = j->code + CODE_SIZE;
			j->native = true;
			codeMemWrite();
			bool const ok = backendInit(j);
			codeMemRun();
			if (ok) {
				return true;
			}
			freeCode(j);
		}
	}
#endif
	j->code = calloc(1, CODE_SIZE);
	if (!j->code) {
		return false;
	}
	j->codeEnd = j->code + CODE_SIZE;
	return opsInit(j);
}

bool plxJitCreate(struct Plx* m) {
	const char* const env = getenv(JIT_SETTING);
	if (env && !strcmp(env, "step")) {
		return false;
	}
	struct PlxJit* const j = calloc(1, sizeof(*j));
	m->jit = j;
	m->codePages = calloc(RAM_PAGES, 1);
	if (!j || !m->codePages) {
		plxJitDestroy(m);
		return false;
	}
	bool all = (j->sites = calloc(MAX_SITES, sizeof(*j->sites))) != NULL;
	for (int i = 0; i < JIT_CORES; ++i) {
		struct JitCore* const c = &j->core[i];
		c->blocks = calloc(MAX_BLOCKS, sizeof(*c->blocks));
		c->links = calloc(1u << JIT_TABLE_BITS, sizeof(*c->links));
		c->entries = calloc(1u << JIT_TABLE_BITS, sizeof(*c->entries));
		all = all && c->blocks && c->links && c->entries;
	}
	const char* const wanted = getenv("PLX_PERFMAP");
	if (wanted && !perfMap) {
		char name[256];
		if (strchr(wanted, '.')) {   // a file of its own
			snprintf(name, sizeof(name), "%s", wanted);
		} else {
			snprintf(name, sizeof(name), "/tmp/perf-%d.map", (int) getpid());
		}
		perfMap = fopen(name, "w");
	}
	if (!all || !startCode(j, !env || atoi(env))) {
		plxJitDestroy(m);
		return false;
	}
	plxJitFlush(m);
	return true;
}

void plxJitDestroy(struct Plx* m) {
	struct PlxJit* const j = m->jit;
	free(m->codePages);
	m->codePages = NULL;
	m->jit = NULL;
	if (!j) {
		return;
	}
	freeCode(j);
	for (int i = 0; i < JIT_CORES; ++i) {
		struct JitCore* const c = &j->core[i];
		for (uint32_t k = 0; c->links && k < (1u << JIT_TABLE_BITS); ++k) {
			free(c->links[k].sites);
		}
		free(c->blocks);
		free(c->links);
		free(c->entries);
		free(c->maps);
	}
	for (int p = 0; p < RAM_PAGES; ++p) {
		free(j->pages[p].list);
	}
	free(j->sites);
	free(j);
}

void plxJitFlush(struct Plx* m) {
	struct PlxJit* const j = m->jit;
	if (!j) {
		return;
	}
	for (int i = 0; i < JIT_CORES; ++i) {
		struct JitCore* const c = &j->core[i];
		c->blockCount = 0;
		c->linksUsed = 0;
		c->mapCount = 0;
		memset(c->seen, 0, sizeof(c->seen));
		memset(c->table, 0, sizeof(c->table));
		for (uint32_t k = 0; k < (1u << JIT_TABLE_BITS); ++k) {
			c->entries[k] = (struct JitEntry) { .key = noKey(k) };
			c->links[k].used = false;
			c->links[k].count = 0;
		}
	}
	for (int p = 0; p < RAM_PAGES; ++p) {
		j->pages[p].count = 0;
	}
	memset(m->codePages, 0, RAM_PAGES);
	j->siteCount = 0;
	memset(j->siteCache, 0, sizeof(j->siteCache));
	++j->mapsAt;
	j->codeNext = j->codeStart;
}

void plxJitRemap(struct Plx* m) {
	if (m->jit) {
		++m->jit->mapsAt;
	}
}

static struct Block* blockOf(struct PlxJit* j, uint32_t entry) { return &j->core[entry >> 28].blocks[entry & 0x0fffffff]; }

// A block's code is no longer to be come to
static void forget(struct PlxJit* j, uint32_t entry) {
	struct Block* const b = blockOf(j, entry);
	b->valid = false;
	struct JitEntry* const fast = &j->core[entry >> 28].entries[jitSlot(b->key)];
	if (fast->key == b->key) {
		fast->key = noKey(jitSlot(b->key));
	}
	patchJump(j, b->guard, b->leave);
}

// A page of addresses isn't the memory it was: what a core compiled at it goes
static void dropPage(struct Plx* m, int core, const struct CodeMap* map) {
	struct PlxJit* const j = m->jit;
	size_t const page = (size_t) (map->host - m->ram) >> 12;
	struct PageBlocks* const p = &j->pages[page];
	for (uint32_t i = 0; i < p->count;) {
		uint32_t const entry = p->list[i];
		if ((int) (entry >> 28) == core && !((blockOf(j, entry)->key ^ map->address) >> 12)) {
			forget(j, entry);
			p->list[i] = p->list[--p->count];
		} else {
			++i;
		}
	}
	if (!p->count) {
		m->codePages[page] = 0;
	}
}

static bool mapsFine(const struct Plx* m, int core) {
	const struct JitCore* const c = &m->jit->core[core];
	const struct JitSeen* const s = &c->seen[c->seenNow];
	return s->at == m->jit->mapsAt && s->domains == m->s.dac && s->checked == c->mapCount;
}

// Takes a page off a core's list; the last one comes in its place
static void dropMap(struct Plx* m, int core, uint32_t i) {
	struct JitCore* const c = &m->jit->core[core];
	dropPage(m, core, &c->maps[i]);
	c->maps[i] = c->maps[--c->mapCount];
	for (int k = 0; k < JIT_SEEN; ++k) {
		if (c->seen[k].checked > i) {
			c->seen[k].checked = i;
		}
	}
}

// Tiny pages have more to them than the one entry, and are looked at in full
static bool stillThere(struct Plx* m, int core, struct CodeMap* map) {
	struct PlxMapped const how = plxMapped(m, map->address);
	if (how.first == map->how.first && how.second == map->how.second && how.rights == map->how.rights && (how.first & 3) != 3) {
		return true;
	}
	map->how = how;
	return plxWholePage(m, map->address, false, jitPrivileged(core)) == map->host;
}

// Looks at those not looked at since, with the domains as they are
static void checkMaps(struct Plx* m, int core) {
	struct JitCore* const c = &m->jit->core[core];
	unsigned at = 0;
	while (at < JIT_SEEN && (c->seen[at].at != m->jit->mapsAt || c->seen[at].domains != m->s.dac)) {
		++at;
	}
	if (at == JIT_SEEN) {
		at = (c->seenNow + 1) % JIT_SEEN;
		c->seen[at] = (struct JitSeen) { m->s.dac, m->jit->mapsAt, 0 };
	}
	c->seenNow = at;
	while (c->seen[at].checked < c->mapCount) {
		if (stillThere(m, core, &c->maps[c->seen[at].checked])) {
			++c->seen[at].checked;
		} else {
			dropMap(m, core, c->seen[at].checked);
		}
	}
}

void plxJitRemapPage(struct Plx* m, uint32_t address) {
	struct PlxJit* const j = m->jit;
	if (!j) {
		return;
	}
	int const cores[2] = { JIT_KERNEL, j->user };
	for (int k = 0; k < 2; ++k) {
		struct JitCore* const c = &j->core[cores[k]];
		for (uint32_t i = 0; i < c->mapCount; ++i) {
			if (!((c->maps[i].address ^ address) >> 12)) {
				if (!stillThere(m, cores[k], &c->maps[i])) {
					dropMap(m, cores[k], i);
				}
				break;
			}
		}
	}
}

void plxJitSpace(struct Plx* m, uint32_t tables) {
	struct PlxJit* const j = m->jit;
	if (!j) {
		return;
	}
	int at = 0;
	for (int i = 0; i < JIT_CORES; ++i) {
		if (i == JIT_KERNEL) {
			continue;
		}
		if (j->core[i].space == tables) {
			at = i;
			break;
		}
		if (j->core[i].usedAt < j->core[at].usedAt) {
			at = i;
		}
	}
	struct JitCore* const c = &j->core[at];
	if (c->space != tables) {
		while (c->mapCount) {
			dropMap(m, at, c->mapCount - 1);
		}
		c->space = tables;
	}
	c->usedAt = ++j->spaces;
	j->user = at;
}

static bool addMap(struct JitCore* c, uint32_t address, const uint8_t* host) {
	for (uint32_t i = c->mapCount; i--;) {
		if (c->maps[i].address == address) {
			return true;
		}
	}
	if (c->mapCount == c->mapCapacity) {
		uint32_t const capacity = c->mapCapacity ? c->mapCapacity * 2 : 256;
		struct CodeMap* const maps = realloc(c->maps, capacity * sizeof(*maps));
		if (!maps) {
			return false;
		}
		c->maps = maps;
		c->mapCapacity = capacity;
	}
	c->maps[c->mapCount++] = (struct CodeMap) { .address = address, .host = host };
	return true;
}

void jitAddSite(struct PlxJit* j, const uint8_t* at, uint32_t pc, unsigned before) {
	if (j->siteCount < MAX_SITES) {
		j->sites[j->siteCount++] = (struct JitSite) { (uint32_t) (at - j->code), pc, before, j->idleNow };
	}
}

// (Device registers are read and written this way, from few places and very often: those are kept at hand)
static const struct JitSite* findSite(struct PlxJit* j, uint32_t at) {
	const struct JitSite** const cached = &j->siteCache[at / 4 % SITE_CACHE_SIZE];
	if (*cached && (*cached)->at == at) {
		return *cached;
	}
	uint32_t low = 0, high = j->siteCount;
	while (high - low > 1) {
		uint32_t const middle = (low + high) / 2;
		if (j->sites[middle].at <= at) {
			low = middle;
		} else {
			high = middle;
		}
	}
	return *cached = &j->sites[low];
}

int32_t plxJitWhen(const struct Plx* m) {
	uint32_t const at = (uint32_t) (m->jitSite - (uintptr_t) m->jit->code);
	const struct JitSite* const site = m->jitSite ? findSite(m->jit, at) : NULL;
	return site && site->at == at && !site->idle ? m->left - (int32_t) site->before : -1;
}

static struct LinkSites* linkSites(struct JitCore* c, uint32_t key, bool add) {
	for (uint32_t i = jitSlot(key);; i = (i + 1) & ((1u << JIT_TABLE_BITS) - 1)) {
		struct LinkSites* const l = &c->links[i];
		if (l->used && l->key == key) {
			return l;
		}
		if (!l->used) {
			if (!add) {
				return NULL;
			}
			l->used = true;
			l->key = key;
			l->count = 0;
			++c->linksUsed;
			return l;
		}
	}
}

static void addSite(struct LinkSites* l, uint8_t* site) {
	if (l->count == l->capacity) {
		uint32_t const capacity = l->capacity ? l->capacity * 2 : 4;
		uint8_t** const sites = realloc(l->sites, capacity * sizeof(*sites));
		if (!sites) {
			return;
		}
		l->sites = sites;
		l->capacity = capacity;
	}
	l->sites[l->count++] = site;
}

// The valid block for a key. Blocks no longer valid leave the chain as it is walked
static struct Block* lookup(struct JitCore* c, uint32_t key) {
	uint32_t* link = &c->table[jitSlot(key)];
	for (uint32_t index = *link; index; index = *link) {
		struct Block* const b = &c->blocks[index - 1];
		if (!b->valid) {
			*link = b->next;
		} else if (b->key == key) {
			return b;
		} else {
			link = &b->next;
		}
	}
	return NULL;
}

static bool addToPage(struct Plx* m, const struct Block* b, uint32_t entry) {
	struct PageBlocks* const p = &m->jit->pages[b->page];
	if (p->count == p->capacity) {
		uint32_t const capacity = p->capacity ? p->capacity * 2 : 16;
		uint32_t* const list = realloc(p->list, capacity * sizeof(*list));
		if (!list) {
			return false;
		}
		p->list = list;
		p->capacity = capacity;
	}
	if (!p->count || b->start < p->start) {
		p->start = b->start;
	}
	if (!p->count || b->end > p->end) {
		p->end = b->end;
	}
	p->list[p->count++] = entry;
	if (!m->codePages[b->page]) {
		m->codePages[b->page] = 1;
		// Writes there are looked at from now on
		plxForgetWrites(m, m->ram + ((size_t) b->page << 12));
	}
	return true;
}

bool plxJitHolds(const struct Plx* m, uint32_t offset, uint32_t size) {
	const struct PageBlocks* const p = &m->jit->pages[offset >> 12];
	uint32_t const at = offset & 0xfff;
	if (at >= p->end || at + size <= p->start) {
		return false;
	}
	for (uint32_t i = 0; i < p->count; ++i) {
		const struct Block* const b = blockOf(m->jit, p->list[i]);
		if (at < b->end && at + size > b->start) {
			return true;
		}
	}
	return false;
}

void plxJitWrote(struct Plx* m, uint32_t offset, uint32_t size) {
	struct PlxJit* const j = m->jit;
	struct PageBlocks* const p = &j->pages[offset >> 12];
	uint32_t const at = offset & 0xfff;
	if (at >= p->end || at + size <= p->start) {
		return;
	}
	for (uint32_t i = 0; i < p->count;) {
		uint32_t const entry = p->list[i];
		struct Block* const b = blockOf(j, entry);
		if (at < b->end && at + size > b->start) {
			forget(j, entry);
			p->list[i] = p->list[--p->count];
		} else {
			++i;
		}
	}
	if (!p->count) {
		m->codePages[offset >> 12] = 0;
	}
}

// Whether a block is a reading loop, and which registers it writes
static bool readingLoop(const struct Inst* insts, int count, uint32_t address, uint32_t* written) {
	const struct Inst* const last = &insts[count - 1];
	if (last->kind != I_B || last->link || (last->target & ~1u) != address) {
		return false;
	}
	uint32_t w = 0;
	bool loads = false;
	for (int i = 0; i < count - 1; ++i) {
		const struct Inst* const in = &insts[i];
		if (in->rd == 15) {
			return false;
		}
		switch (in->kind) {
		case I_ALU:
			if (in->op < ALU_TST || in->op > ALU_CMN) {
				w |= 1u << in->rd;
			}
			break;
		case I_MEM:
			if (!in->load || in->writeback || in->size == 8) {
				return false;
			}
			w |= 1u << in->rd;
			loads = true;
			break;
		case I_MUL:
			w |= 1u << in->rd;
			break;
		default:
			return false;
		}
		if (in->setFlags) {
			w |= 1u << 16;
		}
	}
	*written = w;
	return loads;
}

static bool full(const struct PlxJit* j, const struct JitCore* c) {
	return c->blockCount == MAX_BLOCKS || j->codeNext + BLOCK_ROOM > j->codeEnd || c->linksUsed > (1u << JIT_TABLE_BITS) / 2 || j->siteCount + 8 * MAX_INSTS > MAX_SITES;
}

void plxJitLoading(struct Plx* m, const uint8_t* ram) {
	for (uint32_t p = 0; m->codePages && p < RAM_PAGES; ++p) {
		if (m->codePages[p] && memcmp(m->ram + ((size_t) p << 12), ram + ((size_t) p << 12), 4096)) {
			plxJitWrote(m, p << 12, 4096);
		}
	}
}

// NULL where code isn't in plain memory
static struct Block* compile(struct Plx* m, int core, uint32_t address, bool thumb) {
	struct PlxJit* const j = m->jit;
	struct JitCore* const c = &j->core[core];
	uint8_t* const host = plxWholePage(m, address, false, jitPrivileged(core));
	if (!host) {
		return NULL;
	}
	if (full(j, c)) {
		plxJitFlush(m);
	}
	if (!addMap(c, address & ~0xfffu, host)) {
		return NULL;
	}
	uint32_t const width = thumb ? 2 : 4;
	struct Inst insts[MAX_INSTS];
	uint32_t at = address;
	int count = 0;
	do {
		struct Inst* const in = &insts[count++];
		memset(in, 0, sizeof(*in));
		if (thumb) {
			uint16_t opcode;
			memcpy(&opcode, host + (at & 0xfff), 2);
			plxDecode(in, at, opcode, true);
		} else {
			uint32_t opcode;
			memcpy(&opcode, host + (at & 0xfff), 4);
			plxDecode(in, at, opcode, false);
		}
		at += width;
	} while ((!plx_instEndsBlock(&insts[count - 1]) || insts[count - 1].kind == I_MSR || insts[count - 1].kind == I_COPROC) && (at & 0xfff) && count < MAX_INSTS);
	uint32_t const index = c->blockCount;
	struct Block* const b = &c->blocks[index];
	*b = (struct Block) {
		.key = address | thumb,
		.page = host >= m->ram && host < m->ram + PLX_RAM ? (int) ((size_t) (host - m->ram) >> 12) : PAGE_FIXED,
		.start = (uint16_t) (address & 0xfff),
		.end = (uint16_t) (((at - 1) & 0xfff) + 1),
		.count = (uint16_t) count,
		.valid = true,
		.host = host,
	};
	b->isIdle = readingLoop(insts, count, address, &b->idle.written);
	j->idleNow = b->isIdle;
	struct JitLink links[MAX_LINKS];
	int linkCount = 0;
	uint8_t* const start = j->codeNext;
	if (!compileBlock(j, core, b, insts, links, &linkCount) || (b->page >= 0 && !addToPage(m, b, (uint32_t) core << 28 | index))) {
		return NULL;
	}
	++c->blockCount;
	if (perfMap) {
		char name[32];
		snprintf(name, sizeof(name), "%c%c_%08x", thumb ? 't' : 'a', jitPrivileged(core) ? 'k' : 'u', address);
		jitNameCode(start, j->codeNext, name);
	}
	for (int i = 0; i < linkCount; ++i) {
		const struct Block* const to = links[i].key == b->key ? b : lookup(c, links[i].key);
		if (to) {
			patchJump(j, links[i].site, to->entry);
		}
		addSite(linkSites(c, links[i].key, true), links[i].site);
	}
	const struct LinkSites* const l = linkSites(c, b->key, false);
	for (uint32_t i = 0; l && i < l->count; ++i) {
		patchJump(j, l->sites[i], b->entry);
	}
	b->next = c->table[jitSlot(b->key)];
	c->table[jitSlot(b->key)] = index + 1;
	return b;
}

const uint8_t* plxJitSystem(struct Plx* m, uint32_t address, uint32_t count) {
	struct PlxJit* const j = m->jit;
	const struct JitCore* const c = &j->core[JIT_KERNEL];
	// The interrupt mask is looked at one instruction late, so one must follow in this slice
	if (m->left <= (int32_t) count || !plxJitSystemStep(m, address)) {
		return NULL;
	}
	m->left -= (int32_t) count;
	if ((m->s.cpu.cpsr & 0x1f) == MODE_USER || !mapsFine(m, JIT_KERNEL)) {
		return c->look;
	}
	bool const thumb = m->s.cpu.cpsr & PSR_T;
	uint32_t const key = (m->s.cpu.r[15] - (thumb ? 2 : 4)) | thumb;
	const struct JitEntry* const fast = &c->entries[jitSlot(key)];
	return fast->key == key ? fast->entry : c->look;
}

int32_t plxJitRun(struct Plx* m) {
	struct PlxJit* const j = m->jit;
	bool ran = false;
	int32_t steps = 1;
	while (m->left > 0) {
		// (a way out through the system may have come back to the program, or from it)
		int const core = (m->s.cpu.cpsr & 0x1f) != MODE_USER ? JIT_KERNEL : j->user;
		struct JitCore* const c = &j->core[core];
		if (!mapsFine(m, core)) {
			checkMaps(m, core);
		}
		bool const thumb = m->s.cpu.cpsr & PSR_T;
		uint32_t const address = m->s.cpu.r[15] - (thumb ? 2 : 4);
		if (!thumb && (address & 3)) {
			break;
		}
		uint32_t const key = address | thumb;
		struct JitEntry* const fast = &c->entries[jitSlot(key)];
		if (fast->key != key) {
			const struct Block* b = lookup(c, key);
			if (!b) {
				b = compile(m, core, address, thumb);
				checkMaps(m, core);
				if (!b) {
					break;
				}
			}
			*fast = (struct JitEntry) { .key = key, .entry = b->entry };
		}
		ran = true;
		m->jitSite = 0;
		uint32_t const why = j->enter(m, fast->entry);
		if (why == EXIT_REST) {
			steps = m->left;
			break;
		}
		if (why == EXIT_SITE) {
			const struct JitSite* const site = findSite(j, (uint32_t) (m->jitSite - (uintptr_t) j->code));
			m->s.cpu.r[15] = site->pc + ((m->s.cpu.cpsr & PSR_T) ? 2 : 4);
			m->left -= (int32_t) site->before;
			break;
		}
	}
	if (ran) {
		plxRefetch(m);
		// (as the last instruction found it: one that changes it is never a slice's last here)
		if (m->left <= 0) {
			m->s.cpu.irqMasked = m->s.cpu.cpsr & PSR_I;
		}
	}
	return steps;
}
