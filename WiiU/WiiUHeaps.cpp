#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memfrmheap.h>
#include <coreinit/memheap.h>

#include <algorithm>
#include <vector>
#include "WiiU/WiiUHeaps.h"
#define GX2Q_NO_MACROS
#include "WiiU/GX2Queue.h"


static MEMHeapHandle mem1_heap;
static MEMHeapHandle bucket_heap;

// Frees of GPU memory: queued like GX2 calls, so they come after every call recorded before them, then held on the
// render thread until the GPU has finished those calls (WiiU_FreeDeferred, after a frame's GX2DrawDone).
namespace {
struct PendingFree { void *ptr; MEMHeapHandle heap; };  // heap null: the default (MEM2) heap
std::vector<PendingFree> g_pendingFrees;
void DeferFree(void *ptr, MEMHeapHandle heap) {
	gx2q::Call([ptr, heap] { g_pendingFrees.push_back({ ptr, heap }); });
}
}  // namespace

void WiiU_FreeDeferred(void) {
	for (const PendingFree &f : g_pendingFrees) {
		if (f.heap)
			MEMFreeToExpHeap(f.heap, f.ptr);
		else
			MEMFreeToDefaultHeap(f.ptr);
	}
	g_pendingFrees.clear();
}

// an allocation failed: wait for the GPU and give the pending frees back, so the caller can try once more
static void ReclaimDeferred() {
	if (gx2q::Recording()) {
		GX2DrawDone();  // routed through the queue: the render thread and the GPU are done with everything so far
		gx2q::CallSync([] { WiiU_FreeDeferred(); });
	} else if (!g_pendingFrees.empty()) {  // direct mode: this thread owns GX2 and the list
		GX2DrawDone();
		WiiU_FreeDeferred();
	}
}

static MEMHeapHandle CreateHeapFromFrameHeap(MEMBaseHeapType type) {
	MEMHeapHandle frame = MEMGetBaseHeapHandle(type);
	uint32_t size = MEMGetAllocatableSizeForFrmHeapEx(frame, 4);
	void *mem = MEMAllocFromFrmHeapEx(frame, size, 4);
	// locked: the GX2 render thread frees into these too (WiiU/GX2Queue.h)
	return mem ? MEMCreateExpHeapEx(mem, size, MEM_HEAP_FLAG_USE_LOCK) : nullptr;
}

static void DestroyHeap(MEMHeapHandle &heap, MEMBaseHeapType type) {
	if (!heap)
		return;
	MEMDestroyExpHeap(heap);
	MEMFreeToFrmHeap(MEMGetBaseHeapHandle(type), MEM_FRM_HEAP_FREE_ALL);
	heap = nullptr;
}

extern "C" {

void WiiU_MemoryInit(void) {
	if (!mem1_heap)
		mem1_heap = CreateHeapFromFrameHeap(MEM_BASE_HEAP_MEM1);
	if (!bucket_heap)
		bucket_heap = CreateHeapFromFrameHeap(MEM_BASE_HEAP_FG);
}

void WiiU_MemoryRelease(void) {
	WiiU_FreeDeferred();
	DestroyHeap(mem1_heap, MEM_BASE_HEAP_MEM1);
	DestroyHeap(bucket_heap, MEM_BASE_HEAP_FG);
}

void *MEM2_alloc(unsigned int size, unsigned int align) {
	void *p = MEMAllocFromDefaultHeapEx(size, align);
	if (!p) {
		ReclaimDeferred();
		p = MEMAllocFromDefaultHeapEx(size, align);
	}
	return p;
}

// GPU memory frees wait for the GPU (DeferFree above)
void MEM2_free(void *ptr) {
	if (ptr)
		DeferFree(ptr, nullptr);
}

void *MEM1_alloc(unsigned int size, unsigned int align) {
	if (!mem1_heap)
		return nullptr;
	void *p = MEMAllocFromExpHeapEx(mem1_heap, size, align < 4 ? 4 : align);
	if (!p) {
		ReclaimDeferred();
		p = MEMAllocFromExpHeapEx(mem1_heap, size, align < 4 ? 4 : align);
	}
	return p;
}

void MEM1_free(void *ptr) {
	if (ptr && mem1_heap)
		DeferFree(ptr, mem1_heap);
}

void *MEMBucket_alloc(unsigned int size, unsigned int align) {
	if (!bucket_heap)
		return nullptr;
	void *p = MEMAllocFromExpHeapEx(bucket_heap, size, align < 4 ? 4 : align);
	if (!p) {
		ReclaimDeferred();
		p = MEMAllocFromExpHeapEx(bucket_heap, size, align < 4 ? 4 : align);
	}
	return p;
}

void MEMBucket_free(void *ptr) {
	if (ptr && bucket_heap)
		DeferFree(ptr, bucket_heap);
}

uint32_t MEM2_avail(void) {
	return MEMGetTotalFreeSizeForExpHeap(MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2));
}

uint32_t MEM1_avail(void) {
	return mem1_heap ? MEMGetTotalFreeSizeForExpHeap(mem1_heap) : 0;
}

uint32_t MEMBucket_avail(void) {
	return bucket_heap ? MEMGetTotalFreeSizeForExpHeap(bucket_heap) : 0;
}

}  // extern "C"
