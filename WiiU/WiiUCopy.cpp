// See WiiUCopy.h.
#include "WiiU/WiiUCopy.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <malloc.h>

#include <coreinit/event.h>
#include <coreinit/memory.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>

#include "WiiU/WiiUDmaCopy.h"
#include "WiiU/WiiUDmaTrust.h"
#include "WiiU/WiiUGeWrites.h"

// The copy helper: a thread on core 2 that copies the second half of a big block transfer while the caller copies the
// first (OSBlockMove).
namespace {
struct CopyJob { uint8_t *dst; const uint8_t *src; size_t n; };
CopyJob g_job;
std::atomic<int> g_done{1};
OSEvent g_start;
OSThread *g_thread;
uint8_t *g_stack;
bool g_started, g_failed;

int HelperMain(int, const char **) {
	for (;;) {
		OSWaitEvent(&g_start);
		OSBlockMove(g_job.dst, g_job.src, (uint32_t)g_job.n, FALSE);
		g_done.store(1, std::memory_order_release);
	}
	return 0;
}

bool EnsureStarted() {
	if (g_started || g_failed)
		return g_started;
	OSInitEvent(&g_start, FALSE, OS_EVENT_MODE_AUTO);
	g_thread = (OSThread *)memalign(16, sizeof(OSThread));
	const int stackSize = 64 * 1024;
	g_stack = (uint8_t *)memalign(16, stackSize);
	if (!g_thread || !g_stack ||
	    !OSCreateThread(g_thread, (OSThreadEntryPointFn)HelperMain, 0, nullptr, g_stack + stackSize, stackSize, 15,
	                    OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
		g_failed = true;
		return false;
	}
	OSSetThreadName(g_thread, "copy helper");
	OSResumeThread(g_thread);
	g_started = true;
	return true;
}
}  // namespace

static bool HelperCopyStart(void *dst, const void *src, size_t n) {
	if (!g_done.load(std::memory_order_acquire) || !EnsureStarted())
		return false;
	g_job = { (uint8_t *)dst, (const uint8_t *)src, n };
	g_done.store(0, std::memory_order_release);
	OSSignalEvent(&g_start);
	return true;
}

static void HelperWait() {
	while (!g_done.load(std::memory_order_acquire))
		;
}

static void CpuCopy(void *dst, const void *src, size_t n);

void WiiU_BlockCopy(void *dst, const void *src, size_t n) {
	// Copies of 4 KB and up go to the DMA engine (WiiUDmaCopy.h); smaller ones stay on the CPU (the engine's setup costs
	// more than they do). Until the engine has proven itself this boot, the CPU copy is the real one and the engine's
	// copy is compared with it. Together with the engine's vertex copies (DrawEngineGX2.cpp) it takes God of War from
	// 44% to 51%; alone it leaves the CPU cache cold for the vertex reads that follow. Engine copies are not waited for
	// here: readers of the destination pass WiiU_DmaBarrier first (WiiUGeWrites.h), and the published GE progress
	// stops at the transfer until then (GPU/GPUCommon.h).
	if (n >= 4096) {
		if (WiiU_DmaTrust() <= 0) {
			CpuCopy(dst, src, n);
			if (WiiU_DmaTrust() == 0) {
				WiiU_DmaVerified(WiiU_DmaShadowCheck(src, dst, n));
			}
			// recorded like an engine destination, so vertex pushes from it are served the same way (DrawEngineGX2.cpp)
			if (WiiU_DmaTrust() <= 0)
				WiiU_DmaNoteWritten(dst, n);
			return;
		}
		if (WiiU_DmaCopy(dst, src, n))
			return;
	}
	CpuCopy(dst, src, n);
}

static void CpuCopy(void *dst, const void *src, size_t n) {
	WiiU_DmaBarrier(src, n);  // reads src, writes dst
	WiiU_DmaBarrier(dst, n);
	// copies of 16 KB and up are split at a destination cache line; the core-2 helper copies the second half while this
	// thread copies the first (cold copies are memory-latency bound, ~100-150 MB/s per core)
	if (n >= 16384) {
		uint8_t *d = (uint8_t *)dst;
		const uint8_t *s = (const uint8_t *)src;
		const size_t half = (((uintptr_t)d + n / 2) & ~(uintptr_t)31) - (uintptr_t)d;
		if (HelperCopyStart(d + half, s + half, n - half)) {
			OSBlockMove(d, s, (uint32_t)half, FALSE);
			HelperWait();
			return;
		}
	}
	OSBlockMove(dst, src, (uint32_t)n, FALSE);
}
