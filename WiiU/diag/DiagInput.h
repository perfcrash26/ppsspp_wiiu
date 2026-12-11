#pragma once
// Scripted PSP input for the diag runner (DiagInput.cpp).
#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

#include <coreinit/thread.h>
#include <coreinit/time.h>

#include "Common/CommonTypes.h"

namespace diag {

inline double Now() { return OSTicksToMicroseconds(OSGetTime()) / 1e6; }
inline void Sleep(double s) { OSSleepTicks(OSMicrosecondsToTicks((uint64_t)(s * 1e6))); }

// A background thread on core 0 (idle there; on the emulator core it starves when the game runs slow).
struct InputThread {
	OSThread thread;
	uint8_t *stack = nullptr;
	std::function<void()> body;
	std::atomic<bool> on{false};
	bool running = false;
};
void InputThreadStart(InputThread &t, const char *name, std::function<void()> body);
void InputThreadStop(InputThread &t);

u32 ButtonBit(const char *name);
u32 ButtonList(const char *list, std::vector<u32> *each = nullptr);  // "a,b+c": taps a, then b and c together
void WaitVblanks(int n);  // n emulated vblanks (60 per emulated second), so scripts don't depend on host speed
void PressV(const char *name, int holdVblanks);
void Press(const char *name, double hold);

void SpamStart(u32 hold, std::vector<u32> taps, int period);
void SpamStop();

struct InputSeg { u32 buttons; float x, y; int vblanks; };
bool ParseSeg(const char *text, InputSeg *s);  // buttons:x:y:vblanks
void RouteStart(std::vector<InputSeg> segs, bool loop);
void RouteArm(std::vector<InputSeg> segs, bool loop);  // starts at the next state load
void RouteFireArmed();  // emulator thread, in the state load callback
void RouteOnVblank();   // emulator thread, every emulated vblank
void RouteWait();
void RouteStop();

void SpiralStart(int firstTurn, int growPct);
void SpiralStop();

void DiagInputStopAll();  // the watchdog: every input thread and the route off

}  // namespace diag
