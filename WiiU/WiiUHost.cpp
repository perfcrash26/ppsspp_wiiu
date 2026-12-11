#include <cmath>

#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <cstdio>
#include <sndcore2/core.h>
#include <sndcore2/voice.h>
#include <vpad/input.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>

#include "WiiU/WiiULog.h"
#include <algorithm>
#include <cstring>
#include <malloc.h>
#include "WiiU/wut_extra.h"

#include "Common/Common.h"
#include "Common/Log.h"
#include "Common/System/NativeApp.h"
#include "Common/Input/InputState.h"
#include "Common/Input/KeyCodes.h"
#include "WiiU/WiiUHost.h"

// The GamePad's sticks reach the corners of a circle; the PSP's nub reaches a square.
static void VPADRangeToPSPRange(VPADVec2D *vec) {
	if (vec->x == 0.0f || vec->y == 0.0f)
		return;
	float x = fabsf(vec->x);
	float y = fabsf(vec->y);
	float phi = atanf(y / x);
	float scale = (x > y) ? 1.0f / cosf(phi) : 1.0f / sinf(phi);
	vec->x = std::max(-1.0f, std::min(1.0f, vec->x * scale));
	vec->y = std::max(-1.0f, std::min(1.0f, vec->y * scale));
}

static void VPADCallback(VPADChan chan) {
	// by VPAD button bit; face buttons by position (B bottom = XInput A = cross)
	static const InputKeyCode keymap[] = {
		NKCODE_UNKNOWN,       // SYNC
		NKCODE_UNKNOWN,       // HOME: quits the app (below)
		NKCODE_BUTTON_SELECT, // MINUS
		NKCODE_BUTTON_START,  // PLUS
		NKCODE_BUTTON_R1,     // R
		NKCODE_BUTTON_L1,     // L
		NKCODE_BUTTON_R2,     // ZR
		NKCODE_BUTTON_L2,     // ZL
		NKCODE_DPAD_DOWN,     // DOWN
		NKCODE_DPAD_UP,       // UP
		NKCODE_DPAD_RIGHT,    // RIGHT
		NKCODE_DPAD_LEFT,     // LEFT
		NKCODE_BUTTON_X,      // Y (left = square)
		NKCODE_BUTTON_Y,      // X (top = triangle)
		NKCODE_BUTTON_A,      // B (bottom = cross)
		NKCODE_BUTTON_B,      // A (right = circle)
		NKCODE_UNKNOWN,       // TV
		NKCODE_BUTTON_THUMBR, // STICK_R
		NKCODE_BUTTON_THUMBL, // STICK_L
	};

	VPADStatus vpad;
	VPADReadError readError;
	VPADRead(chan, &vpad, 1, &readError);
	if (readError)
		return;
	// The HOME menu is off (WiiUMain.cpp), so HOME is always the way out.
	if (vpad.trigger & VPAD_BUTTON_HOME) {
		WIIU_LOG("exit: HOME pressed\n");
		WiiU_RequestQuit();
	}

	static bool touching;
	if (vpad.tpFiltered1.validity != VPAD_VALID)
		vpad.tpFiltered1.touched = false;
	if (vpad.tpFiltered1.touched || touching) {
		VPADTouchData calibrated;
		VPADGetTPCalibratedPointEx(chan, VPAD_TP_854X480, &calibrated, &vpad.tpFiltered1);
		TouchInput touch{};
		touch.x = (float)calibrated.x;
		touch.y = (float)calibrated.y;
		touch.id = 0;
		touch.buttons = 1;
		touch.flags = vpad.tpFiltered1.touched ? (touching ? TouchInputFlags::MOVE : TouchInputFlags::DOWN) : TouchInputFlags::UP;
		touching = vpad.tpFiltered1.touched;
		NativeTouch(touch);
	}

	for (int i = 0; i < (int)ARRAY_SIZE(keymap); i++) {
		if (keymap[i] == NKCODE_UNKNOWN)
			continue;
		if ((vpad.trigger | vpad.release) & (1u << i))
			NativeKey(KeyInput(DEVICE_ID_XINPUT_0, keymap[i], (vpad.trigger & (1u << i)) ? KeyInputFlags::DOWN : KeyInputFlags::UP));
	}

	static VPADVec2D prevLeft, prevRight;
	AxisInput axes[4];
	int n = 0;
	if (prevLeft.x != vpad.leftStick.x || prevLeft.y != vpad.leftStick.y) {
		prevLeft = vpad.leftStick;
		VPADRangeToPSPRange(&vpad.leftStick);
		axes[n++] = { DEVICE_ID_XINPUT_0, JOYSTICK_AXIS_X, vpad.leftStick.x };
		axes[n++] = { DEVICE_ID_XINPUT_0, JOYSTICK_AXIS_Y, vpad.leftStick.y };
	}
	if (prevRight.x != vpad.rightStick.x || prevRight.y != vpad.rightStick.y) {
		prevRight = vpad.rightStick;
		VPADRangeToPSPRange(&vpad.rightStick);
		axes[n++] = { DEVICE_ID_XINPUT_0, JOYSTICK_AXIS_Z, vpad.rightStick.x };
		axes[n++] = { DEVICE_ID_XINPUT_0, JOYSTICK_AXIS_RZ, vpad.rightStick.y };
	}
	if (n)
		NativeAxis(axes, n);
}

