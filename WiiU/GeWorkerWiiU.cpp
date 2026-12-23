// The threaded GE's worker on the Wii U (GPU/GeWorkerPlatform.h): always on, in automatic mode; an OS thread on core 0
// (core 1 runs the JIT; 0 measured faster than 2). While it runs a list it records the GX2 calls (WiiU/GX2Queue.h).
#include <cstdlib>
#include <malloc.h>

#include <coreinit/core.h>
#include <coreinit/thread.h>

#include "GPU/GeWorkerPlatform.h"
#define GX2Q_NO_MACROS
#include "WiiU/GX2Queue.h"
#include "WiiU/WiiULog.h"

namespace GeWorkerPlatform {

namespace {
const int kWorkerCore = 0;
const size_t kStackSize = 256 * 1024;
OSThread *g_workerThread;
uint8_t *g_workerStack;
OSThread *g_cpuThread;
void (*g_loop)();

int WorkerEntry(int, const char **) {
	g_loop();
	return 0;
}
}  // namespace

Config GetConfig() {
	Config c;
	const char *off = getenv("PPSSPP_GETHREAD");  // (diag "set gethread 0": the GE inline, for A/B checks)
	c.threaded = !(off && atoi(off) == 0);
	c.autoMode = true;
	// half of a big flush goes to the emulator thread while it waits: on core 1 it decodes with the JIT (~2x the
	// worker's native decoder; God of War with GPU fetch on the worker: +1.6 points)
	c.splitPct = 50;
	c.splitNeedsNative = true;
	return c;
}

bool StartWorker(void (*loop)()) {
	g_loop = loop;
	g_cpuThread = OSGetCurrentThread();
	g_workerThread = (OSThread *)memalign(16, sizeof(OSThread));
	g_workerStack = (uint8_t *)memalign(16, kStackSize);
	if (!g_workerThread || !g_workerStack ||
	    !OSCreateThread(g_workerThread, (OSThreadEntryPointFn)WorkerEntry, 0, nullptr, g_workerStack + kStackSize, kStackSize,
	                    16, (OSThreadAttributes)(1 << kWorkerCore))) {
		WIIU_LOG("gethread: no worker thread, staying inline\n");
		free(g_workerThread);
		free(g_workerStack);
		g_workerThread = nullptr;
		g_workerStack = nullptr;
		return false;
	}
	OSSetThreadName(g_workerThread, "ge worker");
	OSResumeThread(g_workerThread);
	WIIU_LOG("gethread: GE worker on core %d\n", kWorkerCore);
	return true;
}

void JoinWorker() {
	int result = 0;
	OSJoinThread(g_workerThread, &result);
	gx2q::ForgetThread(g_workerThread);  // its cached stack range must not outlive it (the next worker may reuse the address)
	free(g_workerThread);
	free(g_workerStack);
	g_workerThread = nullptr;
	g_workerStack = nullptr;
}

bool OnWorker() { return g_workerThread && OSGetCurrentThread() == g_workerThread; }
void RecordFromWorker() { gx2q::SetProducer(g_workerThread); }
void RecordFromEmulator() { gx2q::SetProducer(g_cpuThread); }
bool EmulatorMayAssist() { return OSGetCoreId() == 1; }  // the vertex JIT runs only there
void Yield() { OSYieldThread(); }
void AfterRun() {}

}  // namespace GeWorkerPlatform
