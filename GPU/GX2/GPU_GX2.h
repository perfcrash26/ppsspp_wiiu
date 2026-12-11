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

// Wii U (GX2) GPU backend, modeled on GPU_D3D11.

#pragma once

#include <string>
#include <vector>

#include "GPU/GPUCommonHW.h"
#include "GPU/GX2/DrawEngineGX2.h"
#include "GPU/Common/VertexDecoderCommon.h"

class FramebufferManagerGX2;
class ShaderManagerGX2;
class TextureCacheGX2;

class GPU_GX2 : public GPUCommonHW {
public:
	GPU_GX2(GraphicsContext *gfxCtx, Draw::DrawContext *draw);
	~GPU_GX2();

	u32 CheckGPUFeatures() const override;

	void GetStats(char *buffer, size_t bufsize) override;
	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;

protected:
	void FinishDeferred() override;

private:
	void BeginHostFrame(const DisplayLayoutConfig &config) override;

	FramebufferManagerGX2 *framebufferManagerGX2_;
	TextureCacheGX2 *textureCacheGX2_;
	DrawEngineGX2 drawEngine_;
	ShaderManagerGX2 *shaderManagerGX2_;
};
