#pragma once
// Vertex copy reuse for GPU fetch (DrawEngineGX2::PushRawVerts): the raw PSP vertex bytes a draw needs are copied into
// the vertex ring, and an exact repeat of (source, size) in the same frame reuses the earlier ring copy while
// - the GE is still in the same run (no sync point since: the CPU may have rewritten the source; WiiU/WiiUGeWrites.h),
// - no block transfer wrote the source's pages since, and
// - the ring hasn't wrapped since (the copy may be overwritten).
// Mirrors: a push whose source lies in a recent block-transfer destination (God of War: ~268 of ~274 vertex copies a
// frame) is served from one ring copy of that whole destination, valid under the same rules.
#include <cstddef>
#include <cstdint>

#include "Common/CommonTypes.h"

class VertexReuseGX2 {
public:
	void BeginFrame() { frame_++; }
	void Reset();  // device lost: no copy survives

	// The ring copy of [src, src + n) made earlier in this frame and still valid, or null.
	u8 *Find(const u8 *src, size_t n, u32 ringWraps) const;
	void Note(const u8 *src, size_t n, u32 ringWraps, u8 *copy);

	struct Mirror {
		const uint8_t *lo;
		u32 len, gen, frame, wraps, epoch;
		u8 *ring;
		uint64_t fence;  // DMA engine copy into the ring (0: CPU copy)
		bool queued;     // the render thread's wait for the fence is queued
	};
	// The valid mirror of the block-transfer destination [lo, lo + len) written at generation gen, or null.
	Mirror *FindMirror(const uint8_t *lo, size_t len, u32 gen, u32 ringWraps);
	Mirror *AddMirror(const uint8_t *lo, size_t len, u32 gen, u32 ringWraps, u8 *ring, uint64_t fence);

private:
	struct Rep { const u8 *src; u32 n, frame, wraps; u8 *copy; u32 epoch, gen; };
	static constexpr int kReps = 2048, kMirrors = 16;
	Rep reps_[kReps]{};
	Mirror mirrors_[kMirrors]{};
	unsigned nextMirror_ = 0;
	u32 frame_ = 1;

	static unsigned Slot(const u8 *src, size_t n) {
		return (((uintptr_t)src >> 5) ^ ((u32)n * 2654435761u >> 21)) & (kReps - 1);
	}
};
