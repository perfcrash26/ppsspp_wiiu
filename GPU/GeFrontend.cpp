// GE frontend, threaded mode: list processing (ProcessDLQueue) runs on a GE worker thread (core 0 on the Wii U) while
// the emulator thread runs ahead, never past the GE's published progress (lookahead); it drains the worker at every
// need point and before any other GPU call, and applies the CoreTiming work the worker deferred (GE interrupts and
// syncs: CoreTiming is not thread-safe). The worker thread and the settings are the platform's (GPU/GeWorkerPlatform.h):
// on by default on the Wii U; elsewhere off unless switched on for tests (GPU/GeWorkerStd.cpp).
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "Core/CoreTiming.h"
#include "Core/System.h"
#include "Core/MIPS/MIPS.h"
#include "GPU/GeFrontend.h"
#include "Core/HLE/sceGe.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelThread.h"

#include "GPU/GeMemHooks.h"
#include "GPU/GeWorkerPlatform.h"

std::atomic<int> g_geProgress;  // GeFrontend.h
bool g_gePublish;

namespace GeFront {

namespace {
bool g_threaded;
bool g_outstanding;      // emulator thread only: a run was submitted or work deferred since the last drain
std::mutex g_mutex;
std::condition_variable g_wake, g_idle;
bool g_pending, g_busy, g_quit;
u64 g_ticksSnapshot, g_runTicks;  // CPU ticks at the last submit / at the start of the worker's current run
u32 g_pcSnapshot, g_runPc;  // the CPU pc at the last submit / for the worker's current run (memory tags)
std::vector<std::function<void()>> g_deferred;  // CPU-side work queued by the worker
std::vector<std::function<void()>> g_workerTail;  // GPU-side work the CPU handed to the worker, run after its current run
std::atomic<bool> g_hasDeferred;  // cheap check for Poll()
// AssistStart: under g_mutex. g_cpuWaiting: the emulator thread waits in Drain and takes jobs; g_assistFn: a job not yet
// taken; g_assistOut: a job handed out and not finished.
bool g_cpuWaiting, g_assistOut;
void (*g_assistFn)(void *);
void *g_assistArg;
std::condition_variable g_assistDone;
uint32_t g_runs;  // emulator thread: runs submitted
u64 g_cpuRunStart;          // emulator thread: ticks of the outstanding run's submit
bool g_deadlineArmed;       // emulator thread: a GeDeadlineEvent is scheduled
std::atomic<uint32_t> g_runsDone;  // worker: runs finished (waits compare with g_runs)
uint64_t g_submitMask;      // emulator thread: lists unfinished when the outstanding run was submitted
// automatic mode: the worker only pays when the GE has more work than the CPU (GoW ~1.5 GE cycles per CPU tick,
// GTA ~0.2: threaded GTA lost ~6%). Runs stay inline until a window of ~30 frames shows ratio > 0.8, and go
// back inline below 0.5. Emulator thread; g_autoCycles under g_mutex.
uint64_t g_autoCycles, g_autoStart;
bool g_autoAsync;
int g_workerRunCycles;  // worker: GE cycles of its last run (RunDone)

void NoteCyclesLocked(int c) {
	g_autoCycles += (uint64_t)std::max(c, 0);
}

GeWorkerPlatform::Config g_config;

void WorkerLoop() {
	std::unique_lock<std::mutex> lock(g_mutex);
	while (!g_quit) {
		g_wake.wait(lock, [] { return g_pending || g_quit; });
		if (g_quit)
			break;
		g_pending = false;
		g_busy = true;
		g_runTicks = g_ticksSnapshot;
		g_runPc = g_pcSnapshot;
		g_gePublish = true;
		lock.unlock();
		gpu->ProcessDLQueue();
		GeWorkerPlatform::AfterRun();
		g_gePublish = false;
		lock.lock();
		while (!g_workerTail.empty()) {
			std::vector<std::function<void()>> tail;
			tail.swap(g_workerTail);
			lock.unlock();
			for (auto &fn : tail)
				fn();
			lock.lock();
		}
		NoteCyclesLocked(g_workerRunCycles);
		g_busy = false;
		g_runsDone.fetch_add(1, std::memory_order_release);
		if (!g_pending)
			g_idle.notify_all();
	}
}

}  // namespace

void NoteCycles(int c) {
	std::lock_guard<std::mutex> lock(g_mutex);
	NoteCyclesLocked(c);
}

bool Threaded() { return g_threaded; }

const GeWorkerPlatform::Config &Config() { return g_config; }

bool OnWorker() {
	if (!g_threaded)
		return false;
	return GeWorkerPlatform::OnWorker();
}

GeWorkerPlatform::Config ResolveConfig(GeWorkerPlatform::Config c, bool workerAlways) {
	if (workerAlways)
		c.autoMode = false;
	return c;
}

void Start() {
	if (g_threaded)
		return;
	g_autoCycles = g_autoStart = 0;
	g_autoAsync = false;
	g_config = ResolveConfig(GeWorkerPlatform::GetConfig(), PSP_CoreParameter().compat.flags().GEWorkerAlways);
	if (!g_config.threaded)
		return;
	if (!g_config.autoMode)
		printf("gethread: worker always (no automatic mode)\n");
	g_quit = g_pending = g_busy = false;
	g_threaded = true;
	if (!GeWorkerPlatform::StartWorker(WorkerLoop))
		g_threaded = false;
}

void Stop() {
	if (!g_threaded)
		return;
	Drain();
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_quit = true;
	}
	g_wake.notify_all();
	GeWorkerPlatform::JoinWorker();
	g_threaded = false;
}

