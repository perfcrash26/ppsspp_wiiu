// The diag runner (diag builds only). If diag.txt exists in the data folder, its steps run in order on a background
// thread and report over the log, then the app exits:
//   boot <jit|ir|interp> <path>     boot a game and leave it running ("jit" = the default recompiler)
//   run <core> <seconds> <path>     boot, run, report the speed
//   stopgame                        shut the running game down
//   measure <seconds> [label]       the running game's speed over wall time
//   measurev <vblanks> [label]      the speed over exactly that many emulated frames
//   hashv <vblanks> [label]         hash PSP RAM + VRAM at exactly that vblank from now
//   state save|load <file>          a save state in the data folder
//   shot <name> [render]            the displayed frame (render: the frame being drawn) as shots/<name>.png
//   wait <seconds> | waitv <vblanks>
//   press <button> [seconds] | pressv <button> [vblanks]
//                                   buttons: cross circle square triangle start select up down left right l r
//   hold <buttons|-> <x> <y> <vblanks>   buttons (a+b together) and the left stick (-1..1) for that many frames
//   spam <hold> <taps> [vblanks] | spam off      background: hold some buttons, tap others in turn
//   spiral <vblanks> [grow%] | spiral off        background: the left stick turns circles
//   route once|loop|arm|armloop <buttons:x:y:vblanks> ... | route wait | route off
//                                   background segments from the emulated vblank (arm: from the next state load)
//   irfuzz [cases] [op|all]          IR ops: the interpreter vs the PowerPC back end, bit for bit (IR JIT running)
//   config | log <level> | guestprintf <0|1> | wdog <0|1> | step <name> | exit
// Paths may use sd:/ for the SD card. Lines starting with # are ignored.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <coreinit/thread.h>
#include <coreinit/time.h>

#include "Core/Config.h"
#include "Common/Log/LogManager.h"
#include "Common/System/System.h"
#include "Core/System.h"
#include "Core/HW/Display.h"
#include "GPU/GPU.h"
#include "GPU/GPUCommon.h"
#include "WiiU/WiiUDiag.h"
#include "WiiU/WiiUHost.h"
#include "WiiU/diag/DiagInput.h"
#include "WiiU/diag/DiagLog.h"
#include "WiiU/diag/DiagSteps.h"
#include "WiiU/diag/DiagWatchdog.h"

extern void (*volatile g_wiiuVblankHook)();  // Core/HLE/sceDisplay.cpp calls it at each emulated vblank

using namespace diag;

