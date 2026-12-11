// See VertexReuseGX2.h.
#include "GPU/GX2/VertexReuseGX2.h"
#include "WiiU/WiiUGeWrites.h"

void VertexReuseGX2::Reset() {
	for (Rep &r : reps_)
		r = {};
	for (Mirror &m : mirrors_)
		m = {};
	nextMirror_ = 0;
	frame_++;
}

u8 *VertexReuseGX2::Find(const u8 *src, size_t n, u32 ringWraps) const {
	const Rep &r = reps_[Slot(src, n)];
	if (r.frame == frame_ && r.wraps == ringWraps && r.src == src && r.n == (u32)n && r.epoch == g_wiiuGeEpoch &&
	    WiiU_GeUnwrittenSince(src, n, r.gen))
		return r.copy;
	return nullptr;
}

void VertexReuseGX2::Note(const u8 *src, size_t n, u32 ringWraps, u8 *copy) {
	reps_[Slot(src, n)] = { src, (u32)n, frame_, ringWraps, copy, g_wiiuGeEpoch, g_wiiuGeWriteGen };
}

VertexReuseGX2::Mirror *VertexReuseGX2::FindMirror(const uint8_t *lo, size_t len, u32 gen, u32 ringWraps) {
	for (Mirror &e : mirrors_) {
		if (e.lo == lo && e.len == (u32)len && e.gen == gen && e.frame == frame_ && e.wraps == ringWraps &&
		    e.epoch == g_wiiuGeEpoch)
			return &e;
	}
	return nullptr;
}

VertexReuseGX2::Mirror *VertexReuseGX2::AddMirror(const uint8_t *lo, size_t len, u32 gen, u32 ringWraps, u8 *ring, uint64_t fence) {
	Mirror *m = &mirrors_[nextMirror_++ & (kMirrors - 1)];
	*m = { lo, (u32)len, gen, frame_, ringWraps, g_wiiuGeEpoch, ring, fence, false };
	return m;
}