void SubmitRun() {
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_ticksSnapshot = CoreTiming::GetTicks();
		g_pcSnapshot = currentMIPS->pc;
		g_geProgress.store(0, std::memory_order_relaxed);
		g_submitMask = static_cast<GPUCommon *>(gpu)->UnfinishedListMask();
		g_pending = true;
		g_runs++;
		g_outstanding = true;
		GeWorkerPlatform::RecordFromWorker();  // until the next drain
	}
	g_wake.notify_one();
	g_cpuRunStart = g_ticksSnapshot;
	if (!g_deadlineArmed) {
		CoreTiming::ScheduleEvent(0, __GeDeadlineEvent(), 0);
		g_deadlineArmed = true;
	}
}

void Drain() {
	if (!g_threaded || OnWorker())
		return;
	g_outstanding = false;
	if (g_deadlineArmed) {
		CoreTiming::UnscheduleEvent(__GeDeadlineEvent(), 0);
		g_deadlineArmed = false;
	}
	std::vector<std::function<void()>> deferred;
	{
		std::unique_lock<std::mutex> lock(g_mutex);
		if (g_pending || g_busy) {
			g_cpuWaiting = GeWorkerPlatform::EmulatorMayAssist();
			for (;;) {
				g_idle.wait(lock, [] { return (!g_pending && !g_busy) || g_assistFn; });
				if (!g_assistFn)
					break;
				void (*fn)(void *) = g_assistFn;
				void *arg = g_assistArg;
				g_assistFn = nullptr;
				lock.unlock();
				fn(arg);
				lock.lock();
				g_assistOut = false;
				g_assistDone.notify_all();
			}
			g_cpuWaiting = false;
		}
		GeWorkerPlatform::RecordFromEmulator();
		deferred.swap(g_deferred);
		g_hasDeferred = false;
	}
	for (auto &fn : deferred)
		fn();
}

bool AssistStart(void (*fn)(void *), void *arg) {
	if (!OnWorker())
		return false;
	std::lock_guard<std::mutex> lock(g_mutex);
	if (!g_cpuWaiting || g_assistOut)
		return false;
	g_assistFn = fn;
	g_assistArg = arg;
	g_assistOut = true;
	g_idle.notify_all();
	return true;
}

void AssistWait() {
	std::unique_lock<std::mutex> lock(g_mutex);
	if (!g_assistOut)
		return;
	g_assistDone.wait(lock, [] { return !g_assistOut; });
}

bool TakeRun() {
	if (!g_threaded || OnWorker())
		return false;
	if (!TakeAsync())
		return false;  // light GE load: the run stays on this thread
	SubmitRun();
	return true;
}

void RunDone(int cycles) {
	if (OnWorker())
		g_workerRunCycles = cycles;  // noted by WorkerLoop, under its lock
	else
		NoteCycles(cycles);
}

