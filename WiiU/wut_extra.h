#pragma once
// System functions this build uses that libwut links against but its headers don't declare.
#include <stdint.h>
#include <wut_types.h>
#include <sndcore2/voice.h>
#include <sndcore2/device.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AX_FRAME_SIZE 144  // samples per channel in one 3 ms AX frame at 48 kHz

typedef struct AXMVoice {
	BOOL running;
	uint32_t channels;
	AXVoice *v[];
} AXMVoice;

typedef struct AXMVoiceParams {
	uint16_t unknown0_[0x25];
	uint16_t count;
	uint16_t unknown1_[0xA];
} AXMVoiceParams;

void AXAcquireMultiVoice(uint32_t prio, void *cb, uint32_t cbarg, void *setup, AXMVoice **mvoice);
void AXSetMultiVoiceDeviceMix(AXMVoice *mvoice, AXDeviceType type, uint32_t id, uint32_t bus, uint16_t vol, int16_t delta);
void AXSetMultiVoiceOffsets(AXMVoice *mvoice, AXVoiceOffsets *offsets);
void AXSetMultiVoiceState(AXMVoice *mvoice, AXVoiceState state);
void AXSetMultiVoiceVe(AXMVoice *mvoice, AXVoiceVeData *veData);
void AXSetMultiVoiceSrcType(AXMVoice *mvoice, AXVoiceSrcType type);
void AXSetMultiVoiceSrcRatio(AXMVoice *mvoice, float ratio);
void AXFreeMultiVoice(AXMVoice *mvoice);

void PPCSetFpIEEEMode(void);

#ifdef __cplusplus
}
#endif
