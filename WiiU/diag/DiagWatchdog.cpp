// The diag runner's watchdog. Each step gets a time budget; a step over it logs itself and quits the app, so a stuck
// script can't keep the console busy (otherwise only a power-off ends the run). A DSI / ISI / program exception is
// recorded and reported from the watchdog thread. With "wdog 1", a heartbeat every 2 s and, when the vblank count stops
// for 4 s with a game running, the emulator thread's saved PC, LR and back chain.
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <coreinit/codegen.h>
#include <coreinit/context.h>
#include <coreinit/exception.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>

#include "Core/MIPS/MIPS.h"
#include "Core/System.h"
#include "Core/HW/Display.h"
#include "WiiU/WiiUHost.h"
#include "WiiU/diag/DiagInput.h"
#include "WiiU/diag/DiagLog.h"
#include "WiiU/diag/DiagWatchdog.h"

namespace diag {

static InputThread g_watchdog;
static OSThread *g_emuThread;
static std::atomic<bool> g_beats{false};
static std::atomic<uint64_t> g_stepDeadline{0};  // OSTime, 0 = none
static char g_stepLine[128];
static uint32_t g_stepBudget;

// Watchdog output bypasses stdio and the log mutex: a thread stuck while holding either must not silence it.
static void WdogPrintf(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	WiiU_LogRaw(buf);
}

// Crash report: the handler records the context and parks the thread; the watchdog reports it from another core.
static struct {
	volatile uint32_t type;
	uint32_t srr0, srr1, dar, dsisr, lr, ctr, core, gpr[32];
	char thread[32];
} g_crash;
static volatile bool g_crashShown;

static void CrashPark() {
	for (;;)
		OSSleepTicks(OSSecondsToTicks(60));
}

static BOOL CrashRecord(OSContext *c, uint32_t type) {
	if (!g_crash.type) {
		g_crash.srr0 = c->srr0;
		g_crash.srr1 = c->srr1;
		g_crash.dar = c->dar;
		g_crash.dsisr = c->dsisr;
		g_crash.lr = c->lr;
		g_crash.ctr = c->ctr;
		g_crash.core = c->upir;
		for (int i = 0; i < 32; i++)
			g_crash.gpr[i] = c->gpr[i];
		const char *name = OSGetThreadName(OSGetCurrentThread());
		snprintf(g_crash.thread, sizeof(g_crash.thread), "%s", name ? name : "?");
		g_crash.type = type;
	}
	c->srr0 = (uint32_t)(uintptr_t)&CrashPark;
	return TRUE;
}
static BOOL CrashDSI(OSContext *c) { return CrashRecord(c, OS_EXCEPTION_TYPE_DSI); }
static BOOL CrashISI(OSContext *c) { return CrashRecord(c, OS_EXCEPTION_TYPE_ISI); }
static BOOL CrashProgram(OSContext *c) { return CrashRecord(c, OS_EXCEPTION_TYPE_PROGRAM); }

static void CrashInstall() {
	OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, CrashDSI);
	OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, CrashISI);
	OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, CrashProgram);
}

static void CrashReport() {
	if (!g_crash.type || g_crashShown)
		return;
	g_crashShown = true;
	void *cg = nullptr;
	uint32_t cgSize = 0;
	OSGetCodegenVirtAddrRange(&cg, &cgSize);
	const uint32_t cg0 = (uint32_t)(uintptr_t)cg;
	auto where = [&](uint32_t a) { return a >= cg0 && a < cg0 + cgSize ? "JIT code" : a >= 0x02000000 && a < 0x10000000 ? "app code" : "?"; };
	const char *kind = g_crash.type == OS_EXCEPTION_TYPE_DSI ? "DSI" : g_crash.type == OS_EXCEPTION_TYPE_ISI ? "ISI" : "PROGRAM";
	WdogPrintf("diag: CRASH %s in thread '%s' on core %u, step '%s'", kind, g_crash.thread, (unsigned)g_crash.core, g_stepLine);
	WdogPrintf("diag: CRASH srr0 %08x (%s) lr %08x (%s) ctr %08x dar %08x dsisr %08x srr1 %08x", (unsigned)g_crash.srr0,
	           where(g_crash.srr0), (unsigned)g_crash.lr, where(g_crash.lr), (unsigned)g_crash.ctr, (unsigned)g_crash.dar,
	           (unsigned)g_crash.dsisr, (unsigned)g_crash.srr1);
	for (int i = 0; i < 32; i += 8)
		WdogPrintf("diag: CRASH r%-2d %08x %08x %08x %08x %08x %08x %08x %08x", i, (unsigned)g_crash.gpr[i],
		           (unsigned)g_crash.gpr[i + 1], (unsigned)g_crash.gpr[i + 2], (unsigned)g_crash.gpr[i + 3],
		           (unsigned)g_crash.gpr[i + 4], (unsigned)g_crash.gpr[i + 5], (unsigned)g_crash.gpr[i + 6],
		           (unsigned)g_crash.gpr[i + 7]);
	if (g_crash.srr0 >= cg0 && g_crash.srr0 + 8 < cg0 + cgSize) {
		const uint32_t *p = (const uint32_t *)(uintptr_t)(g_crash.srr0 & ~3u);
		WdogPrintf("diag: CRASH code at srr0: %08x %08x [%08x] %08x %08x", (unsigned)p[-2], (unsigned)p[-1], (unsigned)p[0],
		           (unsigned)p[1], (unsigned)p[2]);
	}
	WdogPrintf("diag: CRASH guest pc %08x", currentMIPS ? (unsigned)currentMIPS->pc : 0u);
}

