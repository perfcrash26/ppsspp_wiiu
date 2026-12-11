#pragma once
// The Wii U's GE memory hooks (GPU/GeMemHooks.h): block transfers on the DMA engine (WiiUDmaCopy.h, WiiUCopy.h) and
// the vertex copy reuse's write tracking (WiiUGeWrites.h).
#include <climits>
#include <cstddef>

#include "WiiU/WiiUCopy.h"
#include "WiiU/WiiUDmaCopy.h"
#include "WiiU/WiiUGeWrites.h"

// While an engine block transfer is pending, the GE's published progress stops at its GE cycle: the CPU must not run
// past a transfer whose data hasn't landed, or rewrite its source before the engine reads it. INT_MAX: none pending.
extern int g_wiiuDmaCap;  // WiiU/WiiUDmaCopy.cpp

inline void GeMem_Fence(const void *p, size_t n) { WiiU_DmaBarrier(p, n); }
inline void GeMem_Wrote(const void *p, size_t n) { WiiU_GeWrotePages(p, n); }
inline void GeMem_SyncPoint() { WiiU_GeSyncPoint(); }
inline void GeMem_Copy(void *dst, const void *src, size_t n) { WiiU_BlockCopy(dst, src, n); }
inline void GeMem_TransferDone(int cyclesExecuted) {
	if (g_wiiuDmaCap == INT_MAX && WiiU_DmaPending())
		g_wiiuDmaCap = cyclesExecuted;
}
inline int GeMem_ProgressCap() { return g_wiiuDmaCap; }