bool TakeAsync() {
	Drain();
	if (g_config.autoMode) {
		const u64 now = CoreTiming::GetTicks();
		const u64 kWindow = 30ULL * 3700000ULL;  // ~30 frames of CPU ticks
		if (g_autoStart == 0 || now < g_autoStart) {
			g_autoStart = now;
		} else if (now - g_autoStart >= kWindow) {
			uint64_t c;
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				c = g_autoCycles;
				g_autoCycles = 0;
			}
			const double ratio = (double)c / (double)(now - g_autoStart);
			if (ratio > 0.8)
				g_autoAsync = true;
			else if (ratio < 0.5)
				g_autoAsync = false;
			g_autoStart = now;
		}
		if (!g_autoAsync)
			return false;
	}
	return true;
}

void Poll() {
	if (!g_threaded || !g_hasDeferred.load(std::memory_order_relaxed) || OnWorker())
		return;
	std::vector<std::function<void()>> deferred;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		deferred.swap(g_deferred);
		g_hasDeferred = false;
	}
	for (auto &fn : deferred)
		fn();
}

// the CPU reached (submit ticks + the worker's published GE cycles). Every GE event the worker raised so far
// was deferred before that progress was published, at a tick >= it, so applying the deferred work here schedules each
// event at its exact tick, as the inline run would have. Then run on to the new bound, or wait for the worker.
void DeadlineReached() {
	g_deadlineArmed = false;
	if (!g_threaded)
		return;
	for (;;) {
		const uint32_t submitted = g_runs;  // emulator thread only
		if (g_runsDone.load(std::memory_order_acquire) == submitted) {
			Drain();  // the run is over: everything it deferred, then back to inline state
			break;
		}
		const int progress = g_geProgress.load(std::memory_order_acquire);
		Poll();
		const s64 ahead = (s64)(g_cpuRunStart + (u64)progress) - (s64)CoreTiming::GetTicks();
		if (ahead > 0) {
			CoreTiming::ScheduleEvent(ahead, __GeDeadlineEvent(), 0);
			g_deadlineArmed = true;
			break;
		}
		GeWorkerPlatform::Yield();
	}
}

// the CPU never passes (submit ticks + published GE cycles), so a list the outstanding run has not finished
// completes at or after the CPU's current tick: the inline path (dl.waitUntilTicks / drawCompleteTicks > now) would block
// the thread too. Block it without waiting for the worker; the completion the worker defers (__GeTriggerSync) reaches
// the emulator thread at the next poll, deadline or drain and wakes the thread at its exact tick.
bool SyncWaitOnWorker(GPUSyncType type, int listid, int mode) {
	if (!g_threaded || OnWorker())
		return false;
	if (mode != 0)
		return false;  // mode 1 returns the list state: needs the exact answer
	if (!g_outstanding)
		return false;
	if (g_runsDone.load(std::memory_order_acquire) == g_runs)
		return false;  // the run is over: drain and take the exact answer
	if (type == GPU_SYNC_LIST && (listid < 0 || listid >= 64 || !(g_submitMask & (1ULL << listid))))
		return false;
	if (!__KernelIsDispatchEnabled() || __IsInInterrupt())
		return false;  // error results: the normal path
	__GeWaitCurrentThread(type, listid, type == GPU_SYNC_LIST ? "GeListSync" : "GeDrawSync");
	return true;
}

u64 Ticks() { return OnWorker() ? g_runTicks : CoreTiming::GetTicks(); }

bool AfterRun(std::function<void()> fn) {
	if (!g_threaded || OnWorker())
		return false;
	std::lock_guard<std::mutex> lock(g_mutex);
	if (!g_pending && !g_busy)
		return false;
	g_workerTail.push_back(std::move(fn));
	return true;
}

void Defer(std::function<void()> fn) {
	// vertex reuse: a deferred event (list/draw done, signal) lets the CPU run on: earlier vertex copies can't be reused
	GeMem_SyncPoint();
	std::lock_guard<std::mutex> lock(g_mutex);
	g_deferred.push_back(std::move(fn));
	g_hasDeferred = true;
}

}  // namespace GeFront

bool GeFront_OnWorkerThread() { return GeFront::OnWorker(); }
void GeFront_Poll() { GeFront::Poll(); }
u64 GeFront_Ticks() { return GeFront::Ticks(); }
u32 GeFront_CpuPc() { return GeFront::OnWorker() ? GeFront::g_runPc : currentMIPS->pc; }
void GeFront_Drain() { GeFront::Drain(); }
void GeFront_Stop() { GeFront::Stop(); }