static uint32_t ContextWord(uint32_t v) { return (v & 3) ? __builtin_bswap32(v) : v; }  // Cemu keeps contexts little-endian

// A switched-out thread's saved PC, LR and back chain (valid while it is blocked).
static void ThreadLine(const char *name, OSThread *t) {
	if (!t) {
		WdogPrintf("diag: wdog %s: no thread", name);
		return;
	}
	const uint32_t pc = ContextWord(t->context.srr0), lr = ContextWord(t->context.lr);
	uint32_t sp = t->context.gpr[1];
	const uint32_t lo = (uint32_t)(uintptr_t)t->stackEnd, hi = (uint32_t)(uintptr_t)t->stackStart;
	if (!(sp > lo && sp < hi))
		sp = __builtin_bswap32(sp);
	char chain[160];
	int n = 0;
	chain[0] = 0;
	for (int k = 0; k < 6 && sp > lo && sp + 8 <= hi && n < (int)sizeof(chain) - 12; k++) {
		const uint32_t next = *(const uint32_t *)(uintptr_t)sp;
		if (!(next > sp && next + 8 <= hi))
			break;
		n += snprintf(chain + n, sizeof(chain) - n, " %08x", *(const uint32_t *)(uintptr_t)(next + 4));
		sp = next;
	}
	WdogPrintf("diag: wdog %s: state %u core %d pc %08x lr %08x chain%s", name, (unsigned)t->state, (int)OSGetThreadAffinity(t),
	           (unsigned)pc, (unsigned)lr, chain[0] ? chain : " -");
}

static void Beat(double now) {
	static double lastBeat, lastChange, lastStuckReport;
	static int lastV = -1;
	if (!g_beats.load() || !PSP_IsInited())
		return;
	const int v = __DisplayGetVCount();
	if (v != lastV) {
		lastV = v;
		lastChange = now;
	}
	if (now - lastBeat >= 2.0) {
		lastBeat = now;
		WdogPrintf("diag: wdog beat: vblank %d, guest pc %08x, step '%s'", v, currentMIPS ? (unsigned)currentMIPS->pc : 0u, g_stepLine);
	}
	if (now - lastChange >= 4.0 && now - lastStuckReport >= 10.0) {
		lastStuckReport = now;
		WdogPrintf("diag: wdog STUCK: vblank %d unchanged for %d s", v, (int)(now - lastChange));
		ThreadLine("emu", g_emuThread);
	}
}

void WatchdogStart(OSThread *emuThread) {
	g_emuThread = emuThread;
	CrashInstall();
	InputThreadStart(g_watchdog, "diag watchdog", [] {
		while (g_watchdog.on) {
			Sleep(1.0);
			CrashReport();
			Beat(Now());
			const uint64_t d = g_stepDeadline.load();
			if (d && (uint64_t)OSGetTime() > d) {
				printf("diag: watchdog: step '%s' still running after %u s, exiting\n", g_stepLine, (unsigned)g_stepBudget);
				DiagInputStopAll();
				WiiU_RequestQuit();
				return;
			}
		}
	});
}

void WatchdogStop() { g_watchdog.on = false; }

void WatchdogBeats(bool on) { g_beats = on; }

void StepBegin(const char *line, const char *cmd, const char *rest) {
	double secs = 0;
	uint32_t budget = 300;
	if (!strcmp(cmd, "measure") && sscanf(rest, "%lf", &secs) == 1)
		budget = (uint32_t)secs + 120;
	else if (!strcmp(cmd, "run") && sscanf(rest, "%*s %lf", &secs) == 1)
		budget = (uint32_t)secs + 180;
	else if (!strcmp(cmd, "measurev") && sscanf(rest, "%lf", &secs) == 1)
		budget = (uint32_t)(secs / 6) + 120;  // down to 10% speed
	else if (!strcmp(cmd, "waitv") || !strcmp(cmd, "route") || !strcmp(cmd, "hold"))
		budget = 660;  // WaitVblanks gives up after 600 s
	snprintf(g_stepLine, sizeof(g_stepLine), "%s", line);
	g_stepBudget = budget;
	g_stepDeadline = (uint64_t)OSGetTime() + (uint64_t)OSSecondsToTicks(budget);
}

void StepsDone() { g_stepDeadline = 0; }

}  // namespace diag
