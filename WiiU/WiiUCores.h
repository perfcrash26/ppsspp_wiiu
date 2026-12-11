#pragma once
// Cores (WiiU/MemoryUtilWiiU.cpp): the JIT code area and where threads run. The emulated CPU and GX2 run on core 1
// (the main core, with the 2 MB L2, and the codegen core: the only one that may write the code area or switch it
// between writable and executable); helper threads go to cores 0 and 2.
#ifdef __cplusplus
extern "C" {
#endif

// Before jumping into JIT code: if the codegen area is still RW (a path that switched it and never switched back),
// log it (where = the caller) and make it executable. Cemu doesn't enforce the mode; the console faults and freezes.
extern volatile int g_wiiuCodegenExec;
void WiiU_CodegenFixExec(const char *where);
static inline void WiiU_CodegenCheckExec(const char *where) {
	if (g_wiiuCodegenExec == 0)
		WiiU_CodegenFixExec(where);
}
// Moves the calling thread to core 0, 1 or 2 and keeps it there.
void WiiU_MoveToCore(int core);
// SetCurrentThreadName (Common/Thread/ThreadUtil.cpp) on the Wii U: PPSSPP's helper threads by name, off core 1 -
// the thread pool's workers alternate between cores 0 and 2 ("PoolW N", "PoolW IO N"), the SAS mixer goes to core 2.
void WiiU_PlaceThread(const char *name);

#ifdef __cplusplus
}
#endif