namespace {

volatile bool g_running;
OSThread *g_emuThread;

void OnVblank() {
	RouteOnVblank();
	HashOnVblank();
	FuzzOnVblank();
}

// ---- steps: each gets the text after its name ----

void StepBoot(const char *rest) {
	char core[32] = {};
	int n = 0;
	SpamStop();
	SpiralStop();
	if (sscanf(rest, "%31s %n", core, &n) >= 1)
		Boot(ParseCore(core), SdPath(rest + n));
}

void StepRun(const char *rest) {
	char core[32] = {};
	double secs = 0;
	int n = 0;
	if (sscanf(rest, "%31s %lf %n", core, &secs, &n) >= 2 && Boot(ParseCore(core), SdPath(rest + n)))
		Measure(secs, true, "");
}

void StepMeasure(const char *rest) {
	double secs = 0;
	char label[32] = {};
	if (sscanf(rest, "%lf %31s", &secs, label) >= 1)
		Measure(secs, false, label);
}

void StepMeasureV(const char *rest) {
	int n = 0;
	char label[32] = {};
	if (sscanf(rest, "%d %31s", &n, label) >= 1 && n > 0)
		MeasureV(n, label);
}

void StepHashV(const char *rest) {
	int n = 0;
	char label[64] = {};
	if (sscanf(rest, "%d %63s", &n, label) >= 1)
		HashV(n, label[0] ? label : "-");
}

void StepState(const char *rest) {
	char op[8] = {}, name[64] = {};
	if (sscanf(rest, "%7s %63s", op, name) == 2)
		State(op, name);
	else
		printf("diag: state: usage state save|load <file>\n");
}

void StepShot(const char *rest) {
	char name[32] = "shot", type[16] = "";
	sscanf(rest, "%31s %15s", name, type);
	Shot(name, !strcmp(type, "render"));
}

void StepWait(const char *rest) {
	double secs = 0;
	if (sscanf(rest, "%lf", &secs) == 1)
		Sleep(secs);
}

void StepWaitV(const char *rest) {
	int n = 0;
	if (sscanf(rest, "%d", &n) == 1)
		WaitVblanks(n);
}

void StepPress(const char *rest) {
	char button[32] = {};
	double hold = 0.15;
	if (sscanf(rest, "%31s %lf", button, &hold) >= 1)
		Press(button, hold);
}

void StepPressV(const char *rest) {
	char button[32] = {};
	int hold = 6;
	if (sscanf(rest, "%31s %d", button, &hold) >= 1)
		PressV(button, hold);
}

void StepHold(const char *rest) {
	char buttons[64] = {};
	float x = 0, y = 0;
	int v = 0;
	if (sscanf(rest, "%63s %f %f %d", buttons, &x, &y, &v) != 4 || v <= 0) {
		printf("diag: hold: want <buttons|-> <x> <y> <vblanks>\n");
		return;
	}
	char seg[96];
	snprintf(seg, sizeof(seg), "%s:%f:%f:%d", buttons, x, y, v);
	InputSeg s;
	if (ParseSeg(seg, &s)) {
		RouteStart({ s }, false);
		RouteWait();
	}
}

void StepSpam(const char *rest) {
	char hold[32] = {}, taps[64] = "-";
	int period = 4;
	if (sscanf(rest, "%31s %63s %d", hold, taps, &period) < 1)
		return;
	if (!strcmp(hold, "off")) {
		SpamStop();
		return;
	}
	std::vector<u32> each;
	ButtonList(taps, &each);
	SpamStart(ButtonList(hold), each, std::max(1, period));
}

void StepSpiral(const char *rest) {
	char first[32] = {};
	int grow = 15;
	if (sscanf(rest, "%31s %d", first, &grow) < 1)
		return;
	if (!strcmp(first, "off"))
		SpiralStop();
	else
		SpiralStart(atoi(first), grow);
}

std::vector<InputSeg> ParseSegs(const char *p) {
	std::vector<InputSeg> segs;
	char tok[96];
	int n = 0;
	while (sscanf(p, "%95s %n", tok, &n) == 1) {
		InputSeg s;
		if (ParseSeg(tok, &s))
			segs.push_back(s);
		else
			printf("diag: route: bad segment %s\n", tok);
		p += n;
	}
	return segs;
}

void StepRoute(const char *rest) {
	char mode[16] = {};
	int used = 0;
	if (sscanf(rest, "%15s %n", mode, &used) < 1)
		return;
	if (!strcmp(mode, "off")) {
		RouteStop();
		return;
	}
	if (!strcmp(mode, "wait")) {
		RouteWait();
		return;
	}
	std::vector<InputSeg> segs = ParseSegs(rest + used);
	if (segs.empty())
		return;
	const bool armed = !strcmp(mode, "arm") || !strcmp(mode, "armloop");
	const size_t count = segs.size();
	if (armed) {
		RouteArm(std::move(segs), !strcmp(mode, "armloop"));
	} else {
		RouteStop();
		RouteStart(std::move(segs), !strcmp(mode, "loop"));
	}
	printf("diag: route %s, %u segments%s\n", mode, (unsigned)count, armed ? " (start at the next state load)" : "");
}

void StepLog(const char *rest) {
	int level = 0;
	if (sscanf(rest, "%d", &level) == 1 && level > 0) {
		g_logManager.SetAllLogLevels((LogLevel)level);
		printf("diag: log level %d\n", level);
	}
}

// "guestprintf 1": the game's stdout/stderr (Log::Printf, INFO) to the log, e.g. pspautotests output
void StepGuestPrintf(const char *rest) {
	int on = 0;
	sscanf(rest, "%d", &on);
	g_logManager.SetLogLevel(Log::Printf, on ? LogLevel::LINFO : LogLevel::LWARNING);
}

void StepIRFuzz(const char *rest) {
	int n = 0;
	char op[32] = "";
	sscanf(rest, "%d %31s", &n, op);
	IRFuzz(n, op);
}

void StepWdog(const char *rest) { WatchdogBeats(atoi(rest) != 0); }

// a marker in the log, so a console freeze shows which step it was in
void StepMarker(const char *rest) { printf("diag: step %s\n", rest); }

void StepConfig(const char *) { PrintConfig(); }
void StepGeDump(const char *rest) { GeDump(atoi(rest)); }
void StepStopGame(const char *) { StopGame(); }

// Runtime switches for A/B lists, all from the next boot; other "set" lines are reported and skipped.
// set gethread 0: the GE runs inline on the emulator thread (no worker); 1: the worker again
// set ignorecompat <names|none>: compat flags to ignore (IgnoreCompatSettings; e.g. GEWorkerAlways)
// set forcecompat <names|none>: compat flags forced on for the booted game (PPSSPP_FORCE_COMPAT)
// set funcreplace <0|1>: MIPS function replacements and hooks (FunctionReplacements)
void StepSet(const char *rest) {
	char key[32] = {}, val[32] = {};
	if (sscanf(rest, "%31s %31s", key, val) == 2) {
		if (!strcmp(key, "gethread")) {
			setenv("PPSSPP_GETHREAD", val, 1);
			printf("diag: set gethread %s (from the next boot)\n", val);
			return;
		}
		if (!strcmp(key, "ignorecompat")) {
			g_Config.sIgnoreCompatSettings = strcmp(val, "none") ? val : "";
			printf("diag: set ignorecompat \"%s\" (from the next boot)\n", g_Config.sIgnoreCompatSettings.c_str());
			return;
		}
		if (!strcmp(key, "forcecompat")) {
			if (strcmp(val, "none"))
				setenv("PPSSPP_FORCE_COMPAT", val, 1);
			else
				unsetenv("PPSSPP_FORCE_COMPAT");
			printf("diag: set forcecompat %s (from the next boot)\n", val);
			return;
		}
		if (!strcmp(key, "funcreplace")) {
			g_Config.bFuncReplacements = atoi(val) != 0;
			printf("diag: set funcreplace %d (from the next boot)\n", (int)g_Config.bFuncReplacements);
			return;
		}
	}
	printf("diag: set %s: not a switch in this build\n", rest);
}

struct Step {
	const char *name;
	void (*fn)(const char *rest);
};

const Step kSteps[] = {
	{ "boot", StepBoot }, { "run", StepRun }, { "stopgame", StepStopGame },
	{ "measure", StepMeasure }, { "measurev", StepMeasureV }, { "hashv", StepHashV },
	{ "state", StepState }, { "shot", StepShot }, { "config", StepConfig },
	{ "wait", StepWait }, { "waitv", StepWaitV }, { "press", StepPress }, { "pressv", StepPressV },
	{ "hold", StepHold }, { "spam", StepSpam }, { "spiral", StepSpiral }, { "route", StepRoute },
	{ "log", StepLog }, { "guestprintf", StepGuestPrintf }, { "wdog", StepWdog }, { "step", StepMarker },
	{ "irfuzz", StepIRFuzz }, { "gedump", StepGeDump },
	{ "set", StepSet },
};

// false: the script asked to exit
bool RunStep(const std::string &line) {
	char cmd[16] = {};
	int skip = 0;
	if (sscanf(line.c_str(), "%15s %n", cmd, &skip) < 1)
		return true;
	if (!strcmp(cmd, "exit"))
		return false;
	const char *rest = line.c_str() + skip;
	StepBegin(line.c_str(), cmd, rest);
	for (const Step &s : kSteps) {
		if (!strcmp(s.name, cmd)) {
			s.fn(rest);
			return true;
		}
	}
	printf("diag: unknown step: %s\n", line.c_str());
	return true;
}

void DiagThread(std::vector<std::string> steps) {
	OSSetThreadName(OSGetCurrentThread(), "diag");
	Sleep(3);  // let the UI come up
	WatchdogStart(g_emuThread);
	for (const std::string &line : steps) {
		if (!RunStep(line))
			break;
	}
	StepsDone();
	SpamStop();
	SpiralStop();
	WatchdogStop();
	printf("diag: done, exiting\n");
	WiiU_RequestQuit();
}

std::vector<std::string> LoadSteps(const std::string &file) {
	std::vector<std::string> steps;
	FILE *f = fopen(file.c_str(), "r");
	if (!f)
		return steps;
	char line[2048];  // route lines run long
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] && line[0] != '#')
			steps.push_back(line);
	}
	fclose(f);
	printf("diag: %u steps from %s\n", (unsigned)steps.size(), file.c_str());
	return steps;
}

