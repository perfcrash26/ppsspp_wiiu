#pragma once
// A per-frame GPU data ring (vertices, indices) in MEM2. Each frame writes one half, so the render thread can finish a
// frame while the next is recorded (WiiU/GX2Queue.h). Pushes are aligned and sized to whole cache lines, which are
// claimed with dcbz instead of read: the ring is written once per frame at a new place per draw, so every store would
// first miss and read its line from MEM2 (God of War: ~4.5 MB a frame, 26% of core 1 in memcpy on the console).
// Only the CPU cache is flushed per push; the GPU-side invalidate of the half is done once per frame and after a
// wrap, since within a frame each part of the ring is written before the GPU first reads it.
#include <cstddef>
#include <cstdint>

#include "Common/CommonTypes.h"

class GpuFrameRing {
public:
	// size: both halves; align: the buffer's and every push's alignment (a power of two, a multiple of 32)
	bool Init(size_t size, size_t align, const char *name);
	void Shutdown();
	// The half for this frame (0 or 1, gx2q::FrameHalf()); the GPU finished the frame that used it last.
	void BeginFrame(int half);

	// Room for `size` bytes (wrapping within the frame if needed: waits for the GPU), lines not claimed.
	u8 *Alloc(size_t size);
	// Room for `size` bytes only if it fits without a wrap, else null.
	u8 *TryAlloc(size_t size);
	void Advance(size_t size) { pos_ += Aligned(size); }
	// Alloc + claim lines + copy + flush + advance.
	u8 *Push(const void *data, size_t size);
	// Room for up to `size` bytes with its lines claimed; Commit then keeps the `used` bytes.
	u8 *Reserve(size_t size);
	void Commit(u8 *dst, size_t used);

	static void ClaimLines(u8 *dst, size_t alignedSize);
	size_t Aligned(size_t size) const { return (size + align_ - 1) & ~(align_ - 1); }
	u32 Wraps() const { return wraps_; }  // wraps so far: copies from before one may be overwritten

private:
	void Wrap();

	u8 *base_ = nullptr;
	u8 *half_ = nullptr;
	size_t halfSize_ = 0;
	size_t align_ = 32;
	size_t pos_ = 0;
	u32 wraps_ = 0;
	const char *name_ = "";
};
