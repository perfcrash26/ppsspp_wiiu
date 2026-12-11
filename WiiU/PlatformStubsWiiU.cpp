// Things the rest of PPSSPP links against that the Wii U build leaves out or the toolchain lacks:
// - VR (Common/VR is not built): every query says "no VR";
// - OpenGL feature flags (Common/GPU/OpenGL is not built; the shader generators read gl_extensions);
// - pread (declared by newlib, not implemented for this target);
// - 64-bit atomics (no libatomic for the PowerPC 750): done under one spinlock.
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <sys/types.h>
#include <mutex>
#include <unistd.h>

#include <coreinit/spinlock.h>

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/VR/PPSSPPVR.h"

GLExtensions gl_extensions;
std::string g_all_gl_extensions;
std::string g_all_egl_extensions;
int GLExtensions::GLSLVersion() { return 0; }
bool GLExtensions::VersionGEThan(int major, int minor, int sub) { return false; }

void SetVRAppMode(VRAppMode mode) {}
bool UpdateVRAxis(const AxisInput *axes, size_t count) { return false; }
bool UpdateVRKeys(const KeyInput &key) { return false; }
bool IsPassthroughSupported() { return false; }
bool IsVREnabled() { return false; }
bool IsBigScreenVRMode() { return false; }
bool IsFlatVRGame() { return false; }
bool IsFlatVRScene() { return false; }
bool IsGameVRScene() { return false; }
bool IsImmersiveVRMode() { return false; }

// no processes (imgui's "open in shell")
extern "C" int execvp(const char *file, char *const argv[]) { errno = ENOSYS; return -1; }
extern "C" pid_t waitpid(pid_t pid, int *status, int options) { errno = ECHILD; return -1; }

static std::mutex preadLock;

extern "C" ssize_t pread(int fd, void *buf, size_t n, off_t offset) {
	std::lock_guard<std::mutex> guard(preadLock);
	off_t old = lseek(fd, 0, SEEK_CUR);
	if (old < 0 || lseek(fd, offset, SEEK_SET) < 0)
		return -1;
	ssize_t got = read(fd, buf, n);
	lseek(fd, old, SEEK_SET);
	return got;
}

static OSSpinLock atomicLock;
static bool atomicLockInit;

static void AtomicLock() {
	if (!atomicLockInit) {
		OSInitSpinLock(&atomicLock);
		atomicLockInit = true;
	}
	OSUninterruptibleSpinLock_Acquire(&atomicLock);
}

static void AtomicUnlock() {
	OSUninterruptibleSpinLock_Release(&atomicLock);
}

extern "C" {
uint64_t __atomic_fetch_add_8(volatile void *p, uint64_t v, int) {
	AtomicLock();
	uint64_t old = *(volatile uint64_t *)p;
	*(volatile uint64_t *)p = old + v;
	AtomicUnlock();
	return old;
}

uint64_t __atomic_fetch_sub_8(volatile void *p, uint64_t v, int) {
	AtomicLock();
	uint64_t old = *(volatile uint64_t *)p;
	*(volatile uint64_t *)p = old - v;
	AtomicUnlock();
	return old;
}

bool __atomic_compare_exchange_8(volatile void *p, void *expected, uint64_t desired, bool, int, int) {
	AtomicLock();
	uint64_t cur = *(volatile uint64_t *)p;
	bool ok = cur == *(uint64_t *)expected;
	if (ok)
		*(volatile uint64_t *)p = desired;
	else
		*(uint64_t *)expected = cur;
	AtomicUnlock();
	return ok;
}

uint64_t __atomic_load_8(const volatile void *p, int) {
	AtomicLock();
	uint64_t v = *(const volatile uint64_t *)p;
	AtomicUnlock();
	return v;
}

void __atomic_store_8(volatile void *p, uint64_t v, int) {
	AtomicLock();
	*(volatile uint64_t *)p = v;
	AtomicUnlock();
}

uint64_t __atomic_exchange_8(volatile void *p, uint64_t v, int) {
	AtomicLock();
	uint64_t old = *(volatile uint64_t *)p;
	*(volatile uint64_t *)p = v;
	AtomicUnlock();
	return old;
}
}


// libc functions newlib leaves to the platform (the old Wii U SDK had the same stubs)
#include <sys/stat.h>
#include <unistd.h>

extern "C" mode_t umask(mode_t mask) {
	static mode_t current = 0022;
	mode_t old = current;
	current = mask & 0777;
	return old;
}

extern "C" long sysconf(int name) {
	switch (name) {
	case _SC_NPROCESSORS_ONLN:
	case _SC_NPROCESSORS_CONF:
		return 3;
	default:
		return -1;
	}
}
