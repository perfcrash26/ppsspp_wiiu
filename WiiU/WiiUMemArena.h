#pragma once
// PSP memory views and the MEM2 block behind them (Common/MemArenaWiiU.cpp records every view it maps).
#include <cstddef>
#include <cstdint>

// The same bytes as a pointer into a view, at their address in the arena's MEM2 block: a plain heap address that GX2
// and the DMA engine translate correctly (view addresses lose the in-page offset on the console). Null if p is not
// in a view.
uint8_t *WiiU_ArenaPointer(const uint8_t *p);
// The same for the range [p, p + n): its arena address, or null if it isn't one stretch of one view.
uint8_t *WiiU_ArenaRange(const void *p, size_t n);
uint8_t *WiiU_ArenaBlock(size_t *size);  // the arena's MEM2 block and its size
// The guest window has mirror guard pages on both sides (Common/MemArenaWiiU.cpp SyncGuards): an access at
// (base & mask) + off with |off| < 128 KB reads the same physical byte as one at (base + off) & mask.
bool WiiU_ArenaHasGuards();
