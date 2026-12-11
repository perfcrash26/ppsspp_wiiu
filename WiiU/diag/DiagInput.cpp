// Scripted PSP input for the diag runner: button presses, background input threads (spam, spiral), and routes that
// replay from the emulated vblank. See DiagInput.h.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <malloc.h>
#include <mutex>
#include <string>
#include <vector>

#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>

#include "Core/System.h"
#include "Core/HW/Display.h"
#include "Core/HLE/sceCtrl.h"
#include "WiiU/diag/DiagInput.h"

namespace diag {
static const struct { const char *name; u32 bit; } kButtons[] = {
	{ "cross", CTRL_CROSS }, { "circle", CTRL_CIRCLE }, { "square", CTRL_SQUARE }, { "triangle", CTRL_TRIANGLE },
	{ "start", CTRL_START }, { "select", CTRL_SELECT }, { "up", CTRL_UP }, { "down", CTRL_DOWN },
	{ "left", CTRL_LEFT }, { "right", CTRL_RIGHT }, { "l", CTRL_LTRIGGER }, { "r", CTRL_RTRIGGER },
};

u32 ButtonBit(const char *name) {
	for (const auto &b : kButtons)
		if (!strcmp(b.name, name))
			return b.bit;
	printf("diag: unknown button %s\n", name);
	return 0;
}

// waits for n emulated vblanks (60 per emulated second), so scripts don't depend on host speed
void WaitVblanks(int n) {
	int start = __DisplayGetVCount();
	double t0 = Now();
	while (PSP_IsInited() && __DisplayGetVCount() - start < n && Now() - t0 < 600)
		Sleep(0.01);
}

void PressV(const char *name, int holdVblanks) {
	if (u32 bit = ButtonBit(name)) {
		__CtrlUpdateButtons(bit, 0);
		WaitVblanks(holdVblanks);
		__CtrlUpdateButtons(0, bit);
	}
}

void Press(const char *name, double hold) {
	if (u32 bit = ButtonBit(name)) {
		__CtrlUpdateButtons(bit, 0);
		Sleep(hold);
		__CtrlUpdateButtons(0, bit);
	}
}

u32 ButtonList(const char *list, std::vector<u32> *each) {
	u32 bits = 0;
	std::string l = list;
	for (size_t i = 0; i < l.size();) {
		size_t j = l.find(',', i);
		if (j == std::string::npos)
			j = l.size();
		std::string name = l.substr(i, j - i);
		if (!name.empty() && name != "-") {
			u32 b = 0;  // a+b = pressed together
			for (size_t k = 0; k < name.size();) {
				size_t e = name.find('+', k);
				if (e == std::string::npos)
					e = name.size();
				b |= ButtonBit(name.substr(k, e - k).c_str());
				k = e + 1;
			}
			bits |= b;
			if (b && each)
				each->push_back(b);
		}
		i = j + 1;
	}
	return bits;
}

// Background input threads: created on core 0 (idle), as the copy bench does. On the emulator core they starved
// whenever the game ran below full speed (GTA: "spiral off" never returned); OSSetThreadAffinity from the
// running thread itself didn't move it.

static int InputThreadEntry(int, const char **argv) {
	InputThread *t = (InputThread *)argv;
	printf("diag: %s thread on core %d\n", OSGetThreadName(OSGetCurrentThread()), (int)OSGetCoreId());
	t->body();
	return 0;
}

void InputThreadStop(InputThread &t) {
	if (!t.running)
		return;
	t.on = false;
	int result;
	OSJoinThread(&t.thread, &result);
	free(t.stack);
	t.stack = nullptr;
	t.running = false;
}

void InputThreadStart(InputThread &t, const char *name, std::function<void()> body) {
	InputThreadStop(t);
	const size_t stackSize = 64 * 1024;
	t.stack = (uint8_t *)memalign(16, stackSize);
	t.body = std::move(body);
	t.on = true;
	if (!t.stack || !OSCreateThread(&t.thread, (OSThreadEntryPointFn)InputThreadEntry, 0, (char *)&t, t.stack + stackSize,
	                                stackSize, 16, OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
		printf("diag: %s: no thread\n", name);
		free(t.stack);
		t.stack = nullptr;
		return;
	}
	OSSetThreadName(&t.thread, name);
	t.running = true;
	OSResumeThread(&t.thread);
}

static InputThread g_spam, g_spiral;

void SpamStop() { InputThreadStop(g_spam); }

void SpamStart(u32 hold, std::vector<u32> taps, int period) {
	InputThreadStart(g_spam, "diag spam", [=] {
		u32 all = hold;
		for (u32 t : taps)
			all |= t;
		size_t next = 0;
		while (g_spam.on) {
			if (!PSP_IsInited()) {
				Sleep(0.05);
				continue;
			}
			u32 tap = taps.empty() ? 0 : taps[next++ % taps.size()];
			__CtrlUpdateButtons(hold | tap, 0);
			WaitVblanks(period);
			__CtrlUpdateButtons(0, tap);
			WaitVblanks(period);
		}
		__CtrlUpdateButtons(0, all);
	});
}

// hold / route segments: buttons and the left stick for a number of emulated frames

bool ParseSeg(const char *text, InputSeg *s) {
	char b[64] = {};
	float x = 0, y = 0;
	int v = 0;
	if (sscanf(text, "%63[^:]:%f:%f:%d", b, &x, &y, &v) != 4 || v <= 0)
		return false;
	s->buttons = ButtonList(b);
	s->x = std::max(-1.0f, std::min(1.0f, x));
	s->y = std::max(-1.0f, std::min(1.0f, y));
	s->vblanks = v;
	return true;
}


// Routes run from the emulated vblank (RouteOnVblank, emulator thread): each segment starts on an exact emulated
// frame, so a route repeats run to run (a polling thread landed inputs a frame or two apart and the rides diverged).
static std::mutex g_routeMutex;
static std::vector<InputSeg> g_routeSegs;
static bool g_routeLoop;
static size_t g_routeIndex, g_routeDone;
static int g_routeLeft;   // frames left in the current segment
static u32 g_routeHeld;
static std::atomic<bool> g_routeActive{false};

void RouteOnVblank() {
	std::lock_guard<std::mutex> lock(g_routeMutex);
	if (!g_routeActive.load())
		return;
	if (g_routeLeft <= 0) {
		if (g_routeIndex >= g_routeSegs.size()) {
			if (!g_routeLoop || g_routeSegs.empty()) {
				__CtrlUpdateButtons(0, g_routeHeld);
				g_routeHeld = 0;
				__CtrlSetAnalogXY(0, 0, 0);
				g_routeActive = false;
				return;
			}
			g_routeIndex = 0;
		}
		const InputSeg &s = g_routeSegs[g_routeIndex++];
		g_routeDone++;
		__CtrlUpdateButtons(s.buttons, g_routeHeld & ~s.buttons);
		g_routeHeld = s.buttons;
		__CtrlSetAnalogXY(0, s.x, s.y);
		g_routeLeft = s.vblanks;
	}
	g_routeLeft--;
}

void RouteStop() {
	std::lock_guard<std::mutex> lock(g_routeMutex);
	if (g_routeActive.load()) {
		__CtrlUpdateButtons(0, g_routeHeld);
		__CtrlSetAnalogXY(0, 0, 0);
	}
	g_routeHeld = 0;
	g_routeActive = false;
}

void RouteStart(std::vector<InputSeg> segs, bool loop) {
	RouteStop();
	std::lock_guard<std::mutex> lock(g_routeMutex);
	g_routeSegs = std::move(segs);
	g_routeLoop = loop;
	g_routeIndex = g_routeDone = 0;
	g_routeLeft = 0;
	g_routeHeld = 0;
	g_routeActive = true;
}

// route arm: the segments start on the first vblank after the next state load (from the load callback, emulator
// thread), so a route from a save state is frame-exact from its first frame.
static std::atomic<bool> g_routeArmed{false};

void RouteArm(std::vector<InputSeg> segs, bool loop) {
	RouteStop();
	std::lock_guard<std::mutex> lock(g_routeMutex);
	g_routeSegs = std::move(segs);
	g_routeLoop = loop;
	g_routeIndex = g_routeDone = 0;
	g_routeLeft = 0;
	g_routeHeld = 0;
	g_routeArmed = true;
}

void RouteFireArmed() {  // emulator thread, in the state load callback
	if (!g_routeArmed.exchange(false))
		return;
	g_routeActive = true;
}

void RouteWait() {
	while (g_routeActive.load() && PSP_IsInited())
		Sleep(0.005);
}

void SpiralStop() { InputThreadStop(g_spiral); }

void SpiralStart(int firstTurn, int growPct) {
	InputThreadStart(g_spiral, "diag spiral", [=] {
		double angle = 0, turn = std::max(8, firstTurn);
		while (g_spiral.on) {
			if (!PSP_IsInited()) {
				Sleep(0.05);
				continue;
			}
			__CtrlSetAnalogXY(0, (float)cos(angle), (float)sin(angle));
			WaitVblanks(1);
			angle += 2 * M_PI / turn;
			if (angle >= 2 * M_PI) {
				angle -= 2 * M_PI;
				turn *= 1.0 + growPct / 100.0;
			}
		}
		__CtrlSetAnalogXY(0, 0, 0);
	});
}


void DiagInputStopAll() {
	g_spam.on = false;
	g_spiral.on = false;
	RouteStop();
}

}  // namespace diag
