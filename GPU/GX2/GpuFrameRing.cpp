// See GpuFrameRing.h.
#include <cstring>

#include <coreinit/cache.h>

#include "Common/Log.h"
#include "Common/LogReporting.h"
#include "GPU/GX2/GpuFrameRing.h"
#include "WiiU/WiiUHeaps.h"
#include "WiiU/gx2/gx2_api.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

bool GpuFrameRing::Init(size_t size, size_t align, const char *name) {
	align_ = align;
	halfSize_ = size / 2;
	name_ = name;
	base_ = (u8 *)MEM2_alloc((unsigned)size, (unsigned)align);
	half_ = base_;
	pos_ = 0;
	return base_ != nullptr;
}

void GpuFrameRing::Shutdown() {
	MEM2_free(base_);
	base_ = nullptr;
	half_ = nullptr;
}

void GpuFrameRing::BeginFrame(int half) {
	pos_ = 0;
	half_ = base_ + half * halfSize_;
	// the GPU finished the frame that last used this half (Present waits for it): drop its cached view of it
	GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, half_, halfSize_);
}

void GpuFrameRing::ClaimLines(u8 *dst, size_t alignedSize) {
	for (size_t i = 0; i < alignedSize; i += 32)
		asm volatile("dcbz 0,%0" : : "r"(dst + i) : "memory");
}

void GpuFrameRing::Wrap() {
	WARN_LOG_REPORT_ONCE(gx2ringwrap, Log::G3D, "GX2: %s ring wrapped within a frame", name_);
	wraps_++;
	GX2DrawDone();
	pos_ = 0;
	GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, half_, halfSize_);
}

u8 *GpuFrameRing::Alloc(size_t size) {
	if (pos_ + Aligned(size) > halfSize_)
		Wrap();
	return half_ + pos_;
}

u8 *GpuFrameRing::TryAlloc(size_t size) {
	return pos_ + Aligned(size) > halfSize_ ? nullptr : half_ + pos_;
}

u8 *GpuFrameRing::Push(const void *data, size_t size) {
	u8 *dst = Alloc(size);
	ClaimLines(dst, Aligned(size));
	memcpy(dst, data, size);
	DCFlushRange(dst, (uint32_t)size);
	Advance(size);
	return dst;
}

u8 *GpuFrameRing::Reserve(size_t size) {
	u8 *dst = Alloc(size);
	ClaimLines(dst, Aligned(size));
	return dst;
}

void GpuFrameRing::Commit(u8 *dst, size_t used) {
	DCFlushRange(dst, (uint32_t)used);
	Advance(used);
}
