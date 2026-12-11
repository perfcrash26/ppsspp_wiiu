// Copyright (c) 2026- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

// The Wii U GX2 backend's vertex copy reuse (GPU/GX2/VertexReuseGX2) and the GE write tracking it relies on
// (WiiU/WiiUGeWrites): when an earlier ring copy of PSP vertex bytes may be reused, and when it must not. Runs on any
// host: the PSP memory arena is a plain buffer here (the stubs below stand in for Common/MemArenaWiiU.cpp).

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "GPU/GX2/VertexReuseGX2.h"
#include "WiiU/WiiUGeWrites.h"
#include "UnitTest.h"

namespace {
std::vector<uint8_t> g_arena(1024 * 1024);
int g_barriers;
}

// stand-ins for the platform: one view, identical to the arena block
uint8_t *WiiU_ArenaBlock(size_t *size) {
	*size = g_arena.size();
	return g_arena.data();
}
uint8_t *WiiU_ArenaPointer(const uint8_t *p) {
	return p >= g_arena.data() && p < g_arena.data() + g_arena.size() ? (uint8_t *)p : nullptr;
}
uint8_t *WiiU_ArenaRange(const void *p, size_t n) {
	uint8_t *a = WiiU_ArenaPointer((const uint8_t *)p);
	if (!a || !n)
		return a;
	return WiiU_ArenaPointer((const uint8_t *)p + n - 1) == a + n - 1 ? a : nullptr;
}
void WiiU_DmaBarrier(const void *, size_t) { g_barriers++; }

bool TestWiiUVertexReuse() {
	VertexReuseGX2 reuse;
	reuse.Reset();
	const uint8_t *src = g_arena.data() + 0x10000;
	uint8_t copyA[64], copyB[64];

	// same frame, epoch, ring and pages: reused
	reuse.Note(src, 256, 0, copyA);
	EXPECT_TRUE(reuse.Find(src, 256, 0) == copyA);
	// a different size or source is not
	EXPECT_TRUE(reuse.Find(src, 128, 0) == nullptr);
	EXPECT_TRUE(reuse.Find(src + 4, 256, 0) == nullptr);
	// the ring wrapped since: the copy may be overwritten
	EXPECT_TRUE(reuse.Find(src, 256, 1) == nullptr);

	// a GE write elsewhere keeps it; a write to its pages ends it
	WiiU_GeWrotePages(g_arena.data() + 0x40000, 512);
	EXPECT_TRUE(reuse.Find(src, 256, 0) == copyA);
	WiiU_GeWrotePages(src + 100, 4);
	EXPECT_TRUE(reuse.Find(src, 256, 0) == nullptr);

	// a sync point (the CPU may have run) ends every copy
	reuse.Note(src, 256, 0, copyB);
	EXPECT_TRUE(reuse.Find(src, 256, 0) == copyB);
	WiiU_GeSyncPoint();
	EXPECT_TRUE(reuse.Find(src, 256, 0) == nullptr);

	// a new frame ends every copy
	reuse.Note(src, 256, 0, copyA);
	reuse.BeginFrame();
	EXPECT_TRUE(reuse.Find(src, 256, 0) == nullptr);

	// a write outside the arena can't be mapped to pages: treated as a sync point
	reuse.Note(src, 256, 0, copyA);
	uint8_t outside[16];
	WiiU_GeWrotePages(outside, sizeof(outside));
	EXPECT_TRUE(reuse.Find(src, 256, 0) == nullptr);

	// block-transfer destinations: a push inside the newest recorded one finds it while it is unchanged
	const uint8_t *dst = g_arena.data() + 0x80000;
	WiiU_DmaNoteWritten(dst, 4096);
	const uint8_t *lo = nullptr;
	size_t len = 0;
	uint32_t gen = 0;
	EXPECT_TRUE(WiiU_DmaWrittenRegion(dst + 64, 128, &lo, &len, &gen));
	EXPECT_TRUE(lo == dst && len == 4096);
	EXPECT_FALSE(WiiU_DmaWrittenRegion(dst + 4000, 200, &lo, &len, &gen));  // runs past its end

	// its ring mirror: found under the same rules, gone after a sync point
	uint8_t ring[64];
	reuse.AddMirror(dst, 4096, gen, 0, ring, 0);
	EXPECT_TRUE(reuse.FindMirror(dst, 4096, gen, 0) != nullptr);
	EXPECT_TRUE(reuse.FindMirror(dst, 4096, gen, 1) == nullptr);
	WiiU_GeSyncPoint();
	EXPECT_TRUE(reuse.FindMirror(dst, 4096, gen, 0) == nullptr);
	EXPECT_FALSE(WiiU_DmaWrittenRegion(dst + 64, 128, &lo, &len, &gen));
	return true;
}
