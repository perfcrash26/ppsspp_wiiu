#pragma once
// The platform side of the threaded GE (GPU/GeFrontend.cpp): its worker thread, where GPU calls are recorded from,
// and its settings. GPU/GeWorkerStd.cpp: std::thread, settings from environment variables (desktop test builds);
// WiiU/GeWorkerWiiU.cpp: an OS thread on core 0, the GX2 render queue's producer handoff.

namespace GeWorkerPlatform {

struct Config {
	bool threaded = false;    // a GE worker at all
	bool autoMode = false;    // runs go to the worker only while the GE has more work than the CPU
	// a big flush's decode split: splitPct % of it on the emulator thread while it waits for the worker (0: off), for flushes
	// of splitMin vertices and up; splitNeedsNative: the worker decodes its part with the native decoder (Wii U)
	int splitPct = 0;
	int splitMin = 256;
	bool splitNeedsNative = false;
};
Config GetConfig();

bool StartWorker(void (*loop)());  // false: no worker (the GE stays inline)
void JoinWorker();                 // after the loop returned
bool OnWorker();                   // the calling thread is the worker
// Where GPU calls are recorded from: the worker from a submit until the next drain, else the emulator thread.
void RecordFromWorker();
void RecordFromEmulator();
// The emulator thread may run decode jobs the worker hands it while it waits (Wii U: only on the JIT core).
bool EmulatorMayAssist();
void Yield();
// Worker, after each run (the desktop TSan test of the decode-job handoff, PPSSPP_ASSISTTEST=1).
void AfterRun();

}  // namespace GeWorkerPlatform
