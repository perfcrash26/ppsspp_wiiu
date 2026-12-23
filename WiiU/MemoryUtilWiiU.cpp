// Common/MemoryUtil.h for the Wii U (Common/MemoryUtil.cpp is compiled out, like for the Switch).
// JIT code lives in the codegen area. Under Aroma (and Cemu) that area is either writable or executable, never both;
// OSSwitchSecCodeGenMode flips the whole area and must be called from the codegen core.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <coreinit/cache.h>
#include <coreinit/codegen.h>
#include <coreinit/memexpheap.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>

#include "WiiU/WiiUCores.h"
#include "WiiU/WiiULog.h"

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "Common/MemoryUtil.h"

static MEMHeapHandle rwx_heap;
static u8 *codegen_base;
static u32 codegen_size;
static int codegen_exec = -1;
extern "C" volatile int g_wiiuCodegenExec = -1;  // mirrors codegen_exec for WiiU_CodegenCheckExec

static void CodegenInit() {
	if (codegen_base)
		return;
	void *base = nullptr;
	OSGetCodegenVirtAddrRange(&base, &codegen_size);
	codegen_base = (u8 *)base;
	WIIU_LOG("codegen: area 0x%08X size 0x%08X core %d\n", (u32)(uintptr_t)codegen_base, codegen_size, (int)OSGetCodegenCore());
	codegen_exec = 0;  // the area starts out writable
	g_wiiuCodegenExec = 0;
}

static bool InCodegen(const void *p) {
	return codegen_base && (const u8 *)p >= codegen_base && (const u8 *)p < codegen_base + codegen_size;
}

// The range written since the area was last made writable. After switching back to executable, its data cache lines
// are flushed and its instruction cache lines invalidated, so no stale code survives the switch.
static uintptr_t dirty_start = UINTPTR_MAX, dirty_end;

static void CodegenSetExec(bool exec, const void *ptr, size_t size) {
	uintptr_t p = (uintptr_t)ptr;
	if (!exec && p < dirty_start)
		dirty_start = p;
	if (p + size > dirty_end)
		dirty_end = p + size;
	if (codegen_exec == (int)exec)
		return;
	static int failures, wrongCore;
	if (OSGetCoreId() != OSGetCodegenCore() && wrongCore++ < 10)
		WIIU_LOG("codegen: switch to %s from core %d (codegen core %d), thread %s\n", exec ? "R_X" : "RW_", (int)OSGetCoreId(),
		       (int)OSGetCodegenCore(), OSGetThreadName(OSGetCurrentThread()));
	if (exec && dirty_start < dirty_end) {
		uintptr_t s = dirty_start & ~31u, e = (dirty_end + 31) & ~31u;
		DCFlushRange((void *)s, e - s);
	}
	if (!OSSwitchSecCodeGenMode(exec ? CODEGEN_R_X : CODEGEN_RW_) && failures++ < 10)
		WIIU_LOG("codegen: switch to %s failed\n", exec ? "R_X" : "RW_");
	codegen_exec = exec;
	g_wiiuCodegenExec = exec;
	if (exec && dirty_start < dirty_end) {
		uintptr_t s = dirty_start & ~31u, e = (dirty_end + 31) & ~31u;
		ICInvalidateRange((void *)s, e - s);
		dirty_start = UINTPTR_MAX;
		dirty_end = 0;
	}
}

extern "C" void WiiU_CodegenFixExec(const char *where) {
	static int shown;
	if (shown++ < 20)
		WIIU_LOG("codegen: %s about to run JIT code with the area RW (left writable by an earlier path): switching to R_X\n", where);
	if (codegen_base)
		CodegenSetExec(true, codegen_base, 0);
}

// On the console OSSetThreadAffinity fails (returns 0, attr unchanged) on the running thread itself; it holds when
// another thread sets it while the target waits (console test 12-19; Cemu accepts both). So a short helper thread sets
// it while this one waits in OSJoinThread.
static int AffinitySetter(int mask, const char **argv) {
	return OSSetThreadAffinity((OSThread *)argv, (OSThreadAttributes)mask) ? 1 : 0;
}

