// GX2 render thread, see GX2Queue.h.
#define GX2Q_NO_MACROS
#include "WiiU/GX2Queue.h"
#include "WiiU/WiiULog.h"

#include <algorithm>
#include <cstdio>
#include <malloc.h>

#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/event.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>


uint32_t g_wiiuThin3dBindGen;  // GX2Queue.h

namespace gx2q {
void PublishNow(bool force);
void PublishNow() { PublishNow(true); }

namespace {

// Records: { u32 size (header included, 8-aligned), u32 run }, then the call. size WRAP: continue at offset 0.
const uint32_t RING_SIZE = 4 * 1024 * 1024;
const uint32_t WRAP = 0xFFFFFFFFu;

uint8_t *ring;
OSThread *producer;
OSThread worker;
uint8_t *workerStack;
volatile bool running;
volatile bool stopping;

// positions in [0, RING_SIZE); equal = empty. Written by one side each.
volatile uint32_t writePos, readPos;
uint32_t pending;  // producer: the end of the last reserved record (published by PublishNow)
uint32_t cursor;   // producer: where the next record goes (writePos lags it while records are unpublished)
uint32_t claimEnd;  // producer: ring lines below this offset are claimed (dcbz) in this lap
uint32_t unpublished;  // producer: records since the last real publish
OSTime lastSignal;
constexpr int kSignalUs = 100;        // routine wakeups of the render thread at most this often (us)
constexpr uint32_t kPublishEvery = 32;  // records per publish (and at every Kick)
volatile uint32_t workerSleeping, producerWaiting;
OSEvent workEvent, progressEvent;


inline uint32_t LoadAcquire(volatile uint32_t *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
inline void StoreRelease(volatile uint32_t *p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
inline void Fence() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// the producer waits for the worker to move readPos (more room, or a Sync target reached)
void WaitProgress(uint32_t seenRead) {
	PublishNow();  // the worker can only make progress on published records
	StoreRelease(&producerWaiting, 1);
	Fence();
	// Timed: the flag/position handshake needs a store-load fence, and Cemu's multi-core recompiler lost one (both
	// threads asleep, GoW -> GTA). A missed wakeup now costs <= 200 us.
	if (LoadAcquire(&readPos) == seenRead)
		OSWaitEventWithTimeout(&progressEvent, OSMicrosecondsToTicks(200));
	StoreRelease(&producerWaiting, 0);
}

int Worker(int, const char **) {
	for (;;) {
		uint32_t r = readPos;
		uint32_t w = LoadAcquire(&writePos);
		if (r == w) {
			if (stopping)
				break;
			StoreRelease(&workerSleeping, 1);
			Fence();
			// the producer signals at most every kSignalUs (routine publishes, PublishNow), so sleep at most that long
			if (LoadAcquire(&writePos) == r && !stopping)
				OSWaitEventWithTimeout(&workEvent, OSMicrosecondsToTicks(kSignalUs));
			StoreRelease(&workerSleeping, 0);
			continue;
		}
		const uint32_t size = *(uint32_t *)(ring + r);
		if (size == WRAP) {
			r = 0;
		} else {
			void (*run)(void *) = *(void (**)(void *))(ring + r + 4);
			run(ring + r + 8);
			r += size;
		}
		StoreRelease(&readPos, r);
		Fence();
		if (LoadAcquire(&producerWaiting))
			OSSignalEvent(&progressEvent);
	}
	return 0;
}

}  // namespace

void Start(int core, bool enable) {
	producer = OSGetCurrentThread();
	if (!enable) {
		WIIU_LOG("gx2q: off, GX2 on the main thread (core %d)\n", (int)OSGetCoreId());
		return;
	}
	ring = (uint8_t *)memalign(64, RING_SIZE);
	workerStack = (uint8_t *)memalign(16, 64 * 1024);
	OSInitEvent(&workEvent, FALSE, OS_EVENT_MODE_AUTO);
	OSInitEvent(&progressEvent, FALSE, OS_EVENT_MODE_AUTO);
	writePos = readPos = 0;
	pending = cursor = unpublished = 0;
	stopping = false;
	// priority 15: just above the default 16 of the other core-2 threads (pool workers, SAS mixing)
	if (!ring || !workerStack ||
	    !OSCreateThread(&worker, (OSThreadEntryPointFn)Worker, 0, nullptr, workerStack + 64 * 1024, 64 * 1024, 15,
	                    (OSThreadAttributes)(1 << core))) {
		WIIU_LOG("gx2q: could not start the render thread, GX2 stays on the main thread\n");
		return;
	}
	OSSetThreadName(&worker, "gx2 render");
	OSResumeThread(&worker);
	running = true;
	WIIU_LOG("gx2q: render thread on core %d, %u KB ring\n", core, RING_SIZE / 1024);
}

void Stop() {
	if (!running)
		return;
	Sync();
	g_producerRange = nullptr;  // before running goes false: the inline check implies running
	running = false;
	stopping = true;
	Fence();
	OSSignalEvent(&workEvent);
	int result;
	OSJoinThread(&worker, &result);
	free(ring);
	ring = nullptr;
	free(workerStack);
	workerStack = nullptr;
}

const ProducerRange *volatile g_producerRange;

namespace {
// one fixed range per producer thread (main thread, GE worker): switching producers is one pointer store, so no
// thread can ever see half of an old range and half of a new one
struct RangeSlot { OSThread *t; ProducerRange r; };
RangeSlot g_ranges[4];
uint32_t g_recChecked, g_recMismatch;
bool g_fastOk;  // verified

const ProducerRange *RangeOf(OSThread *t) {
	for (auto &s : g_ranges) {
		if (s.t == t)
			return &s.r;
		if (!s.t) {
			const uintptr_t a = (uintptr_t)t->stackStart, b = (uintptr_t)t->stackEnd;
			s.r = { std::min(a, b), std::max(a, b) };
			s.t = t;
			return &s.r;
		}
	}
	return nullptr;
}

void UpdateFastRange() {
	const ProducerRange *r = (running && g_fastOk && producer) ? RangeOf(producer) : nullptr;
	// release: the range is written just before; readers load lo/hi through the pointer (ordered after it on PowerPC)
	__atomic_store_n(&g_producerRange, r, __ATOMIC_RELEASE);
}
}  // namespace

void SetProducer(OSThread *t) {
	if (unpublished)
		PublishNow();  // the old producer is idle (threaded GE handover)
	producer = t;
	UpdateFastRange();
}

void ForgetThread(OSThread *t) {
	// The GE worker's OSThread and stack are freed at every stopgame and allocated again at the next boot: a later
	// worker can get the same OSThread address with its stack elsewhere, and a slot cached by address would then give
	// the old stack range (the worker's GX2 calls bypass the ring, or another thread's stack in the old range
	// records). Drop the slot before the thread is freed; the fast path is off until the next SetProducer.
	if (unpublished && producer == t)
		PublishNow();
	if (producer == t)
		producer = nullptr;
	__atomic_store_n(&g_producerRange, (const ProducerRange *)nullptr, __ATOMIC_RELEASE);
	for (auto &s : g_ranges) {
		if (s.t == t)
			s.t = nullptr;
	}
	UpdateFastRange();
}

bool RecordingSlow() {
	const bool rec = running && OSGetCurrentThread() == producer;
	if (running && !g_fastOk && producer) {
		// verification phase: the stack range must give the same answer for every call
		if (const ProducerRange *r = RangeOf(producer)) {
			uintptr_t sp;
			asm volatile("mr %0, 1" : "=r"(sp));
			if ((sp >= r->lo && sp < r->hi) != rec)
				g_recMismatch++;
			if (++g_recChecked >= 200000 && !g_recMismatch) {
				g_fastOk = true;
				UpdateFastRange();
			}
		}
	}
	return rec;
}

// room for `total` contiguous bytes at the cursor (wrapping and waiting for the worker as needed); returns the cursor
static inline __attribute__((always_inline)) uint32_t SpaceFor(uint32_t total) {
	uint32_t w = cursor;
	for (;;) {
		const uint32_t r = LoadAcquire(&readPos);
		if (w >= r) {
			if (RING_SIZE - w >= total + 8)
				break;
			if (r > total) {  // wrap: the worker jumps to 0 at the marker
				*(uint32_t *)(ring + w) = WRAP;
				w = cursor = pending = 0;
				claimEnd = 0;
				StoreRelease(&writePos, 0);  // publishes everything up to the marker
				unpublished = 0;
				Fence();
				if (LoadAcquire(&workerSleeping))
					OSSignalEvent(&workEvent);
				continue;
			}
		} else if (r - w > total) {
			break;
		}
		WaitProgress(r);
	}
	return w;
}

void *Reserve(size_t bytes, void (*run)(void *)) {
	const uint32_t total = (uint32_t)((8 + bytes + 7) & ~(size_t)7);
	// Claim each new ring line with dcbz instead of letting the first store fetch it from memory: a fresh line costs ~185 ns,
	// a claimed one ~31 ns on the console (GoW +2.3 points). 32 bytes of margin, so the last claimed line (it may reach
	// past the record) is free space too; the line holding w is shared with the previous record and was claimed already
	// or is written plainly.
	const uint32_t w = SpaceFor(total + 32);
	uint32_t L = (w + 31) & ~31u;
	if (L < claimEnd)
		L = claimEnd;
	for (; L < w + total; L += 32)
		__asm__ volatile("dcbz 0,%0" : : "r"(ring + L) : "memory");
	if (L > claimEnd)
		claimEnd = L;
	*(uint32_t *)(ring + w) = total;
	*(void (**)(void *))(ring + w + 4) = run;
	pending = cursor = w + total;
	return ring + w + 8;
}

// force: the caller waits for the render thread (or hands over): wake it at once. Routine publishes (batches, draw
// ends) signal at most every kSignalUs; the render thread's timeout covers the rest (God of War: ~570 OSSignalEvent
// system calls a frame fewer on the GE worker, ~0.8 ms).
void PublishNow(bool force) {
	StoreRelease(&writePos, pending);
	Fence();
	unpublished = 0;
	if (LoadAcquire(&workerSleeping)) {
		const OSTime now = force ? 0 : OSGetSystemTime();
		if (!force && now - lastSignal < (OSTime)OSMicrosecondsToTicks(kSignalUs))
			return;
		lastSignal = now;
		OSSignalEvent(&workEvent);
	}
}

// publishes every kPublishEvery records (a publish is a store, a fence and maybe a wakeup) and at
// Kick() (end of each draw flush, syncs, waits, frame ends).
void Publish() {
	if (++unpublished >= kPublishEvery)
		PublishNow(false);
}

void Kick() {
	if (unpublished && Recording())
		PublishNow(false);
}

void Sync() {
	if (!Recording())
		return;
	PublishNow();
	const uint32_t target = writePos;
	for (;;) {
		const uint32_t r = LoadAcquire(&readPos);
		if (r == target)
			return;
		WaitProgress(r);
	}
}

namespace {
uint32_t framesRecorded;
volatile uint32_t frameDone;
}  // namespace

uint32_t FrameHalf() { return framesRecorded & 1; }
uint32_t NextFrame() {
	if (Recording())
		PublishNow();
	return ++framesRecorded;
}
void MarkFrameDone(uint32_t f) { StoreRelease(&frameDone, f); }

void WaitFrameDone(uint32_t f) {
	if (!Recording())
		return;
	for (;;) {
		const uint32_t r = LoadAcquire(&readPos);
		if ((int32_t)(LoadAcquire(&frameDone) - f) >= 0)
			return;
		WaitProgress(r);
	}
}

}  // namespace gx2q

