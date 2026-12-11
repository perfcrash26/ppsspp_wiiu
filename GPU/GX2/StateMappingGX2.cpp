// Copyright (c) 2017- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// GX2 version of StateMappingD3D11.cpp: the same decisions, written straight into GX2 registers.

#include <algorithm>

#include "Common/Data/Convert/SmallDataConvert.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/GX2/DrawEngineGX2.h"
#include "GPU/GX2/StateMappingGX2.h"
#include "GPU/GX2/FramebufferManagerGX2.h"
#include "GPU/GX2/TextureCacheGX2.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

static const GX2BlendMode gx2BlendFactorLookup[(size_t)BlendFactor::COUNT] = {
	GX2_BLEND_MODE_ZERO,
	GX2_BLEND_MODE_ONE,
	GX2_BLEND_MODE_SRC_COLOR,
	GX2_BLEND_MODE_INV_SRC_COLOR,
	GX2_BLEND_MODE_DST_COLOR,
	GX2_BLEND_MODE_INV_DST_COLOR,
	GX2_BLEND_MODE_SRC_ALPHA,
	GX2_BLEND_MODE_INV_SRC_ALPHA,
	GX2_BLEND_MODE_DST_ALPHA,
	GX2_BLEND_MODE_INV_DST_ALPHA,
	GX2_BLEND_MODE_BLEND_FACTOR,
	GX2_BLEND_MODE_INV_BLEND_FACTOR,
	GX2_BLEND_MODE_BLEND_ALPHA,
	GX2_BLEND_MODE_INV_BLEND_ALPHA,
	GX2_BLEND_MODE_SRC1_COLOR,
	GX2_BLEND_MODE_INV_SRC1_COLOR,
	GX2_BLEND_MODE_SRC1_ALPHA,
	GX2_BLEND_MODE_INV_SRC1_ALPHA,
};

static const GX2BlendCombineMode gx2BlendEqLookup[(size_t)BlendEq::COUNT] = {
	GX2_BLEND_COMBINE_MODE_ADD,
	GX2_BLEND_COMBINE_MODE_SUB,
	GX2_BLEND_COMBINE_MODE_REV_SUB,
	GX2_BLEND_COMBINE_MODE_MIN,
	GX2_BLEND_COMBINE_MODE_MAX,
};

// PSP order: NEVER, ALWAYS, EQUAL, NOTEQUAL, LESS, LEQUAL, GREATER, GEQUAL
static const GX2CompareFunction compareOps[] = {
	GX2_COMPARE_FUNC_NEVER,
	GX2_COMPARE_FUNC_ALWAYS,
	GX2_COMPARE_FUNC_EQUAL,
	GX2_COMPARE_FUNC_NOT_EQUAL,
	GX2_COMPARE_FUNC_LESS,
	GX2_COMPARE_FUNC_LEQUAL,
	GX2_COMPARE_FUNC_GREATER,
	GX2_COMPARE_FUNC_GEQUAL,
};

// PSP order: KEEP, ZERO, REPLACE, INVERT, INCR (clamped), DECR (clamped)
static const GX2StencilFunction stencilOps[] = {
	GX2_STENCIL_FUNCTION_KEEP,
	GX2_STENCIL_FUNCTION_ZERO,
	GX2_STENCIL_FUNCTION_REPLACE,
	GX2_STENCIL_FUNCTION_INV,
	GX2_STENCIL_FUNCTION_INCR_CLAMP,
	GX2_STENCIL_FUNCTION_DECR_CLAMP,
	GX2_STENCIL_FUNCTION_KEEP,  // reserved
	GX2_STENCIL_FUNCTION_KEEP,  // reserved
};

// PSP GE_LOGIC_* order
static const GX2LogicOp logicOps[] = {
	GX2_LOGIC_OP_CLEAR,
	GX2_LOGIC_OP_AND,
	GX2_LOGIC_OP_REV_AND,
	GX2_LOGIC_OP_COPY,
	GX2_LOGIC_OP_INV_AND,
	GX2_LOGIC_OP_NOP,
	GX2_LOGIC_OP_XOR,
	GX2_LOGIC_OP_OR,
	GX2_LOGIC_OP_NOR,
	GX2_LOGIC_OP_EQUIV,
	GX2_LOGIC_OP_INV,
	GX2_LOGIC_OP_REV_OR,
	GX2_LOGIC_OP_INV_COPY,
	GX2_LOGIC_OP_INV_OR,
	GX2_LOGIC_OP_NOT_AND,
	GX2_LOGIC_OP_SET,
};

