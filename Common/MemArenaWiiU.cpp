// Copyright (C) 2003 Dolphin Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#include "ppsspp_config.h"
#include "WiiU/WiiULog.h"

#if PPSSPP_PLATFORM(WIIU)

#include <cstdio>
#include <cstring>
#include <coreinit/memory.h>
#include <coreinit/memorymap.h>
#include <coreinit/time.h>

#include "Common/Log.h"
#include "Common/MemArena.h"
#include "WiiU/WiiUHeaps.h"

#define OS_MMAP_PAGE_SIZE 0x20000  // OSMapMemory works in 128 KB pages
#define OS_MMAP_RW OS_MAP_MEMORY_READ_WRITE
#include "WiiU/WiiUMemArena.h"

// PSP memory is one MEM2 block; views of it are mapped with OSMapMemory inside one virtual window reserved up front
// (Find4GBBase). Allocating each view at a fixed address is not supported by Cemu, whose OSAllocVirtAddr asserts on
// fixed addresses and on alignments other than 1.

size_t MemArena::roundup(size_t x) { return (x + (OS_MMAP_PAGE_SIZE - 1)) & ~(size_t)(OS_MMAP_PAGE_SIZE - 1); }
static void *rounddown(void *addr) { return (void *)((uintptr_t)addr & ~(uintptr_t)(OS_MMAP_PAGE_SIZE - 1)); }

bool MemArena::NeedsProbing() { return false; }

// The PSP memory block is kept for the app's lifetime and reused by every boot: freed at each stopgame, the next boot's
// block landed wherever MEM2 had room by then (whatever the menu and the last game left in the low part of the heap),
// and its place sets God of War's speed on the console by ~5 points (measured: 63.3% at 0x15800000, 57.7-59.1% at
// 0x1C720000-0x209E0000, both CPU cores). The first boot's block is the low one; later boots keep it. A bigger request
// replaces it. Zeroed for each boot, like the fresh pages upstream maps.
static u8 *s_keptBlock;
static size_t s_keptSize;

bool MemArena::GrabMemSpace(size_t size) {
	if (s_keptBlock && s_keptSize < size) {
		MEM2_free(s_keptBlock);
		s_keptBlock = nullptr;
		s_keptSize = 0;
	}
	if (!s_keptBlock) {
		s_keptBlock = (u8 *)MEM2_alloc(size, OS_MMAP_PAGE_SIZE);
		s_keptSize = s_keptBlock ? size : 0;
	}
	memblock = s_keptBlock;
	memsize = memblock ? size : 0;
	if (memblock)
		memset(memblock, 0, size);
	WIIU_LOG("MemArena: %u bytes at 0x%08X (physical 0x%08X)\n", (unsigned)size, (u32)(uintptr_t)memblock,
	       memblock ? (u32)OSEffectiveToPhysical((uint32_t)(uintptr_t)memblock) : 0);
	return memblock != nullptr;
}

void MemArena::ReleaseSpace() {
	memblock = nullptr;  // kept in s_keptBlock for the next boot
}

static u8 *s_window;
static size_t s_windowSize;
// One page of scratch memory mapped on every window page that has no view: a bad guest access (the IR still performs
// it after reporting it) lands there instead of faulting, as upstream's fault handler would let it.
static u8 *s_dummyPage;

static bool InWindow(void *p, size_t size) {
	return s_window && (u8 *)p >= s_window && (u8 *)p + size <= s_window + s_windowSize;
}

static void MapDummy(u8 *start, size_t size) {
	if (!s_dummyPage)
		return;
	const uint32_t phys = OSEffectiveToPhysical((uint32_t)(uintptr_t)s_dummyPage);
	for (size_t off = 0; off < size; off += OS_MMAP_PAGE_SIZE)
		OSMapMemory((uint32_t)(uintptr_t)(start + off), phys, OS_MMAP_PAGE_SIZE, OS_MMAP_RW);
}

static void UnmapDummy(u8 *start, size_t size) {
	if (!s_dummyPage)
		return;
	for (size_t off = 0; off < size; off += OS_MMAP_PAGE_SIZE)
		OSUnmapMemory((uint32_t)(uintptr_t)(start + off), OS_MMAP_PAGE_SIZE);
}

// Guard pages around the window: the one after it maps the same physical page as the window's first page, the one
// before it the window's last page. The IR backend masks a base register once and adds each access's offset after
// (Core/MIPS/PPC/IrPpcJit.cpp GuestAddress); (base & mask) + off then leaves the window by less than a page exactly
// when (base + off) & mask wraps, and the guard turns it into the same physical byte. Re-synced after every view
// change, since a view can cover the first or the last page.
static bool s_guards;
static void SyncGuards() {
	if (!s_guards)
		return;
	const size_t P = OS_MMAP_PAGE_SIZE;
	u8 *after = s_window + s_windowSize, *before = s_window - P;
	OSUnmapMemory((uint32_t)(uintptr_t)after, P);
	OSUnmapMemory((uint32_t)(uintptr_t)before, P);
	OSMapMemory((uint32_t)(uintptr_t)after, OSEffectiveToPhysical((uint32_t)(uintptr_t)s_window), P, OS_MMAP_RW);
	OSMapMemory((uint32_t)(uintptr_t)before, OSEffectiveToPhysical((uint32_t)(uintptr_t)(s_window + s_windowSize - P)), P,
	            OS_MMAP_RW);
}

// Views by address, for WiiU_ArenaPointer (WiiU/WiiUMemArena.h). Views never overlap, so the order doesn't matter.
namespace {
struct ViewRec { const u8 *ptr; size_t size; s64 offset; };
ViewRec s_views[32];
int s_numViews;
u8 *s_block;  // the arena's block (one arena: PSP memory)
size_t s_blockSize;
}  // namespace

