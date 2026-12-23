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

// Wii U (GX2) texture cache, modeled on TextureCacheD3D11. First version: every texture is decoded to RGBA8888 with
// one mip level (as in the earlier Wii U build (2018-2020)); GX2Texture objects live in entry->texturePtr (and textureView).

#pragma once

#include <map>

#include "GPU/GPU.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "WiiU/gx2/gx2_api.h"

struct VirtualFramebuffer;
class FramebufferManagerGX2;
class ShaderManagerGX2;

class SamplerCacheGX2 {
public:
	~SamplerCacheGX2() { Destroy(); }
	GX2Sampler *GetOrCreateSampler(const SamplerCacheKey &key);
	void Destroy();

private:
	std::map<SamplerCacheKey, GX2Sampler *> cache_;
};

class TextureCacheGX2 : public TextureCacheCommon {
public:
	TextureCacheGX2(Draw::DrawContext *draw, Draw2D *draw2D);
	~TextureCacheGX2();

	void SetFramebufferManager(FramebufferManagerGX2 *fbManager);

	void ForgetLastTexture() override;
	bool GetCurrentTextureDebug(GPUDebugBuffer &buffer, int level, bool *isFramebuffer) override;

	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;

protected:
	void BindTexture(TexCacheEntry *entry) override;
	void Unbind() override;
	void ReleaseTexture(TexCacheEntry *entry, bool delete_them) override;
	void BindAsClutTexture(Draw::Texture *tex, bool smooth) override;
	void ApplySamplingParams(const SamplerCacheKey &key) override;
	void *GetNativeTextureView(const TexCacheEntry *entry, bool flat) const override;

private:
	void UpdateCurrentClut(GEPaletteFormat clutFormat, u32 clutBase, bool clutIndexIsSimple) override;
	void BuildTexture(TexCacheEntry *const entry) override;

	static GX2Texture *GX2Tex(const TexCacheEntry *entry) { return (GX2Texture *)entry->texturePtr; }

	SamplerCacheGX2 samplerCache_;
	GX2Texture *lastBoundTexture_ = nullptr;
	GX2Sampler samplerPoint2DClamp_{};
	GX2Sampler samplerLinear2DClamp_{};
};