void DrawEngineGX2::ApplyDrawState(int prim) {
	if (!gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE)) {
		return;
	}

	// in this order: the depth-stencil state may override the blend registers (the Spongebob depth workaround)
	if (gstate_c.IsDirty(DIRTY_BLEND_STATE))
		ApplyBlendState();
	if (gstate_c.IsDirty(DIRTY_RASTER_STATE))
		ApplyRasterState(prim);
	if (gstate_c.IsDirty(DIRTY_DEPTHSTENCIL_STATE))
		ApplyDepthStencilState();
	if (gstate_c.IsDirty(DIRTY_VIEWPORTSCISSOR_STATE))
		ApplyViewportScissor();
}

void DrawEngineGX2::ApplyBlendState() {
	bool blendEnable = false, logicEnable = false;
	GX2LogicOp logicOp = GX2_LOGIC_OP_COPY;
	GX2BlendMode srcColor = GX2_BLEND_MODE_ONE, dstColor = GX2_BLEND_MODE_ZERO, srcAlpha = GX2_BLEND_MODE_ONE, dstAlpha = GX2_BLEND_MODE_ZERO;
	GX2BlendCombineMode opColor = GX2_BLEND_COMBINE_MODE_ADD, opAlpha = GX2_BLEND_COMBINE_MODE_ADD;
	uint32_t writeMask;
	if (gstate.isModeClear()) {
		dynState_.useBlendColor = false;
		bool alphaMask = gstate.isClearModeAlphaMask();
		bool colorMask = gstate.isClearModeColorMask();
		writeMask = (colorMask ? (1 | 2 | 4) : 0) | (alphaMask ? 8 : 0);
	} else {
		pipelineState_.Convert(draw_->GetShaderLanguageDesc().bitwiseOps, gstate_c.Use(GPU_USE_SHADER_BLENDING));
		GenericMaskState &maskState = pipelineState_.maskState;
		GenericBlendState &blendState = pipelineState_.blendState;

		if (pipelineState_.FramebufferRead()) {
			FBOTexState fboTexBindState = FBO_TEX_NONE;
			ApplyFramebufferRead(&fboTexBindState);
			ApplyStencilReplaceAndLogicOpIgnoreBlend(blendState.replaceAlphaWithStencil, blendState);
			if (fboTexBindState == FBO_TEX_COPY_BIND_TEX) {
				framebufferManager_->BindFramebufferAsColorTexture(1, framebufferManager_->GetCurrentRenderVFB(), BINDFBCOLOR_MAY_COPY | BINDFBCOLOR_UNCACHED, 0);
				fboTexBound_ = true;
				fboTexBindState = FBO_TEX_NONE;
				framebufferManager_->RebindFramebuffer("RebindFramebuffer - ApplyDrawState");
				dirtyRequiresRecheck_ |= DIRTY_BLEND_STATE;
				gstate_c.Dirty(DIRTY_BLEND_STATE);
			}
			dirtyRequiresRecheck_ |= DIRTY_FRAGMENTSHADER_STATE;
			gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
		} else if (fboTexBound_) {
			fboTexBound_ = false;
			dirtyRequiresRecheck_ |= DIRTY_FRAGMENTSHADER_STATE;
			gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
		}

		if (blendState.blendEnabled) {
			blendEnable = true;
			opColor = gx2BlendEqLookup[(size_t)blendState.eqColor];
			opAlpha = gx2BlendEqLookup[(size_t)blendState.eqAlpha];
			srcColor = gx2BlendFactorLookup[(size_t)blendState.srcColor];
			srcAlpha = gx2BlendFactorLookup[(size_t)blendState.srcAlpha];
			dstColor = gx2BlendFactorLookup[(size_t)blendState.dstColor];
			dstAlpha = gx2BlendFactorLookup[(size_t)blendState.dstAlpha];
			if (blendState.dirtyShaderBlendFixValues) {
				dirtyRequiresRecheck_ |= DIRTY_SHADERBLEND;
				gstate_c.Dirty(DIRTY_SHADERBLEND);
			}
			dynState_.useBlendColor = blendState.useBlendColor;
			if (blendState.useBlendColor)
				dynState_.blendColor = blendState.blendColor;
		} else {
			dynState_.useBlendColor = false;
		}

		if (gstate_c.Use(GPU_USE_LOGIC_OP) && gstate.isLogicOpEnabled() && gstate.getLogicOp() != GE_LOGIC_COPY) {
			blendEnable = false;  // Can't have both blend & logic op
			logicEnable = true;
			logicOp = logicOps[gstate.getLogicOp()];
		}
		writeMask = maskState.channelMask;
	}
	GX2InitBlendControlReg(&dynState_.blend, GX2_RENDER_TARGET_0, srcColor, dstColor, opColor, TRUE, srcAlpha, dstAlpha, opAlpha);
	GX2InitColorControlReg(&dynState_.colorControl, logicEnable ? logicOp : GX2_LOGIC_OP_COPY, blendEnable ? 0x01 : 0x00, FALSE, writeMask != 0);
	GX2InitTargetChannelMasksReg(&dynState_.channelMask, (GX2ChannelMask)writeMask, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
		(GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
}

void DrawEngineGX2::ApplyRasterState(int prim) {
	bool wantCull = !gstate.isModeClear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate.isCullEnabled();
	dynState_.frontFace = GX2_FRONT_FACE_CCW;
	dynState_.cullBack = wantCull && !gstate.getCullMode();
	dynState_.cullFront = wantCull && gstate.getCullMode();
}

void DrawEngineGX2::ApplyDepthStencilState() {
	GenericStencilFuncState stencilState;
	ConvertStencilFuncState(stencilState);

	bool depthTest = false, depthWrite = false, stencilTest = false;
	GX2CompareFunction depthFunc = GX2_COMPARE_FUNC_ALWAYS, stencilFunc = GX2_COMPARE_FUNC_ALWAYS;
	GX2StencilFunction sPass = GX2_STENCIL_FUNCTION_KEEP, sFail = GX2_STENCIL_FUNCTION_KEEP, zFail = GX2_STENCIL_FUNCTION_KEEP;
	dynState_.stencilCompareMask = 0xFF;
	dynState_.stencilWriteMask = 0xFF;

	if (gstate.isModeClear()) {
		depthTest = true;
		depthFunc = GX2_COMPARE_FUNC_ALWAYS;
		depthWrite = gstate.isClearModeDepthMask();
		if (gstate.isClearModeAlphaMask()) {
			stencilTest = true;
			stencilFunc = GX2_COMPARE_FUNC_ALWAYS;
			sPass = sFail = zFail = GX2_STENCIL_FUNCTION_REPLACE;
			dynState_.useStencil = true;
			dynState_.stencilRef = 0xFF;
			dynState_.stencilWriteMask = stencilState.writeMask;
		} else {
			dynState_.useStencil = false;
		}
	} else {
		if (!IsDepthTestEffectivelyDisabled()) {
			depthTest = true;
			depthFunc = compareOps[gstate.getDepthTestFunction()];
			depthWrite = gstate.isDepthWriteEnabled();
			UpdateEverUsedEqualDepth(gstate.getDepthTestFunction());
		}
		if (stencilState.enabled) {
			stencilTest = true;
			stencilFunc = compareOps[stencilState.testFunc];
			sPass = stencilOps[stencilState.zPass];
			sFail = stencilOps[stencilState.sFail];
			zFail = stencilOps[stencilState.zFail];
			dynState_.stencilCompareMask = stencilState.testMask;
			dynState_.stencilWriteMask = stencilState.writeMask;
			dynState_.useStencil = true;
			dynState_.stencilRef = stencilState.testRef;
			if (SpongebobDepthInverseConditions(stencilState)) {
				GX2InitBlendControlReg(&dynState_.blend, GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ZERO, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
					TRUE, GX2_BLEND_MODE_ZERO, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
				GX2InitColorControlReg(&dynState_.colorControl, GX2_LOGIC_OP_COPY, 0x01, FALSE, TRUE);
				GX2InitTargetChannelMasksReg(&dynState_.channelMask, (GX2ChannelMask)8, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
					(GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
				depthFunc = GX2_COMPARE_FUNC_LESS;  // Inverse of GREATER_EQUAL
				stencilFunc = GX2_COMPARE_FUNC_ALWAYS;
				sPass = GX2_STENCIL_FUNCTION_ZERO;
				sFail = GX2_STENCIL_FUNCTION_ZERO;
				zFail = GX2_STENCIL_FUNCTION_KEEP;
				dirtyRequiresRecheck_ |= DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE;
				gstate_c.Dirty(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
			}
		} else {
			dynState_.useStencil = false;
		}
	}
	GX2InitDepthStencilControlReg(&dynState_.depthStencil, depthTest, depthWrite, depthFunc, stencilTest, stencilTest,
		stencilFunc, sPass, zFail, sFail, stencilFunc, sPass, zFail, sFail);
}

void DrawEngineGX2::ApplyViewportScissor() {
	const bool useBufferedRendering = framebufferManager_->UseBufferedRendering();
	ViewportAndScissor vpAndScissor;
	ConvertViewportAndScissor(
		framebufferManager_->GetDisplayLayoutConfigCopy(),
		useBufferedRendering,
		framebufferManager_->GetRenderWidth(), framebufferManager_->GetRenderHeight(),
		framebufferManager_->GetTargetBufferWidth(), framebufferManager_->GetTargetBufferHeight(),
		vpAndScissor);
	UpdateCachedViewportState(vpAndScissor);

	Draw::Viewport &vp = dynState_.viewport;
	vp.TopLeftX = vpAndScissor.viewportX;
	vp.TopLeftY = vpAndScissor.viewportY;
	vp.Width = vpAndScissor.viewportW;
	vp.Height = vpAndScissor.viewportH;
	vp.MinDepth = std::max(0.0f, vpAndScissor.depthRangeMin);
	vp.MaxDepth = std::min(1.0f, vpAndScissor.depthRangeMax);
	dynState_.scissorX = vpAndScissor.scissorX;
	dynState_.scissorY = vpAndScissor.scissorY;
	dynState_.scissorW = std::max(0, vpAndScissor.scissorW);
	dynState_.scissorH = std::max(0, vpAndScissor.scissorH);
}

void DrawEngineGX2::ApplyDrawStateLate(bool applyStencilRef, uint8_t stencilRef) {
	if (gstate_c.IsDirty(DIRTY_VIEWPORTSCISSOR_STATE)) {
		draw_->SetViewport(dynState_.viewport);
		draw_->SetScissorRect(dynState_.scissorX, dynState_.scissorY, dynState_.scissorW, dynState_.scissorH);
	}
	if (gstate_c.IsDirty(DIRTY_RASTER_STATE)) {
		GX2SetCullOnlyControl(dynState_.frontFace, dynState_.cullFront, dynState_.cullBack);
	}
	if (gstate_c.IsDirty(DIRTY_BLEND_STATE)) {
		GX2SetBlendControlReg(&dynState_.blend);
		GX2SetColorControlReg(&dynState_.colorControl);
		GX2SetTargetChannelMasksReg(&dynState_.channelMask);
		if (dynState_.useBlendColor) {
			float c[4];
			Uint8x4ToFloat4(c, dynState_.blendColor);
			GX2SetBlendConstantColor(c[0], c[1], c[2], c[3]);
		}
	}
	if (gstate_c.IsDirty(DIRTY_DEPTHSTENCIL_STATE) || applyStencilRef) {
		// every hardware-transform flush comes here with applyStencilRef, so both records
		// went out per draw (GoW: ~1600 + ~1600 of ~13600 GX2 records/frame). Skip them when they repeat the last
		// ones sent; a GX2 clear/copy or a thin3d bind (g_wiiuThin3dBindGen) changes the state behind our back.
		const uint8_t ref = applyStencilRef ? stencilRef : dynState_.stencilRef;
		const bool same = lastDsGen_ == g_wiiuThin3dBindGen &&
		                  !memcmp(&lastDs_, &dynState_.depthStencil, sizeof(lastDs_)) && lastStencilCmp_ == dynState_.stencilCompareMask &&
		                  lastStencilWrite_ == dynState_.stencilWriteMask && lastStencilRef_ == ref;
		if (!same) {
			GX2SetDepthStencilControlReg(&dynState_.depthStencil);
			GX2SetStencilMask(dynState_.stencilCompareMask, dynState_.stencilWriteMask, ref, dynState_.stencilCompareMask, dynState_.stencilWriteMask, ref);
			lastDs_ = dynState_.depthStencil;
			lastStencilCmp_ = dynState_.stencilCompareMask;
			lastStencilWrite_ = dynState_.stencilWriteMask;
			lastStencilRef_ = ref;
			lastDsGen_ = g_wiiuThin3dBindGen;
		}
	}
	gstate_c.Clean(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_BLEND_STATE);
	gstate_c.Dirty(dirtyRequiresRecheck_);
	dirtyRequiresRecheck_ = 0;
}