void WiiUInput_Init() {
	VPADInit();
	WPADEnableURCC(true);
	WPADEnableWiiRemote(true);
	KPADInit();
	VPADSetSamplingCallback(VPAD_CHAN_0, VPADCallback);
}

void WiiUInput_Shutdown() {
	VPADSetSamplingCallback(VPAD_CHAN_0, nullptr);
}

#define AX_FRAMES 2
static_assert(!(AX_FRAMES & (AX_FRAMES - 1)), "AX_FRAMES must be a power of two");

static AXMVoice *mvoice;
static s16 __attribute__((aligned(64))) axBuffers[2][AX_FRAMES][AX_FRAME_SIZE];

static void AXCallback() {
	static s16 mixBuffer[AX_FRAME_SIZE * 2];
	static int pos;
	// keep half the loop ahead of the play position
	AXVoiceOffsets offsets;
	AXGetVoiceOffsets(mvoice->v[0], &offsets);
	if ((int)(offsets.currentOffset / AX_FRAME_SIZE) == pos)
		pos = ((offsets.currentOffset / AX_FRAME_SIZE) + (AX_FRAMES >> 1)) & (AX_FRAMES - 1);

	NativeMix(mixBuffer, AX_FRAME_SIZE, 48000, nullptr);
	const s16 *src = mixBuffer;
	s16 *dst_l = axBuffers[0][pos];
	s16 *dst_r = axBuffers[1][pos];
	for (int i = 0; i < AX_FRAME_SIZE; i++) {
		*dst_l++ = *src++;
		*dst_r++ = *src++;
	}
	DCStoreRangeNoSync(axBuffers[0][pos], AX_FRAME_SIZE * sizeof(s16));
	DCStoreRangeNoSync(axBuffers[1][pos], AX_FRAME_SIZE * sizeof(s16));
	pos = (pos + 1) & (AX_FRAMES - 1);
}

static void AudioInitHere() {
	AXInitParams initParams = { AX_INIT_RENDERER_48KHZ };
	AXInitWithParams(&initParams);

	AXMVoiceParams mVoiceParams = {};
	mVoiceParams.count = 2;
	AXAcquireMultiVoice(31, NULL, 0, &mVoiceParams, &mvoice);
	if (!mvoice || mvoice->channels != 2) {
		ERROR_LOG(Log::Audio, "AX: no stereo voice");
		return;
	}
	AXVoiceOffsets offsets[2];
	offsets[0].currentOffset = AX_FRAME_SIZE;
	offsets[0].loopOffset = 0;
	offsets[0].endOffset = (AX_FRAMES * AX_FRAME_SIZE) - 1;
	offsets[0].loopingEnabled = AX_VOICE_LOOP_ENABLED;
	offsets[0].dataType = AX_VOICE_FORMAT_LPCM16;
	offsets[0].data = axBuffers[0];
	offsets[1] = offsets[0];
	offsets[1].data = axBuffers[1];
	AXSetMultiVoiceOffsets(mvoice, offsets);
	AXSetMultiVoiceSrcType(mvoice, AX_VOICE_SRC_TYPE_NONE);
	AXSetMultiVoiceSrcRatio(mvoice, 1.0f);
	AXVoiceVeData ve = { 0x8000, 0 };
	AXSetMultiVoiceVe(mvoice, &ve);
	AXSetMultiVoiceDeviceMix(mvoice, AX_DEVICE_TYPE_DRC, 0, 0, 0x8000, 0);
	AXSetMultiVoiceDeviceMix(mvoice, AX_DEVICE_TYPE_TV, 0, 0, 0x8000, 0);

	AXRegisterFrameCallback(AXCallback);
	AXSetMultiVoiceState(mvoice, AX_VOICE_STATE_PLAYING);
}

// AX runs its frame callback (NativeMix here) on its interrupt thread, which the profiler found on core 1 (10% of the emulator's
// core). Initialising AX from a thread on core 2 is meant to put that thread there.
static int AudioInitThread(int, const char **) {
	AudioInitHere();
	return 0;
}

void WiiUAudio_Init() {
	const int core = 2;
	if (core == (int)OSGetCoreId()) {
		AudioInitHere();
		WIIU_LOG("audio: AX initialised on core %d (the main thread)\n", (int)OSGetCoreId());
		return;
	}
	static OSThread thread;
	static u8 __attribute__((aligned(16))) stack[16 * 1024];
	if (!OSCreateThread(&thread, (OSThreadEntryPointFn)AudioInitThread, 0, nullptr, stack + sizeof(stack), sizeof(stack), 16,
	                    (OSThreadAttributes)(1 << core))) {
		AudioInitHere();
		return;
	}
	OSResumeThread(&thread);
	int result;
	OSJoinThread(&thread, &result);
	WIIU_LOG("audio: AX initialised from a thread on core %d\n", core);
}

void WiiUAudio_Shutdown() {
	if (!mvoice)
		return;
	AXSetMultiVoiceState(mvoice, AX_VOICE_STATE_STOPPED);
	AXRegisterFrameCallback(NULL);
	AXFreeMultiVoice(mvoice);
	mvoice = nullptr;
	AXQuit();
}

