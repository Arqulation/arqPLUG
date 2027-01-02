/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The NAND pages' error correction against the parity chips wrote for pages of zeros, for each of the
// codes: the page as it is, then with one bit flipped a chunk up to as many as the code corrects, the parity's
// own among them, and with one more, which must not come out as the good page. Prints each failure and exits 1 if
// there was one.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gparm/nandecc.h"

enum { PAGE = 4096 + 256 };

static struct NandEcc ecc;
static uint8_t good[PAGE], page[PAGE];

static void hex(uint8_t* to, const char* from) {
	for (; *from; from += 2) {
		char const two[3] = {from[0], from[1], 0};
		*to++ = (uint8_t) strtoul(two, NULL, 16);
	}
}

int main(void) {
	static struct { const char* spare; unsigned errors, chunks, data, spareBytes, parity, unused; } const kinds[NAND_ECC_KINDS] = {
		{"ffff66ffffffffffffffffff8d572f0367c3601bb3c571b6f24e8c9d522d6c7ccbc3121419374e8c9d522d6c7ccbc3121419374e8c9d522d6c7ccbc312141937",
		 8, 4, 515, 0, 13},
		{"ffff66fff5db1e2eea8087f958784579c12db7b40b3277488a20417985fab2d2ffffffffc47061e56fdb6ea663ea97050ae02fe4c9c5bfb2fd652f6bb6e34ee8",
		 16, 2, 1024, 4, 28},
		{"ffffffffffffc69a95042c2e4206fe5eab609951aab2d6238c6de39ca1859f19d3852a3d0a86234fa334dc3c5006dcdd"
		 "ffffffffffffc69a95042c2e4206fe5eab609951aab2d6238c6de39ca1859f19d3852a3d0a86234fa334dc3c5006dcdd",
		 24, 2, 1024, 6, 42},
		{"ffffffffffffc69a95042c2e4206fe5eab609951aab2d6238c6de39ca1859f19d3852a3d0a86234fa334dc3c5006dcdd"
		 "ffffffffffffc69a95042c2e4206fe5eab609951aab2d6238c6de39ca1859f19d3852a3d0a86234fa334dc3c5006dcdd"
		 "ffffffffffffc69a95042c2e4206fe5eab609951aab2d6238c6de39ca1859f19d3852a3d0a86234fa334dc3c5006dcdd"
		 "ffffffffffffc69a95042c2e4206fe5eab609951aab2d6238c6de39ca1859f19d3852a3d0a86234fa334dc3c5006dcdd",
		 24, 4, 1024, 6, 42},
		{"fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffa2b8245390e35bb"
		 "c34df3e614f30e267041f7fd82a516efa322cd1c44be164cf56a8097872e04f482a516efa322cd1c"
		 "44be164cf56a8097872e04f482a516efa322cd1c44be164cf56a8097872e04f482a516efa322cd1c"
		 "44be164cf56a8097872e04f482a516efa322cd1c44be164cf56a8097872e04f482a516efa322cd1c"
		 "44be164cf56a8097872e04f482a516efa322cd1c44be164cf56a8097872e04f4",
		 12, 8, 516, 0, 20, 4},
		// (the first's code over a page of 4096: that sample's last chunk after more zeros, and seven of zeros)
		{"000000000000000000000000ffff66ffffffffffffffffff8d572f0367c3601bb3c571b6f2"
		 "4e8c9d522d6c7ccbc3121419374e8c9d522d6c7ccbc3121419374e8c9d522d6c7ccbc3121419374e8c9d522d6c7ccbc312141937"
		 "4e8c9d522d6c7ccbc3121419374e8c9d522d6c7ccbc3121419374e8c9d522d6c7ccbc312141937",
		 8, 8, 515, 0, 13},
	};
	int failures = 0;
	uint32_t seed = 1;
	for (unsigned k = 0; k < NAND_ECC_KINDS; k++) {
		if (!kinds[k].spare) {
			printf("code %u: no sample\n", k);
			return 1;
		}
		memset(good, 0, sizeof good);
		nandEccInit(&ecc, (enum NandEccKind) k);
		unsigned const data = nandEccPage(&ecc);
		hex(good + data, kinds[k].spare);
		if (nandEccBytes(&ecc) != data + strlen(kinds[k].spare) / 2 || !nandEccClean(&ecc, good)) {
			printf("code %u: the good page isn't clean\n", k);
			failures++;
		}
		unsigned const each = kinds[k].spareBytes + kinds[k].parity, bytes = kinds[k].data + each;
		for (unsigned round = 0; round < 5 * (kinds[k].errors + 1); round++) {
			unsigned const flips = 1 + round % (kinds[k].errors + 1);
			memcpy(page, good, sizeof page);
			for (unsigned chunk = 0; chunk < kinds[k].chunks; chunk++) {
				for (unsigned n = 0; n < flips;) {
					seed = seed * 1103515245 + 12345;
					unsigned const bit = (seed >> 8) % (bytes * 8 - kinds[k].unused), in = bit / 8;
					unsigned const at = in < kinds[k].data ? chunk * kinds[k].data + in :
						kinds[k].spareBytes ? data + chunk * each + in - kinds[k].data :
						kinds[k].chunks * kinds[k].data + (kinds[k].chunks - 1 - chunk) * each + in - kinds[k].data;
					uint8_t const one = (uint8_t) (1u << (bit & 7));
					if ((page[at] ^ good[at]) & one) continue;
					page[at] ^= one;
					n++;
				}
			}
			unsigned const fixed = nandEccCorrect(&ecc, page);
			bool const same = !memcmp(page, good, sizeof page);
			if (flips <= kinds[k].errors ? !same || fixed != kinds[k].chunks * flips : same) {
				printf("code %u: %u flips a chunk, %u put right\n", k, flips, fixed);
				failures++;
			}
		}
	}
	printf("%s\n", failures ? "failed" : "ok");
	return failures != 0;
}