bool WiiU_ArenaHasGuards() {
	return s_guards;
}

u8 *WiiU_ArenaBlock(size_t *size) {
	*size = s_blockSize;
	return s_block;
}

u8 *WiiU_ArenaPointer(const u8 *p) {
	if (!s_block)
		return nullptr;
	// the view that matched last first: nearly every call is PSP RAM (engine copies, GE write tracking)
	static int last;
	if (last < s_numViews) {
		const ViewRec &v = s_views[last];
		if (p >= v.ptr && p < v.ptr + v.size)
			return s_block + v.offset + (p - v.ptr);
	}
	for (int i = 0; i < s_numViews; i++) {
		const ViewRec &v = s_views[i];
		if (p >= v.ptr && p < v.ptr + v.size) {
			last = i;
			return s_block + v.offset + (p - v.ptr);
		}
	}
	return nullptr;
}

u8 *WiiU_ArenaRange(const void *p, size_t n) {
	u8 *a = WiiU_ArenaPointer((const u8 *)p);
	if (!a || !n)
		return a;
	return WiiU_ArenaPointer((const u8 *)p + n - 1) == a + n - 1 ? a : nullptr;
}

void *MemArena::CreateView(s64 offset, size_t size, void *base) {
	const size_t requested = size;
	size = roundup(size);
	size_t diff = (uintptr_t)base & (OS_MMAP_PAGE_SIZE - 1);
	base = rounddown(base);
	const bool inWindow = InWindow(base, size);
	if (inWindow)
		UnmapDummy((u8 *)base, size);
	else
		base = (void *)(uintptr_t)OSAllocVirtAddr((uint32_t)(uintptr_t)base, size, OS_MMAP_PAGE_SIZE);
	if (!base || !OSMapMemory((uint32_t)(uintptr_t)base, OSEffectiveToPhysical((uint32_t)(uintptr_t)(memblock + offset)), size,
	                          OS_MMAP_RW)) {
		WIIU_LOG("MemArena: view offset 0x%08X size 0x%08X failed\n", (u32)offset, (u32)size);
		return nullptr;
	}
	u8 *view = (u8 *)base + diff;
	if (inWindow)
		SyncGuards();
	if (s_numViews < (int)(sizeof(s_views) / sizeof(s_views[0]))) {
		s_views[s_numViews++] = { view, requested, offset };
		s_block = memblock;
		s_blockSize = memsize;
	}
	return view;
}

void MemArena::ReleaseView(s64 offset, void *view, size_t size) {
	for (int i = 0; i < s_numViews; i++) {
		if (s_views[i].ptr == view) {
			s_views[i] = s_views[--s_numViews];
			break;
		}
	}
	u8 *start = (u8 *)rounddown(view);
	OSUnmapMemory((uint32_t)(uintptr_t)start, roundup(size));
	if (InWindow(start, roundup(size))) {
		MapDummy(start, roundup(size));
		SyncGuards();
	} else {
		OSFreeVirtAddr((uint32_t)(uintptr_t)start, roundup(size));
	}
}

u8 *MemArena::Find4GBBase() {
	const size_t size = 0x10000000;
	if (!s_window) {
		// Cemu has no OSGetMapVirtAddrRange (leaves the outputs alone) and only accepts alignment 1
		uint32_t va = 0, vs = 0;
		OSGetMapVirtAddrRange(&va, &vs);
		int align = vs ? OS_MMAP_PAGE_SIZE : 1;
		// One guard page on each side (SyncGuards). If the bigger range isn't available, no guards: the IR backend
		// then keeps masking every access (WiiU_ArenaHasGuards).
		const size_t P = OS_MMAP_PAGE_SIZE;
		u8 *range = (u8 *)(uintptr_t)OSAllocVirtAddr(0, size + 2 * P, align);
		if (range) {
			s_window = range + P;
			s_guards = true;
		} else {
			s_window = (u8 *)(uintptr_t)OSAllocVirtAddr(0, size, align);
		}
		s_windowSize = s_window ? size : 0;
		WIIU_LOG("MemArena: window 0x%08X (map range 0x%08X+0x%08X, align %d)\n", (u32)(uintptr_t)s_window, (u32)va, (u32)vs, align);
		if (s_window) {
			s_dummyPage = (u8 *)MEM2_alloc(OS_MMAP_PAGE_SIZE, OS_MMAP_PAGE_SIZE);
			const OSTime t0 = OSGetTime();
			int failed = 0;
			const uint32_t phys = s_dummyPage ? OSEffectiveToPhysical((uint32_t)(uintptr_t)s_dummyPage) : 0;
			for (size_t off = 0; s_dummyPage && off < s_windowSize; off += OS_MMAP_PAGE_SIZE)
				failed += !OSMapMemory((uint32_t)(uintptr_t)(s_window + off), phys, OS_MMAP_PAGE_SIZE, OS_MMAP_RW);
			WIIU_LOG("MemArena: dummy page 0x%08X (physical 0x%08X) on %u pages, %d failed, %.1f ms\n", (u32)(uintptr_t)s_dummyPage,
			       phys, (unsigned)(s_windowSize / OS_MMAP_PAGE_SIZE), failed, OSTicksToMicroseconds(OSGetTime() - t0) / 1000.0);
			if (s_guards && s_dummyPage) {
				SyncGuards();
				WIIU_LOG("MemArena: guard pages at 0x%08X and 0x%08X\n", (u32)(uintptr_t)(s_window - OS_MMAP_PAGE_SIZE),
				       (u32)(uintptr_t)(s_window + s_windowSize));
			} else {
				s_guards = false;
			}
		}
	}
	_assert_msg_(s_window, "Failed to map 256 MB of memory space");
	return s_window;
}

#endif
