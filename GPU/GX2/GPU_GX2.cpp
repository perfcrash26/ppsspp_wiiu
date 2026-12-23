// Copyright (c) 2015- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#include "Common/Log.h"
#include "Common/GraphicsContext.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/GX2/GPU_GX2.h"
#include "GPU/GX2/ShaderManagerGX2.h"
#include "GPU/GX2/FramebufferManagerGX2.h"
#include "GPU/GX2/DrawEngineGX2.h"
#include "GPU/GX2/TextureCacheGX2.h"

GPU_GX2::GPU_GX2(GraphicsContext *gfxCtx, Draw::DrawContext *draw)
	: GPUCommonHW(gfxCtx, draw), drawEngine_(draw) {
	shaderManagerGX2_ = new ShaderManagerGX2(draw);
	framebufferManagerGX2_ = new FramebufferManagerGX2(draw);
	framebufferManager_ = framebufferManagerGX2_;
	textureCacheGX2_ = new TextureCacheGX2(draw, framebufferManager_->GetDraw2D());
	textureCache_ = textureCacheGX2_;
	drawEngineCommon_ = &drawEngine_;
	shaderManager_ = shaderManagerGX2_;
	drawEngine_.SetGPUCommon(this);
	drawEngine_.SetShaderManager(shaderManagerGX2_);
	drawEngine_.SetTextureCache(textureCacheGX2_);
	drawEngine_.SetFramebufferManager(framebufferManagerGX2_);
	drawEngine_.Init();
	framebufferManagerGX2_->SetTextureCache(textureCacheGX2_);
	framebufferManagerGX2_->SetShaderManager(shaderManagerGX2_);
	framebufferManagerGX2_->SetDrawEngine(&drawEngine_);
	framebufferManagerGX2_->Init(msaaLevel_);
	textureCacheGX2_->SetFramebufferManager(framebufferManagerGX2_);
	textureCacheGX2_->SetShaderManager(shaderManagerGX2_);

	if ((int *)&gstate.transferstart - (int *)&gstate != 0xEA) {
		ERROR_LOG(Log::G3D, "gstate has drifted out of sync!");
	}

	UpdateCmdInfo();
	gstate_c.SetUseFlags(CheckGPUFeatures());
	BuildReportingInfo();
	textureCache_->NotifyConfigChanged();
}

GPU_GX2::~GPU_GX2() {
}

u32 GPU_GX2::CheckGPUFeatures() const {
	u32 features = GPUCommonHW::CheckGPUFeatures();

	// Like D3D11: the API has no inverse Z, so the depth range is not used as the viewport transform.
	features |= GPU_USE_ACCURATE_DEPTH;
	features |= GPU_USE_TEXTURE_FLOAT;
	features |= GPU_USE_TEXTURE_LOD_CONTROL;
	// First version: textures are always RGBA8888 (TextureCacheGX2), no dual-source blending (CafeGLSL). No hardware
	// tessellation either (DrawEngineGX2 has no tessellation data transfer).
	features &= ~(GPU_USE_16BIT_FORMATS | GPU_USE_DUALSOURCE_BLEND);
	// No shader blending either: without dual-source blending, alpha-writing blends (all of PPGe's dialogs) took the
	// framebuffer-read path, a render target copy per draw, which drew the dialogs black here and would be slow on
	// the console anyway. The fixed-function approximations are what the earlier Wii U build (2018-2020) always used.
	features &= ~GPU_USE_SHADER_BLENDING;

	return CheckGPUFeaturesLate(features);
}

void GPU_GX2::DeviceLost() {
	draw_->Invalidate(InvalidationFlags::CACHED_RENDER_STATE);
	shaderManager_->ClearShaders();
	drawEngine_.ClearInputLayoutMap();
	GPUCommonHW::DeviceLost();
}

void GPU_GX2::DeviceRestore(Draw::DrawContext *draw) {
	GPUCommonHW::DeviceRestore(draw);
}

void GPU_GX2::BeginHostFrame(const DisplayLayoutConfig &config) {
	GPUCommonHW::BeginHostFrame(config);

	textureCache_->StartFrame();
	drawEngine_.BeginFrame();

	shaderManager_->DirtyLastShader();

	framebufferManager_->BeginFrame(config);
	gstate_c.Dirty(DIRTY_PROJTHROUGHMATRIX);

	if (gstate_c.useFlagsChanged) {
		WARN_LOG(Log::G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		shaderManager_->ClearShaders();
		framebufferManager_->ClearAllDepthBuffers();
		drawEngine_.ClearInputLayoutMap();
		gstate_c.useFlagsChanged = false;
	}
}

void GPU_GX2::FinishDeferred() {
	drawEngine_.FinishDeferred();
}

void GPU_GX2::GetStats(char *buffer, size_t bufsize) {
	size_t offset = FormatGPUStatsCommon(buffer, bufsize);
	buffer += offset;
	bufsize -= offset;
	if ((int)bufsize < 0)
		return;
	snprintf(buffer, bufsize, "Vertex, Fragment shaders loaded: %d, %d\n",
		shaderManagerGX2_->GetNumVertexShaders(), shaderManagerGX2_->GetNumFragmentShaders());
}
