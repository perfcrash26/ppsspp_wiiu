// See WiiUDmaCopy.h.
#include "WiiU/WiiUDmaCopy.h"
#include "WiiU/WiiULog.h"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include <coreinit/cache.h>
#include <coreinit/memory.h>
#include <coreinit/memorymap.h>
#include <coreinit/thread.h>
#include <dmae/mem.h>
#include <dmae/sync.h>

#include "WiiU/WiiUGeWrites.h"
#include "WiiU/WiiUMemArena.h"

namespace {
// the arena block is used for the engine only if it is physically contiguous (checked once per block)
const uint8_t *g_checkedBlock;
bool g_contiguous;

bool ArenaContiguous() {
	size_t size = 0;
	const uint8_t *block = WiiU_ArenaBlock(&size);
	if (!block)
		return false;
	if (block != g_checkedBlock) {
		g_checkedBlock = block;
		const uint32_t base = OSEffectiveToPhysical((uint32_t)(uintptr_t)block);
		g_contiguous = base != 0;
		for (size_t o = 0; g_contiguous && o < size; o += 0x20000)
			g_contiguous = OSEffectiveToPhysical((uint32_t)(uintptr_t)(block + o)) == base + o;
		WIIU_LOG("dmacopy: arena %p (%u KB) %s\n", (const void *)block, (unsigned)(size >> 10),
		       g_contiguous ? "physically contiguous: engine copies on" : "NOT contiguous: CPU copies");
	}
	return g_contiguous;
}

// arena addresses of destinations to invalidate after the wait (VRAM mirrors and uncached views are different pointers
// to the same bytes, so overlaps are checked in the arena)
struct Pending { uint8_t *dst; size_t n; };
Pending g_pending[256];
int g_numPending;
uint64_t g_lastFence;
OSThread *g_owner;  // the GE thread that started them (sync points on other threads don't touch the list)

bool Overlap(uintptr_t lo, uintptr_t hi) {
	for (int i = 0; i < g_numPending; i++)
		if (lo < (uintptr_t)g_pending[i].dst + g_pending[i].n && (uintptr_t)g_pending[i].dst < hi)
			return true;
	return false;
}
}  // namespace

bool WiiU_DmaArenaContiguous() { return ArenaContiguous(); }

uint64_t WiiU_DmaCopy(void *dst, const void *src, size_t n) {
	if (n < 64 || !ArenaContiguous())
		return 0;
	uint8_t *d = WiiU_ArenaRange(dst, n);
	const uint8_t *s = WiiU_ArenaRange(src, n);
	if (!d || !s)
		return 0;
	if ((d < s + n && s < d + n))
		return 0;  // overlapping: the caller's memmove path
	// whole destination lines on the engine; the engine copies words, so the source must share the word offset
	const size_t head = (size_t)(-(uintptr_t)d & 31);
	if (((uintptr_t)(s + head) & 3) || n < head + 32)
		return 0;
	const size_t body = (n - head) & ~(size_t)31;
	if (g_numPending == (int)(sizeof(g_pending) / sizeof(g_pending[0])))
		WiiU_DmaBarrier(nullptr, 0);
	// the CPU reads the source's and writes the destination's partial lines
	WiiU_DmaBarrier(src, head);
	WiiU_DmaBarrier(dst, head);
	WiiU_DmaBarrier((const uint8_t *)src + head + body, n - head - body);
	WiiU_DmaBarrier((const uint8_t *)dst + head + body, n - head - body);
	memcpy(d, s, head);
	memcpy(d + head + body, s + head + body, n - head - body);
	DCFlushRange((void *)(s + head), body);  // with a sync: the engine reads memory (without the sync it read stale data)
	DCFlushRange(d + head, body);  // no dirty line may later overwrite what the engine wrote
	g_lastFence = DMAECopyMem(d + head, s + head, (uint32_t)(body / 4), DMAE_SWAP_NONE);
	g_pending[g_numPending++] = { d + head, body };
	g_owner = OSGetCurrentThread();
	// only the engine's part: the head and tail lines were written by the CPU and may still be dirty in its cache
	WiiU_DmaNoteWritten((const uint8_t *)dst + head, body);
	return g_lastFence;
}

int g_wiiuDmaCap = INT_MAX;  // GPU/GPUCommon.h

void WiiU_DmaWaitAll() {
	if (!g_numPending)
		return;
	DMAEWaitDone(g_lastFence);
	for (int i = 0; i < g_numPending; i++)
		DCInvalidateRange(g_pending[i].dst, g_pending[i].n);  // lines a prefetch may have brought back meanwhile
	g_numPending = 0;
	g_wiiuDmaCap = INT_MAX;
}

bool WiiU_DmaPending() { return g_numPending != 0; }

void WiiU_DmaBarrier(const void *p, size_t n) {
	if (!g_numPending || OSGetCurrentThread() != g_owner)
		return;
	if (p && !n)
		return;
	const uint8_t *a = p ? WiiU_ArenaRange(p, n) : nullptr;
	if (!a || Overlap((uintptr_t)a, (uintptr_t)a + n))  // not one arena stretch: wait for everything
		WiiU_DmaWaitAll();
}


uint64_t WiiU_DmaCopyToGpu(void *heapDst, const void *src, size_t n) {
	// GPU-only destination (a vertex ring in MEM2 heap memory the CPU never reads): flush the source, copy whole words
	// (the ring slot is rounded up to 256 bytes, so up to 3 bytes past n are fine)
	if (n < 64 || !ArenaContiguous() || ((uintptr_t)heapDst & 3))
		return 0;
	const uint8_t *s = WiiU_ArenaRange(src, n);
	if (!s || ((uintptr_t)s & 3))
		return 0;
	const uint32_t pd = OSEffectiveToPhysical((uint32_t)(uintptr_t)heapDst);
	if (!pd || OSEffectiveToPhysical((uint32_t)((uintptr_t)heapDst + n - 1)) != pd + n - 1)
		return 0;
	const size_t words = (n + 3) / 4;
	DCFlushRange((void *)s, words * 4);
	return DMAECopyMem(heapDst, s, (uint32_t)words, DMAE_SWAP_NONE);
}
