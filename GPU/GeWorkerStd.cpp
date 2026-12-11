// The threaded GE's worker on std::thread (GPU/GeWorkerPlatform.h): desktop builds, where it is off unless switched
// on for tests (PPSSPP_GETHREAD=1, PPSSPP_GEAUTO=1, PPSSPP_ASSISTTEST=1; scratch TSan suites).
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "GPU/GeFrontend.h"
#include "GPU/GeWorkerPlatform.h"

namespace GeWorkerPlatform {

namespace {
std::thread g_worker;
std::thread::id g_workerId;

bool EnvOn(const char *name) {
	const char *v = getenv(name);
	return v && atoi(v) != 0;
}
}  // namespace

Config GetConfig() {
	Config c;
	c.threaded = EnvOn("PPSSPP_GETHREAD");
	c.autoMode = EnvOn("PPSSPP_GEAUTO");
	if (const char *v = getenv("PPSSPP_VDCPU"))
		c.splitPct = atoi(v);
	if (const char *v = getenv("PPSSPP_VDCPUMIN"))
		c.splitMin = atoi(v);
	return c;
}

bool StartWorker(void (*loop)()) {
	g_worker = std::thread(loop);
	g_workerId = g_worker.get_id();
	return true;
}

void JoinWorker() {
	g_worker.join();
	g_workerId = std::thread::id();
}

bool OnWorker() { return std::this_thread::get_id() == g_workerId; }
void RecordFromWorker() {}
void RecordFromEmulator() {}
bool EmulatorMayAssist() { return true; }
void Yield() { std::this_thread::yield(); }

// TSan test of the AssistStart handoff: the headless suite runs the software GPU, which never decodes through
// DrawEngineCommon. Hand the CPU thread a job writing a buffer the worker then reads.
void AfterRun() {
	static const bool assistTest = EnvOn("PPSSPP_ASSISTTEST");
	if (!assistTest)
		return;
	static int buf[256];
	for (int &v : buf)
		v = 1;
	if (!GeFront::AssistStart([](void *p) { for (int k = 0; k < 256; k++) ((int *)p)[k] += k; }, buf))
		return;
	GeFront::AssistWait();
	int sum = 0;
	for (int v : buf)
		sum += v;
	if (sum != 256 + 255 * 128)
		fprintf(stderr, "gethread: assist test WRONG sum %d\n", sum);
	static int ok;
	if (ok++ == 0)
		fprintf(stderr, "gethread: assist test ran\n");
}

}  // namespace GeWorkerPlatform
