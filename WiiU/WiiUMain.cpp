// PPSSPP for the Wii U (Aroma, wut): the platform main and the System_* hooks.
#include <cstdio>
#include <sys/stat.h>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <coreinit/foreground.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <proc_ui/procui.h>
#include <sndcore2/core.h>
#include <sysapp/launch.h>

#include "WiiU/WiiUFsGuard.h"
#include "WiiU/WiiUHeaps.h"
#include "WiiU/WiiULog.h"
#include "WiiU/wut_extra.h"
#include "WiiU/WiiUHost.h"
#include "WiiU/GX2GraphicsContext.h"
#include "WiiU/WiiUDiag.h"

#include "ppsspp_config.h"
#include "Common/Log.h"
#include "Common/Log/LogManager.h"
#include "Common/Audio/AudioBackend.h"
#include "Common/Profiler/Profiler.h"
#include "Common/System/Display.h"
#include "Common/System/NativeApp.h"
#include "Common/System/Request.h"
#include "Common/Input/InputState.h"
#include "Common/Input/KeyCodes.h"
#include "Common/System/System.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/System.h"
#include "Core/HW/Display.h"
#include "GPU/GPU.h"

// One data folder for every build: sd:/wiiu/ppsspp/ (PSP/ = the memory stick, games/, the shader cache).
#define WIIU_DATA_DIR "fs:/vol/external01/wiiu/ppsspp/"
#define WIIU_OLD_DATA_DIR "fs:/vol/external01/wiiu/ppsspp/v120/"

// Exp1-Exp2 kept their data in sd:/wiiu/ppsspp/v120/: move the memory stick and shader cache up, once.
static void MoveOldData() {
	struct stat st;
	if (stat(WIIU_OLD_DATA_DIR "ppsspp/PSP", &st) == 0 && stat(WIIU_DATA_DIR "PSP", &st) != 0)
		rename(WIIU_OLD_DATA_DIR "ppsspp/PSP", WIIU_DATA_DIR "PSP");
	if (stat(WIIU_OLD_DATA_DIR "glslcache.bin", &st) == 0 && stat(WIIU_DATA_DIR "glslcache.bin", &st) != 0)
		rename(WIIU_OLD_DATA_DIR "glslcache.bin", WIIU_DATA_DIR "glslcache.bin");
}

static volatile bool g_QuitRequested;

void WiiU_RequestQuit() { g_QuitRequested = true; }

static void SaveCallback(void) { OSSavesDone_ReadyToRelease(); }

// Back to the Wii U Menu the Aroma way: ask for the menu, then let ProcUI run the app's exit.
static void ExitThroughProcUI() {
	WIIU_LOG("exit: SYSLaunchMenu\n");
	SYSLaunchMenu();
	for (;;) {
		ProcUIStatus status = ProcUIProcessMessages(TRUE);
		if (status == PROCUI_STATUS_EXITING)
			break;
		if (status == PROCUI_STATUS_RELEASE_FOREGROUND)
			ProcUIDrawDoneRelease();
	}
	WIIU_LOG("exit: ProcUI exiting\n");
	ProcUIShutdown();
}

int main(int argc, char **argv) {
	WiiUDiag_Init();
	WiiU_GuardFsDma();
	OSSetThreadName(OSGetCurrentThread(), "ppsspp emu");
	ProcUIInit(&SaveCallback);
	// HOME would need the GPU resources and MEM1/bucket heaps given back while in the background
	OSEnableHomeButtonMenu(FALSE);
	WiiU_MemoryInit();
	MoveOldData();
	setenv("HOME", WIIU_DATA_DIR, 1);
	// memstick = $XDG_CONFIG_HOME/ppsspp = sd:/wiiu/ppsspp (PSP/ under it)
	setenv("XDG_CONFIG_HOME", "fs:/vol/external01/wiiu", 1);

	PROFILE_INIT();
	PPCSetFpIEEEMode();

	WiiUInput_Init();

	std::vector<const char *> args = { WIIU_DATA_DIR "PPSSPP.rpx" };
	NativeInit((int)args.size(), args.data(), WIIU_DATA_DIR, WIIU_DATA_DIR, nullptr);

	g_display.Recalculate(854, 480, 1.0f, 1.0f, 1.0f);

	g_Config.iGPUBackend = (int)GPUBackend::OPENGL;  // GPU_GX2 takes the OpenGL slot (GPU/GPU.cpp)
	g_Config.bEnableSound = true;
	g_Config.bSoftwareRendering = false;
	g_Config.bHardwareTransform = true;
	g_Config.bSoftwareSkinning = false;
	// PPC vertex decoder JIT (GPU/Common/VertexDecoderPPC.cpp)
	g_Config.bVertexDecoderJit = true;
	// The IR JIT with its PowerPC backend (Core/MIPS/PPC/IrPpc*): exact against the IR interpreter, and in God of War
	// 0.67 points ahead of the older PPC JIT ("JIT", Core/MIPS/PPC/Ppc*, still in the CPU core setting).
	g_Config.iCpuCore = (int)CPUCore::JIT_IR;
	// No fault handler on the Wii U, but the whole 256 MB window is mapped (unused pages on one dummy page,
	// MemArenaWiiU.cpp), so unchecked guest accesses can't fault. The PPC JIT needs this for its loads/stores.
	g_Config.bFastMemory = true;
	// "Lazy texture caching" (upstream speed option): on the console about 11% faster in God of War (full-hash checks
	// of cached textures 239 -> 17 a frame).
	g_Config.bTextureBackoffCache = true;

	GX2GraphicsContext *ctx = new GX2GraphicsContext();
	if (!ctx->Init()) {
		g_QuitRequested = true;
	} else if (!NativeInitGraphics(ctx)) {
		g_QuitRequested = true;
	}
	NativeResized();

	WiiUAudio_Init();
	WiiUDiag_Start(WIIU_DATA_DIR);

	// PPSSPP runs the emulated CPU and the GPU backend on this thread
	for (int frame = 0; !g_QuitRequested; frame++) {
		NativeFrame(ctx);
		WiiUDiag_Frame(frame);
	}
	WiiUAudio_Shutdown();
	WiiUInput_Shutdown();
	NativeShutdownGraphics();
	ctx->Shutdown();
	delete ctx;
	NativeShutdown();

	WiiU_MemoryRelease();
	ExitThroughProcUI();
	WiiUDiag_Shutdown();
	return 0;
}

