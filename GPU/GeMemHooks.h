#pragma once
// Platform hooks into the GE's accesses to PSP memory: one line at each site in the shared GPU code, no #if there.
// Everywhere but the Wii U they do nothing (memcpy for the copy).
//
// Wii U (WiiU/WiiUGeMem.h): block transfers run on the DMA engine and finish lazily, so whatever reads PSP memory that a
// pending transfer may write waits for it first (GeMem_Fence), and the GE's published progress stops at a pending
// transfer (GeMem_TransferDone, GeMem_ProgressCap). The draw path reuses vertex copies of PSP memory between draws, so
// GE writes to PSP memory and the points where the CPU may run end that reuse (GeMem_Wrote, GeMem_SyncPoint).
#include <climits>
#include <cstddef>
#include <cstring>

#include "ppsspp_config.h"
#include "Common/CommonTypes.h"
#include "Core/MemMap.h"

#if PPSSPP_PLATFORM(WIIU)
#include "WiiU/WiiUGeMem.h"
constexpr bool GE_MEM_HOOKS = true;  // for loops that only feed the hooks
#else
constexpr bool GE_MEM_HOOKS = false;
inline void GeMem_Fence(const void *, size_t) {}  // pending copies into [p, p+n) land first; (nullptr, 0): all of them
inline void GeMem_Wrote(const void *, size_t) {}  // the GE writes [p, p+n) (a block transfer)
inline void GeMem_SyncPoint() {}                  // the CPU may run or read PSP memory from here on
inline void GeMem_Copy(void *dst, const void *src, size_t n) { memcpy(dst, src, n); }  // a block transfer line
inline void GeMem_TransferDone(int cyclesExecuted) {}  // a block transfer's copies are started
inline int GeMem_ProgressCap() { return INT_MAX; }     // the GE cycle published progress must stop at
#endif

inline void GeMem_FenceAll() { GeMem_Fence(nullptr, 0); }

// What a list jump, call or start fences: the commands the GE reads next (God of War CALLs bone-matrix lists that
// block transfers wrote).
constexpr u32 GE_FENCE_LIST_BYTES = 4096;

// The same for a PSP address range (nothing when it isn't valid PSP memory).
inline void GeMem_FenceGuest(u32 addr, u32 n) {
	if (Memory::IsValidRange(addr, n))
		GeMem_Fence(Memory::GetPointerUnchecked(addr), n);
}
// A draw's indices (1, 2 or 4 bytes each by the vertex type's index format).
inline void GeMem_FenceIndices(const void *inds, int count, u32 vertType) {
	const int it = (vertType >> 11) & 3;  // GE_VTYPE_IDX_MASK >> GE_VTYPE_IDX_SHIFT
	if (inds && it)
		GeMem_Fence(inds, (size_t)count << (it - 1));
}
inline void GeMem_WroteGuest(u32 addr, u32 n) {
	if (Memory::IsValidRange(addr, n))
		GeMem_Wrote(Memory::GetPointerUnchecked(addr), n);
}
