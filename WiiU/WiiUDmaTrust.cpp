// Trust in the DMA engine (WiiU/WiiUDmaTrust.h): each boot, engine copies are only used for real after 300 shadow
// copies matched what the CPU copy produced; one mismatch turns the engine off for the boot.
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include <coreinit/cache.h>
#include <dmae/mem.h>
#include <dmae/sync.h>

#include "WiiU/WiiUDmaCopy.h"
#include "WiiU/WiiUDmaTrust.h"
#include "WiiU/WiiULog.h"
#include "WiiU/WiiUMemArena.h"

bool WiiU_DmaShadowCheck(const void *src, const void *expect, size_t n) {
	// the engine copies src (PSP memory) into a heap buffer; compared with what the CPU copy produced
	static uint8_t *buf;
	static size_t bufSize;
	if (n < 64 || !WiiU_DmaArenaContiguous())
		return true;
	const uint8_t *s = WiiU_ArenaRange(src, n);
	if (!s || ((uintptr_t)s & 3))
		return true;
	const size_t words = n & ~(size_t)3;
	if (bufSize < words) {
		free(buf);
		bufSize = (words + 0xFFFF) & ~(size_t)0xFFFF;
		buf = (uint8_t *)memalign(64, bufSize);
		if (!buf) {
			bufSize = 0;
			return true;
		}
	}
	DCFlushRange((void *)s, words);
	DCFlushRange(buf, words);
	DMAEWaitDone(DMAECopyMem(buf, s, (uint32_t)(words / 4), DMAE_SWAP_NONE));
	DCInvalidateRange(buf, words);
	if (memcmp(buf, expect, words) == 0)
		return true;
	return false;
}

namespace {
int g_trust;  // > 0 trusted, 0 verifying, < 0 broken (this boot)
int g_verified;
}

int WiiU_DmaTrust() { return g_trust; }

void WiiU_DmaVerified(bool ok) {
	if (g_trust)
		return;
	if (!ok) {
		g_trust = -1;
		WIIU_LOG("dmacopy: engine copy differed from the CPU copy during verification: engine OFF for this boot\n");
	} else if (++g_verified >= 300) {
		g_trust = 1;
		WIIU_LOG("dmacopy: 300 engine copies matched the CPU copies: engine ON\n");
	}
}

