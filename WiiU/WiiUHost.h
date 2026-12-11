#pragma once
// Wii U platform input and audio for the PPSSPP app.
// Input: the GamePad, read from a VPAD sampling callback, reported as an XInput pad (DEVICE_ID_XINPUT_0) so the
// stock XInput default mapping applies; the touch screen as touches.
// Audio: one AX stereo multi-voice looping over two AX frames, refilled from NativeMix in the AX frame callback.

void WiiUInput_Init();
void WiiUInput_Shutdown();

void WiiUAudio_Init();
void WiiUAudio_Shutdown();

void WiiU_RequestQuit();  // WiiUMain.cpp: leave the main loop and exit through ProcUI
