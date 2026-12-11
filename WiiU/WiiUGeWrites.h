#pragma once
// What the GE side wrote to PSP memory, for the vertex copy reuse in GPU/GX2: a repeated copy of the same
// source range may reuse the earlier ring copy only within one GE run (the epoch changes wherever the CPU may run
// or look: the end of a run, a deferred GE event, a framebuffer readback) and only if no block transfer wrote the
// source's pages since (4 KB pages of the PSP memory block, so view mirrors share them).
#include <cstddef>
#include <cstdint>

extern uint32_t g_wiiuGeWriteGen;  // bumped by every recorded write
extern uint32_t g_wiiuGeEpoch;     // bumped at every sync point

void WiiU_GeWrotePages(const void *p, size_t n);
bool WiiU_GeUnwrittenSince(const void *p, size_t n, uint32_t gen);  // no page of [p, p + n) written after gen
// Engine block transfers are left pending (WiiU/WiiUDmaCopy.cpp): GE-thread readers and writers of PSP memory call
// WiiU_DmaBarrier first, which waits when [p, p + n) overlaps a pending destination (p == nullptr: any pending
// destination). Display-list memory is covered too (CALL / JUMP targets, a list's start): God of War CALLs bone-matrix
// lists that block transfers wrote. A sync point waits for all of them.
void WiiU_DmaBarrier(const void *p, size_t n);
inline void WiiU_GeSyncPoint() {
	g_wiiuGeEpoch++;
	WiiU_DmaBarrier(nullptr, 0);
}
// Block-transfer destinations, with the GE epoch and write generation (the vertex copy reuse in GPU/GX2). On the GE
// worker thread only.
void WiiU_DmaNoteWritten(const void *dst, size_t n);
// The newest recorded destination holding [p, p + n), still valid (same GE epoch, no page written since): its range
// and write generation
bool WiiU_DmaWrittenRegion(const void *p, size_t n, const uint8_t **lo, size_t *len, uint32_t *gen);