extern "C" void WiiU_MoveToCore(int core) {
	OSThread *me = OSGetCurrentThread();
	const uint32_t stackSize = 16 * 1024;
	OSThread *helper = (OSThread *)memalign(16, sizeof(OSThread));
	uint8_t *stack = (uint8_t *)memalign(16, stackSize);
	int ok = 0;
	if (helper && stack && OSCreateThread(helper, AffinitySetter, 1 << core, (char *)me, stack + stackSize, stackSize,
	                                      OSGetThreadPriority(me), OS_THREAD_ATTRIB_AFFINITY_ANY)) {
		OSResumeThread(helper);
		OSJoinThread(helper, &ok);
	}
	free(stack);
	free(helper);
	if (!ok)
		WIIU_LOG("cores: setting the affinity of %s failed\n", OSGetThreadName(me) ? OSGetThreadName(me) : "?");
	// the new affinity applies when the thread is next scheduled
	for (int i = 0; i < 100 && (int)OSGetCoreId() != core; i++)
		OSSleepTicks(OSMicrosecondsToTicks(100));
	const char *name = OSGetThreadName(OSGetCurrentThread());
	WIIU_LOG("cores: thread %s on core %d (asked %d), affinity %x\n", name ? name : "?", (int)OSGetCoreId(), core,
	         (unsigned)(OSGetCurrentThread()->attr & OS_THREAD_ATTRIB_AFFINITY_ANY));
}


bool PlatformIsWXExclusive() {
	return true;
}

void *AllocateExecutableMemory(size_t size) {
	if (!rwx_heap) {
		CodegenInit();
		_assert_msg_(codegen_base && codegen_size, "No codegen area");
		rwx_heap = MEMCreateExpHeapEx(codegen_base, codegen_size, MEM_HEAP_FLAG_ZERO_ALLOCATED | MEM_HEAP_FLAG_USE_LOCK);
	}
	// The heap's headers live in the codegen area and it zero-fills blocks: both are writes, which fault on the
	// console when the area is R_X (the second JIT's allocation, after the MIPS JIT made it executable, froze the console).
	// Switch to RW for the call and back to the mode it was in.
	const int was = codegen_exec;
	CodegenSetExec(false, codegen_base, 0);
	void *ptr = MEMAllocFromExpHeapEx(rwx_heap, size, 0x100);
	if (was == 1)
		CodegenSetExec(true, codegen_base, 0);
	if (!ptr)
		ERROR_LOG(Log::MemMap, "Failed to allocate executable memory (%d)", (int)size);
	return ptr;
}

static void CodegenHeapFree(void *ptr) {
	const int was = codegen_exec;
	CodegenSetExec(false, codegen_base, 0);
	MEMFreeToExpHeap(rwx_heap, ptr);
	if (was == 1)
		CodegenSetExec(true, codegen_base, 0);
}

void FreeExecutableMemory(void *ptr, size_t size) {
	if (ptr && InCodegen(ptr))
		CodegenHeapFree(ptr);
}

void *AllocateMemoryPages(size_t size, uint32_t memProtFlags) {
	size = (size + 4095) & ~(size_t)4095;
	return memalign(4096, size);
}

void FreeMemoryPages(void *ptr, size_t size) {
	if (!ptr)
		return;
	// never free() codegen memory (the earlier Wii U build did, which corrupted the heap)
	if (InCodegen(ptr))
		CodegenHeapFree(ptr);
	else
		free(ptr);
}

void *AllocateAlignedMemory(size_t size, size_t alignment) {
	return memalign(alignment, size);
}

void FreeAlignedMemory(void *ptr) {
	free(ptr);
}

bool ProtectMemoryPages(const void *ptr, size_t size, uint32_t memProtFlags) {
	if ((memProtFlags & (MEM_PROT_WRITE | MEM_PROT_EXEC)) == (MEM_PROT_WRITE | MEM_PROT_EXEC))
		_assert_msg_(false, "Bad memory protect flags %d: W^X is in effect, can't both write and exec", memProtFlags);
	if (InCodegen(ptr))
		CodegenSetExec((memProtFlags & MEM_PROT_EXEC) != 0, ptr, size);
	return true;
}

int GetMemoryProtectPageSize() {
	return 4096;
}

extern "C" void WiiU_PlaceThread(const char *name) {
	if (!strncmp(name, "PoolW", 5)) {
		const char *digits = name + strlen(name);
		while (digits > name && digits[-1] >= '0' && digits[-1] <= '9')
			digits--;
		WiiU_MoveToCore((atoi(digits) & 1) ? 2 : 0);
	} else if (!strcmp(name, "SAS")) {
		WiiU_MoveToCore(2);  // mix next to the emulated CPU (core 1), not on it
	}
}

// DirectoryFileHandle::Close truncates every file it wrote to its written length, which is usually its length
// already. Skip that no-op: Cemu doesn't implement FSA set-length on host files and dies on it (every game save did).
// Linked with -Wl,--wrap=ftruncate (WiiU/WiiUTargets.cmake).
extern "C" int __real_ftruncate(int fd, off_t length);
extern "C" int __wrap_ftruncate(int fd, off_t length) {
	struct stat st;
	if (fstat(fd, &st) == 0 && st.st_size == length)
		return 0;
	return __real_ftruncate(fd, length);
}
