#pragma once
// Copies between PSP memory ranges on the DMA engine (DMAE), for block transfers and vertex copies.
// The recipe that tested correct on every core (a copy test on the console): flush both ranges with a sync, give
// the engine the MEM2 heap addresses of the arena block (WiiU_ArenaPointer: the views lose the in-page offset in
// OSEffectiveToPhysical), wait for the timestamp, invalidate the destination before the CPU reads it. Only whole
// 32-byte lines go to the engine (the head and tail bytes are copied by the CPU), so an invalidate never drops a
// CPU write next to the copy.
#include <cstddef>
#include <cstdint>

// Starts the copy; returns its fence (> 0), or 0 when the engine can't take it (not one arena stretch, the arena
// not physically contiguous, too small): the caller copies on the CPU. dst/src are PSP memory pointers (views).
uint64_t WiiU_DmaCopy(void *dst, const void *src, size_t n);
// Waits for every copy started so far (up to fence), then invalidates their destinations for the CPU.
void WiiU_DmaWaitAll();
bool WiiU_DmaPending();  // copies started and not waited for
// The arena block is physically contiguous (the engine works on it only then; checked once per block).
bool WiiU_DmaArenaContiguous();
// A copy into a GPU-only heap destination (vertex ring); returns its fence or 0 (copy on the CPU). The GPU must not read
// the destination before DMAEWaitDone(fence) (DrawEngineGX2 queues that wait on the render thread).
uint64_t WiiU_DmaCopyToGpu(void *heapDst, const void *src, size_t n);
