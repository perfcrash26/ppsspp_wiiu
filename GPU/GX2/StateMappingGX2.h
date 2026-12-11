#pragma once

// Wii U (GX2): the draw state computed by DrawEngineGX2::ApplyDrawState and set by ApplyDrawStateLate. GX2 state is
// plain registers, so unlike D3D11 there are no state object caches: the registers are filled directly.

#include <cstdint>

#include "Common/GPU/thin3d.h"
#include "WiiU/gx2/gx2_api.h"

struct GX2DynamicState {
	GX2BlendControlReg blend;
	GX2ColorControlReg colorControl;
	GX2TargetChannelMaskReg channelMask;
	GX2DepthStencilControlReg depthStencil;
	bool useBlendColor;
	uint32_t blendColor;
	bool useStencil;
	uint8_t stencilRef;
	uint8_t stencilCompareMask;
	uint8_t stencilWriteMask;
	GX2FrontFace frontFace;
	bool cullFront, cullBack;
	Draw::Viewport viewport;
	int scissorX, scissorY, scissorW, scissorH;
};
