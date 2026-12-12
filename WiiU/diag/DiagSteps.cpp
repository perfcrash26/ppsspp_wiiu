// The diag runner's game steps: boot a game, measure its speed (wall time or exact emulated frames), hash PSP memory at
// an exact frame, save states and screenshots. All run on the diag thread except HashOnVblank (emulator thread).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <sys/stat.h>

#include "Common/File/Path.h"
#include "Common/System/Request.h"
#include "Common/System/System.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/MemMap.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/SaveState.h"
#include "Core/Screenshot.h"
#include "Core/System.h"
#include "Core/HW/Display.h"
#include "GPU/GPU.h"
#include "GPU/GPUCommon.h"
#include "GPU/Debugger/Record.h"
#include "ext/xxhash.h"
#include "WiiU/diag/DiagInput.h"
#include "WiiU/diag/DiagSteps.h"

void GeFront_Drain();  // GPU/GeFrontend.cpp

namespace diag {

static std::string g_dataDir;
static int g_runCore;
static double g_bootSeconds;

void SetDataDir(const std::string &dir) { g_dataDir = dir; }
const std::string &DataDir() { return g_dataDir; }

std::string SdPath(const char *p) {
	if (!strncmp(p, "sd:/", 4))
		return std::string("fs:/vol/external01/") + (p + 4);
	return p;
}

// Also appended to results.txt, so a run whose network was down still leaves its numbers on the card.
void Result(const char *line) {
	printf("%s", line);
	if (FILE *f = fopen((g_dataDir + "results.txt").c_str(), "a")) {
		fputs(line, f);
		fclose(f);
	}
}

// "jit" and "irjit" both name the default recompiler (the IR JIT with its PowerPC back end).
int ParseCore(const char *name) {
	if (!strcmp(name, "jit") || !strcmp(name, "irjit"))
		return (int)CPUCore::JIT_IR;
	if (!strcmp(name, "ir"))
		return (int)CPUCore::IR_INTERPRETER;
	return (int)CPUCore::INTERPRETER;
}

static const char *CoreName(int core) {
	switch ((CPUCore)core) {
	case CPUCore::JIT: return "jit";
	case CPUCore::IR_INTERPRETER: return "ir";
	case CPUCore::JIT_IR: return "irjit";
	default: return "interp";
	}
}

static bool IsRunning(const std::string &path) {
	return PSP_GetBootState() == BootState::Complete && PSP_CoreParameter().fileToStart == Path(path);
}

// The UI boots the game (EmuScreen switches games if one is running); the CPU core applies at boot.
bool Boot(int core, const std::string &path) {
	printf("diag: boot %s %s\n", CoreName(core), path.c_str());
	g_Config.iCpuCore = core;
	g_runCore = core;
	const double t0 = Now();
	for (int attempt = 0; attempt < 3 && !IsRunning(path); attempt++) {
		const double ta = Now();
		System_PostUIMessage(UIMessage::REQUEST_GAME_BOOT, path);
		while (!IsRunning(path) && PSP_GetBootState() != BootState::Failed && Now() - ta < 60)
			Sleep(0.25);
		if (!IsRunning(path))
			printf("diag: boot %s: attempt %d did not take (boot state %d)\n", CoreName(core), attempt + 1, (int)PSP_GetBootState());
	}
	g_bootSeconds = Now() - t0;
	if (!IsRunning(path)) {
		printf("diag: boot %s: did not boot\n", CoreName(core));
		return false;
	}
	return true;
}

void StopGame() {
	if (!PSP_IsInited()) {
		printf("diag: stopgame: no game running\n");
		return;
	}
	SpamStop();
	SpiralStop();
	System_PostUIMessage(UIMessage::REQUEST_GAME_STOP);
	const double t0 = Now();
	while ((PSP_IsInited() || PSP_GetBootState() == BootState::Complete) && Now() - t0 < 30)
		Sleep(0.25);
	printf("diag: stopgame: %s after %.1f s\n", PSP_IsInited() ? "STILL RUNNING" : "stopped", Now() - t0);
	Sleep(2);  // let the menu come up
}

// audio underruns so far, so every measured window reports its own
static int Underruns() {
	char buf[512] = {};
	int under = 0;
	System_AudioGetDebugStats(buf, sizeof(buf));
	if (const char *p = strstr(buf, "Underruns: "))
		sscanf(p, "Underruns: %d", &under);
	return under;
}

static float SpeedPercent(double vblanksPerSecond) { return (float)(vblanksPerSecond / (60.0 / 1.001) * 100.0); }

// The speed over the next few seconds (the first 5 s sample is dropped when skipFirst: it includes loading).
void Measure(double seconds, bool skipFirst, const char *label) {
	const int under0 = Underruns();
	int frames = 0, samples = 0, used = 0;
	float minSpeed = 1000, sumSpeed = 0;
	const double t1 = Now();
	while (Now() - t1 < seconds) {
		Sleep(5);
		float vps, fps, actual;
		__DisplayGetFPS(&vps, &fps, &actual);
		const float speed = SpeedPercent(vps);
		if (fps > 0)
			frames++;
		if (samples > 0 || !skipFirst) {
			minSpeed = std::min(minSpeed, speed);
			sumSpeed += speed;
			used++;
		}
		samples++;
	}
	char line[256];
	snprintf(line, sizeof(line), "diag: result %s%s%s boot %.1fs avg_speed %.1f%% min_speed %.1f%% samples_with_frames %d/%d underruns %d\n",
	         CoreName(g_runCore), label[0] ? " " : "", label, g_bootSeconds, used ? sumSpeed / used : 0.0f, used ? minSpeed : 0.0f,
	         frames, samples, Underruns() - under0);
	Result(line);
}

// The wall time of the next n emulated vblanks. With a frame-exact route from a save state, every variant covers the
// same game frames (a fixed wall time lets a faster variant play further).
void MeasureV(int n, const char *label) {
	const int under0 = Underruns();
	const int start = __DisplayGetVCount();
	const double t0 = Now();
	while (PSP_IsInited() && __DisplayGetVCount() - start < n && Now() - t0 < 600)
		Sleep(0.002);
	const double wall = Now() - t0;
	const int got = __DisplayGetVCount() - start;
	const float speed = wall > 0 ? SpeedPercent(got / wall) : 0.0f;
	char line[256];
	snprintf(line, sizeof(line), "diag: result %s%s%s boot %.1fs avg_speed %.1f%% min_speed %.1f%% samples_with_frames 1/1 (%d vblanks in %.2f s) underruns %d\n",
	         CoreName(g_runCore), label[0] ? " " : "", label, g_bootSeconds, speed, speed, got, wall, Underruns() - under0);
	Result(line);
}

// hashv: PSP user RAM and VRAM hashed at exactly the n-th emulated vblank from now (emulator thread, after draining the
// GE worker), so two builds started from the same save state can be compared frame-exactly.
static std::atomic<int> g_hashTarget{-1};
static std::atomic<bool> g_hashDone{false};
static uint64_t g_hashRam, g_hashVram;
static double g_hashMs;

void HashOnVblank() {
	const int target = g_hashTarget.load();
	if (target < 0 || __DisplayGetVCount() < target)
		return;
	g_hashTarget = -1;
	const double t0 = Now();
	GeFront_Drain();
	// The JIT's block-entry markers in RAM encode code-cache offsets: hash RAM without them, as save states do.
	std::vector<u32> savedOps;
	if (MIPSComp::jit)
		savedOps = MIPSComp::jit->SaveAndClearEmuHackOps();
	g_hashRam = XXH3_64bits(Memory::GetPointerUnchecked(0x08800000), Memory::g_MemorySize - 0x00800000);
	if (MIPSComp::jit)
		MIPSComp::jit->RestoreSavedEmuHackOps(savedOps);
	g_hashVram = XXH3_64bits(Memory::GetPointerUnchecked(0x04000000), 0x00200000);
	g_hashMs = (Now() - t0) * 1000.0;
	g_hashDone = true;
}

void HashV(int n, const char *label) {
	if (!PSP_IsInited()) {
		printf("diag: hash %s: no game running\n", label);
		return;
	}
	g_hashDone = false;
	const int target = __DisplayGetVCount() + n;
	g_hashTarget = target;
	const double t0 = Now();
	while (!g_hashDone && PSP_IsInited() && Now() - t0 < 600)
		Sleep(0.005);
	g_hashTarget = -1;
	if (g_hashDone)
		printf("diag: hash %s vblank %d ram %016llx vram %016llx (%.1f ms)\n", label, target, (unsigned long long)g_hashRam,
		       (unsigned long long)g_hashVram, g_hashMs);
	else
		printf("diag: hash %s: vblank %d not reached\n", label, target);
}

// state save|load <file>: a PPSSPP save state in the data folder (made in Cemu to skip long intros). A successful load
// starts an armed route.
void State(const char *op, const char *name) {
	if (!PSP_IsInited()) {
		printf("diag: state: usage state save|load <file> (with a game running)\n");
		return;
	}
	const Path file = Path(g_dataDir + name);
	static std::atomic<int> done;  // 1 ok, 2 failed (static: the callback may come after a timeout)
	done = 0;
	auto cb = [](SaveState::Status st, std::string_view msg) {
		printf("diag: state: %.*s\n", (int)msg.size(), msg.data());
		if (st != SaveState::Status::FAILURE)
			RouteFireArmed();
		done = st == SaveState::Status::FAILURE ? 2 : 1;
	};
	const double t0 = Now();
	if (!strcmp(op, "save"))
		SaveState::Save(file, -1, cb);
	else
		SaveState::Load(file, -1, cb);
	while (!done && Now() - t0 < 60)
		Sleep(0.05);
	printf("diag: state %s %s: %s in %.1f s\n", op, file.c_str(), done == 1 ? "ok" : done == 2 ? "FAILED" : "timed out", Now() - t0);
}

// The game's displayed framebuffer (render: the one being drawn; a GE dump replay draws into the back buffer) as
// shots/<name>.png in the data folder.
void Shot(const char *name, bool render) {
	if (!PSP_IsInited()) {
		printf("diag: shot %s: no game running\n", name);
		return;
	}
	mkdir((g_dataDir + "shots").c_str(), 0777);
	const std::string file = g_dataDir + "shots/" + name + ".png";
	volatile int done = 0;
	ScheduleScreenshot(Path(file), ScreenshotFormat::PNG, render ? ScreenshotType::Render : ScreenshotType::Display, 0, [&done](ScreenshotResult r) {
		done = r == ScreenshotResult::Success ? 1 : -1;
	});
	for (int i = 0; i < 100 && !done; i++)
		Sleep(0.1);
	printf("diag: shot %s: %s\n", file.c_str(), done > 0 ? "saved" : done < 0 ? "failed" : "timed out");
}

// The settings in force (after a boot: per-game settings included), to rule out an ini difference.
// gedump [n]: record n GE frames in a row (each the next frame after the previous dump is written) as .ppdmp files
// in the memstick's PSP/SYSTEM/DUMP (GPU/Debugger/Record.cpp): the input of a GE command census.
void GeDump(int frames) {
	if (frames < 1)
		frames = 1;
	for (int i = 0; i < frames; i++) {
		if (!PSP_IsInited() || !gpuDebug) {
			printf("diag: gedump: no game running\n");
			return;
		}
		static std::atomic<bool> done;
		static std::string where;
		done = false;
		if (!gpuDebug->GetRecorder()->RecordNextFrame([](const Path &p) { where = p.ToString(); done = true; })) {
			printf("diag: gedump: a recording is already pending\n");
			return;
		}
		const double t0 = Now();
		while (!done && PSP_IsInited() && Now() - t0 < 300)
			Sleep(0.02);
		if (!done) {
			printf("diag: gedump: no dump after 300 s\n");
			return;
		}
		printf("diag: gedump: %d/%d wrote %s\n", i + 1, frames, where.c_str());
	}
}

void PrintConfig() {
	printf("diag: config skipbuffereffects %d res %d readback %d bloomhack %d backoff %d vdjit %d fastmem %d "
	       "frameskip %d/%d rangecull-off %d swskin %d texscale %d aniso %d msaa %d hwtess %d gameconfig %d\n",
	       (int)g_Config.bSkipBufferEffects, g_Config.iInternalResolution, g_Config.iSkipGPUReadbackMode,
	       g_Config.iBloomHack, (int)g_Config.bTextureBackoffCache, (int)g_Config.bVertexDecoderJit,
	       (int)g_Config.bFastMemory, g_Config.iFrameSkip, (int)g_Config.bAutoFrameSkip,
	       (int)g_Config.bDisableRangeCulling, (int)g_Config.bSoftwareSkinning, g_Config.iTexScalingLevel,
	       g_Config.iAnisotropyLevel, g_Config.iMultiSampleLevel, (int)g_Config.bHardwareTessellation,
	       (int)g_Config.IsGameSpecific());
}

}  // namespace diag

