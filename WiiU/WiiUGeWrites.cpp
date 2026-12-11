// See WiiUGeWrites.h.
#include "WiiU/WiiUGeWrites.h"

#include <cstdlib>

#include "Core/MemMap.h"
#include "WiiU/WiiUMemArena.h"

uint32_t g_wiiuGeWriteGen = 1;
uint32_t g_wiiuGeEpoch = 1;

namespace {
// page generations of transfer writes, 4 KB pages of the arena block (so mirrors share them)
uint32_t *g_pages;
size_t g_numPages;
const uint8_t *g_block;

bool PagesOf(const void *p, size_t n, uint32_t *first, uint32_t *last) {
	// the table follows the arena block: set up for the first boot's block only, a later boot's block elsewhere left
	// every write untracked (no vertex copy reuse: ~5 points of God of War on the console) or mapped to the wrong pages
	size_t size = 0;
	const uint8_t *block = WiiU_ArenaBlock(&size);
	if (!g_pages || block != g_block || (size >> 12) != g_numPages) {
		free(g_pages);
		g_block = block;
		g_numPages = size >> 12;
		g_pages = g_block && g_numPages ? (uint32_t *)calloc(g_numPages, sizeof(uint32_t)) : nullptr;
		if (!g_pages)
			return false;
	}
	const uint8_t *a = WiiU_ArenaRange(p, n);
	if (!a || !n || a < g_block)
		return false;
	*first = (uint32_t)((a - g_block) >> 12);
	*last = (uint32_t)((a - g_block + n - 1) >> 12);
	return *last < g_numPages;
}
}  // namespace

void WiiU_GeWrotePages(const void *p, size_t n) {
	uint32_t first, last;
	if (!PagesOf(p, n, &first, &last)) {
		if (n)
			WiiU_GeSyncPoint();  // a write we can't map to pages (several views, no table): no earlier copy is reused
		return;
	}
	const uint32_t gen = ++g_wiiuGeWriteGen;
	for (uint32_t i = first; i <= last; i++)
		g_pages[i] = gen;
}

bool WiiU_GeUnwrittenSince(const void *p, size_t n, uint32_t gen) {
	uint32_t first, last;
	if (!PagesOf(p, n, &first, &last))
		return false;  // not tracked: assume written
	for (uint32_t i = first; i <= last; i++)
		if (g_pages[i] > gen)
			return false;
	return true;
}

// --- block-transfer destinations (WiiU_DmaNoteWritten / WiiU_DmaWrittenRegion in WiiUGeWrites.h) ---
namespace {
struct Range { uintptr_t lo, hi; uint32_t epoch, gen; };
Range g_written[64];
unsigned g_writtenNext;
}

void WiiU_DmaNoteWritten(const void *dst, size_t n) {
	g_written[g_writtenNext++ & 63] = { (uintptr_t)dst, (uintptr_t)dst + n, g_wiiuGeEpoch, g_wiiuGeWriteGen };
}

bool WiiU_DmaWrittenRegion(const void *p, size_t n, const uint8_t **lo, size_t *len, uint32_t *gen) {
	const uintptr_t a = (uintptr_t)p, b = a + n;
	for (unsigned k = 1; k <= 64; k++) {
		const Range &r = g_written[(g_writtenNext - k) & 63];
		if (r.lo <= a && b <= r.hi) {
			if (r.epoch != g_wiiuGeEpoch || !WiiU_GeUnwrittenSince(p, n, r.gen))
				return false;
			*lo = (const uint8_t *)r.lo;
			*len = r.hi - r.lo;
			*gen = r.gen;
			return true;
		}
	}
	return false;
}
