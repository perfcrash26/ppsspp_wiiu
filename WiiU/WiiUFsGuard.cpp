// SD card I/O into the OSMapMemory window, bounced through a heap buffer (WiiU/WiiUFsGuard.h).
#include <algorithm>
#include <malloc.h>
#include <string.h>
#include <sys/iosupport.h>
#include <coreinit/mutex.h>
#include <coreinit/memorymap.h>

#include "WiiU/WiiUFsGuard.h"
#include "WiiU/WiiULog.h"

static devoptab_t fsGuard;
static const devoptab_t *fsOrig;
static const size_t BOUNCE = 256 * 1024;

static bool InMapWindow(const void *p, size_t len) {
	uintptr_t a = (uintptr_t)p, e = a + len;
	return a < 0xE0000000 && e > 0xA0000000;
}

static void NoteBounce() {
	static bool told;
	if (!told) {
		told = true;
		WIIU_LOG("fs: bouncing I/O on mapped memory through a heap buffer\n");
	}
}

// one bounce buffer, taken under a lock (no allocation inside the device callback)
static uint8_t bounceBuf[BOUNCE] __attribute__((aligned(0x40)));
static OSMutex bounceLock;

static ssize_t GuardRead(struct _reent *r, void *fd, char *ptr, size_t len) {
	if (!InMapWindow(ptr, len))
		return fsOrig->read_r(r, fd, ptr, len);
	void *dev = r->deviceData;  // before any printf, which reuses r for the log device
	NoteBounce();
	OSLockMutex(&bounceLock);
	size_t done = 0;
	ssize_t result = 0;
	while (done < len) {
		size_t want = std::min(BOUNCE, len - done);
		r->deviceData = dev;
		ssize_t got = fsOrig->read_r(r, fd, (char *)bounceBuf, want);
		if (got <= 0) {
			result = got;
			break;
		}
		memcpy(ptr + done, bounceBuf, got);
		done += got;
		if ((size_t)got < want)
			break;
	}
	OSUnlockMutex(&bounceLock);
	return done ? (ssize_t)done : result;
}

static ssize_t GuardWrite(struct _reent *r, void *fd, const char *ptr, size_t len) {
	if (!InMapWindow(ptr, len))
		return fsOrig->write_r(r, fd, ptr, len);
	void *dev = r->deviceData;
	NoteBounce();
	OSLockMutex(&bounceLock);
	size_t done = 0;
	ssize_t result = 0;
	while (done < len) {
		size_t n = std::min(BOUNCE, len - done);
		memcpy(bounceBuf, ptr + done, n);
		r->deviceData = dev;
		ssize_t put = fsOrig->write_r(r, fd, (const char *)bounceBuf, n);
		if (put <= 0) {
			result = put;
			break;
		}
		done += put;
		if ((size_t)put < n)
			break;
	}
	OSUnlockMutex(&bounceLock);
	return done ? (ssize_t)done : result;
}

extern "C" void WiiU_GuardFsDma(void) {
	int i = FindDevice("fs:");
	if (i < 0 || fsOrig)
		return;
	OSInitMutex(&bounceLock);
	fsOrig = devoptab_list[i];
	fsGuard = *fsOrig;
	fsGuard.read_r = GuardRead;
	fsGuard.write_r = GuardWrite;
	devoptab_list[i] = &fsGuard;
	WIIU_LOG("fs: guard on device %d '%s' read_r %p dev %p\n", i, fsOrig->name, (void *)fsOrig->read_r, fsOrig->deviceData);
}