// every 5 s while a game runs: emulated vblanks/s, game frames/s, speed, audio health
void StatsThread() {
	OSSetThreadName(OSGetCurrentThread(), "diag stats");
	int lastUnder = 0, lastOver = 0;
	while (g_running) {
		OSSleepTicks(OSSecondsToTicks(5));
		if (!g_running || !PSP_IsInited())
			continue;
		float vps, fps, actual;
		__DisplayGetFPS(&vps, &fps, &actual);
		printf("stats: vps %.1f fps %.1f actual %.1f speed %.1f%%\n", vps, fps, actual, vps / (60.0f / 1.001f) * 100.0f);
		char buf[512] = {};
		int bufNow = 0, bufMax = 0, target = 0, under = 0, over = 0;
		System_AudioGetDebugStats(buf, sizeof(buf));
		sscanf(buf, "Audio buffer: %d/%d (target: %d)", &bufNow, &bufMax, &target);
		if (const char *p = strstr(buf, "Underruns: "))
			sscanf(p, "Underruns: %d", &under);
		if (const char *p = strstr(buf, "Overruns: "))
			sscanf(p, "Overruns: %d", &over);
		printf("audio: buffer %d/%d target %d | underruns +%d overruns +%d\n", bufNow, bufMax, target, under - lastUnder, over - lastOver);
		lastUnder = under;
		lastOver = over;
	}
}

}  // namespace