void WiiU_IRFuzz(int cases, const char *only);  // Core/MIPS/PPC/IrPpcFuzz.cpp

namespace diag {

// irfuzz [cases] [op|all]: IR ops through the interpreter and the native back end on random and edge inputs, on the
// emulator thread at the next vblank (the JIT's code space is written there), with the IR JIT running.
static std::atomic<bool> g_fuzzPending{false}, g_fuzzDone{false};
static int g_fuzzCases;
static char g_fuzzOp[32];

void FuzzOnVblank() {
	if (!g_fuzzPending.exchange(false))
		return;
	WiiU_IRFuzz(g_fuzzCases, g_fuzzOp[0] && strcmp(g_fuzzOp, "all") ? g_fuzzOp : nullptr);
	g_fuzzDone = true;
}

void IRFuzz(int cases, const char *op) {
	if (!PSP_IsInited()) {
		printf("irfuzz: no game running\n");
		return;
	}
	g_fuzzCases = cases > 0 ? cases : 800;
	snprintf(g_fuzzOp, sizeof(g_fuzzOp), "%s", op);
	g_fuzzDone = false;
	g_fuzzPending = true;
	const double t0 = Now();
	while (!g_fuzzDone && PSP_IsInited() && Now() - t0 < 600)
		Sleep(0.01);
	if (!g_fuzzDone)
		printf("irfuzz: did not run\n");
}

}  // namespace diag
