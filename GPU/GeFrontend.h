#pragma once
// GE frontend: list processing on a GE worker thread (GeFrontend.cpp). GPUCommon's entry points drain the worker
// first (one line each); ProcessDLQueue hands its run to the worker (TakeRun) or runs it inline; CPU-side waits on
// work the worker still runs block the PSP thread without draining (SyncWaitOnWorker).
#include "Core/HLE/HLE.h"
#include "GPU/GPU.h"
#include "GPU/GPUCommon.h"
#include "GPU/GeMemHooks.h"
#include "GPU/GeWorkerPlatform.h"

#include <atomic>
#include <functional>

// The worker publishes the GE cycles of its current run; the emulator thread never runs its CPU past (submit ticks +
// published cycles), so every GE event is handed over before its tick. In GPUCommon members (cyclesExecuted).
extern std::atomic<int> g_geProgress;
extern bool g_gePublish;  // written and read by the worker only
#define GE_PUBLISH_PROGRESS() do { \
	if (g_gePublish) \
		g_geProgress.store(std::min(cyclesExecuted, GeMem_ProgressCap()), std::memory_order_release); \
} while (0)

namespace GeFront {

// threaded mode (GeFrontend.cpp; on by default on the Wii U)
bool Threaded();
const GeWorkerPlatform::Config &Config();  // the platform's settings (read at Start)
bool OnWorker();
// The platform's settings for this game: workerAlways (compat GEWorkerAlways) turns off automatic mode, so every run
// goes to the worker
GeWorkerPlatform::Config ResolveConfig(GeWorkerPlatform::Config c, bool workerAlways);
void Start();      // at GPU init (game boot), on the emulator thread
void Stop();       // before the GPU shuts down
void SubmitRun();  // the worker runs ProcessDLQueue
// drains; true if the next run goes to the worker, false if it runs inline (light GE load)
bool TakeAsync();
void NoteCycles(int cycles);  // GE cycles of a run (automatic mode)
void Drain();      // emulator thread: wait for the worker, take back GX2 recording, apply deferred CoreTiming work
void Poll();       // emulator thread, every CoreTiming slice: apply deferred CoreTiming work without waiting
void DeadlineReached();  // CoreTiming event, emulator thread
inline void DrainIfForeign() {
	if (Threaded() && !OnWorker())
		Drain();
}
u64 Ticks();                          // CoreTiming::GetTicks(), or on the worker the ticks when its run was submitted
void Defer(std::function<void()> fn);  // worker: run this on the emulator thread at the next drain
// emulator thread: if the worker has a run in flight, queue fn to run on the worker right after it (GPU-side work the
// inline run would have seen after the run: e.g. texture invalidations of memory the CPU wrote) and return true;
// false: do it yourself (after draining).
bool AfterRun(std::function<void()> fn);
// split decode: the emulator thread, while it waits for the worker in Drain (on the console: core 1, where
// the vertex JIT runs), runs one job the worker hands it. Worker only: false if the CPU isn't waiting or a job is out.
bool AssistStart(void (*fn)(void *), void *arg);
void AssistWait();  // worker: until the job AssistStart handed out is done

// --- hooks in GPUCommon (one line each) ---
// ProcessDLQueue, first thing: in threaded mode on the emulator thread, the run goes to the worker (true: done here)
// or stays on this thread (false, light GE load).
bool TakeRun();
// ProcessDLQueue, at every exit: the run's GE cycles (automatic mode).
void RunDone(int cycles);
// ListSync / DrawSync that wait (mode 0) on work the worker still runs: the PSP thread blocks without draining (true).
bool SyncWaitOnWorker(GPUSyncType type, int listid, int mode);

}  // namespace GeFront