void WiiUDiag_Init() {
	WiiU_LogInit();
	printf("PPSSPP %s (diag build)\n", PPSSPP_GIT_VERSION);
}

void WiiUDiag_Start(const char *dataDir) {
	g_running = true;
	g_emuThread = OSGetCurrentThread();
	g_logManager.EnableOutput(LogOutput::Printf);  // PPSSPP's warnings and errors to the log
	std::thread(StatsThread).detach();
	SetDataDir(dataDir);
	std::vector<std::string> steps = LoadSteps(std::string(dataDir) + "diag.txt");
	if (steps.empty())
		return;
	g_wiiuVblankHook = &OnVblank;
	std::thread(DiagThread, std::move(steps)).detach();
}

void WiiUDiag_Frame(int frame) {
	if (frame < 3 || frame % 300 == 0)
		printf("main: frame %d | gpu: %d draws %d flushes %d verts %d clears %d fbos %d tex decoded %d blocktransfers %.1f ms lists\n",
		       frame, gpuStats.numDrawCalls, gpuStats.numFlushes, gpuStats.numVertsSubmitted, gpuStats.numClears,
		       gpuStats.numFBOsCreated, gpuStats.numTexturesDecoded, gpuStats.numBlockTransfers,
		       gpuStats.msProcessingDisplayLists * 1000.0);
}

void WiiUDiag_Shutdown() {
	g_running = false;
	g_wiiuVblankHook = nullptr;
	printf("exit: shutting down\n");
	WiiU_LogDeinit();
}