// --- System_* hooks ---

void System_Toast(std::string_view text) { WIIU_LOG("toast: %.*s\n", (int)text.size(), text.data()); }
void System_ShowKeyboard() {}
void System_Vibrate(int length_ms) {}
void System_LaunchUrl(LaunchUrlType urlType, std::string_view url) {}
AudioBackend *System_CreateAudioBackend() { return nullptr; }  // AX pulls from NativeMix (WiiUHost.cpp)
void System_AskForPermission(SystemPermission permission) {}
PermissionStatus System_GetPermissionStatus(SystemPermission permission) { return PERMISSION_STATUS_GRANTED; }
void System_Notify(SystemNotification notification) {}
std::vector<std::string> System_GetCameraDeviceList() { return {}; }
bool System_AudioRecordingIsAvailable() { return false; }
bool System_AudioRecordingState() { return false; }

bool System_MakeRequest(SystemRequestType type, int requestId, const std::string &param1, const std::string &param2, int64_t param3, int64_t param4) {
	switch (type) {
	case SystemRequestType::EXIT_APP:
	case SystemRequestType::RESTART_APP:
		WIIU_LOG("exit: requested by the UI\n");
		g_QuitRequested = true;
		return true;
	default:
		return false;
	}
}

std::string System_GetProperty(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_NAME:
		return "Wii U";
	case SYSPROP_LANGREGION:
		return "en_US";
	case SYSPROP_BUILD_VERSION:
		return PPSSPP_GIT_VERSION;
	case SYSPROP_USER_DOCUMENTS_DIR:
		return WIIU_DATA_DIR;
	default:
		return "";
	}
}

std::vector<std::string> System_GetPropertyStringVec(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_TEMP_DIRS:
		return { WIIU_DATA_DIR "tmp" };
	default:
		return {};
	}
}

int64_t System_GetPropertyInt(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_DISPLAY_XRES:
		return 854;
	case SYSPROP_DISPLAY_YRES:
		return 480;
	case SYSPROP_DEVICE_TYPE:
		return DEVICE_TYPE_TV;
	case SYSPROP_AUDIO_SAMPLE_RATE:
		return 48000;
	case SYSPROP_AUDIO_FRAMES_PER_BUFFER:
		return AX_FRAME_SIZE;
	case SYSPROP_DISPLAY_COUNT:
		return 1;
	default:
		return -1;
	}
}

float System_GetPropertyFloat(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_DISPLAY_REFRESH_RATE:
		return 59.94f;
	case SYSPROP_DISPLAY_DPI:
		return 96.0f;
	case SYSPROP_DISPLAY_SAFE_INSET_LEFT:
	case SYSPROP_DISPLAY_SAFE_INSET_RIGHT:
	case SYSPROP_DISPLAY_SAFE_INSET_TOP:
	case SYSPROP_DISPLAY_SAFE_INSET_BOTTOM:
		return 0.0f;
	default:
		return -1;
	}
}

bool System_GetPropertyBool(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_HAS_BACK_BUTTON:
		return true;
	case SYSPROP_CAN_JIT:
		return true;
	case SYSPROP_APP_GOLD:
		return false;
	default:
		return false;
	}
}
