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

#include <algorithm>
#include <cstring>

#include "GPU/ge_constants.h"
#include "GPU/GPUState.h"
#include "GPU/GPUDefinitions.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/GX2/TextureCacheGX2.h"
#include "GPU/GX2/FramebufferManagerGX2.h"
#include "GPU/Vulkan/DrawEngineVulkan.h"  // DRAW_BINDING_*
#include "Core/Config.h"
#include "ext/xxhash.h"
#include "WiiU/WiiUHeaps.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

// Component order of decoded 8888 textures in memory: R, G, B, A bytes, as in PSP memory. 8888 texels and palettes
// are copied as they are, and the 16-bit to 8888 converters (ColorConv.cpp) write bytes.
static const u32 kTex8888CompSel = GX2_COMP_SEL(_r, _g, _b, _a);

GX2Sampler *SamplerCacheGX2::GetOrCreateSampler(const SamplerCacheKey &key) {
	auto iter = cache_.find(key);
	if (iter != cache_.end())
		return iter->second;
	GX2Sampler *s = new GX2Sampler();
	const GX2TexClampMode cs = key.sClamp ? GX2_TEX_CLAMP_MODE_CLAMP : GX2_TEX_CLAMP_MODE_WRAP;
	const GX2TexClampMode ct = key.tClamp ? GX2_TEX_CLAMP_MODE_CLAMP : GX2_TEX_CLAMP_MODE_WRAP;
	GX2InitSampler(s, cs, key.magFilt ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT);
	GX2InitSamplerClamping(s, cs, ct, cs);
	GX2InitSamplerXYFilter(s, key.magFilt ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT,
		key.minFilt ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT, GX2_TEX_ANISO_RATIO_NONE);
	GX2InitSamplerZMFilter(s, GX2_TEX_Z_FILTER_MODE_POINT, key.mipFilt ? GX2_TEX_MIP_FILTER_MODE_LINEAR : GX2_TEX_MIP_FILTER_MODE_POINT);
	GX2InitSamplerLOD(s, key.minLevel / 256.0f, key.maxLevel / 256.0f, key.lodBias / 256.0f);
	GX2InitSamplerBorderType(s, GX2_TEX_BORDER_TYPE_WHITE);
	cache_[key] = s;
	return s;
}

void SamplerCacheGX2::Destroy() {
	for (auto &it : cache_)
		delete it.second;
	cache_.clear();
}

TextureCacheGX2::TextureCacheGX2(Draw::DrawContext *draw, Draw2D *draw2D) : TextureCacheCommon(draw, draw2D) {
	GX2InitSampler(&samplerPoint2DClamp_, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_POINT);
	GX2InitSampler(&samplerLinear2DClamp_, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);
}

TextureCacheGX2::~TextureCacheGX2() {
	Clear(true);
	samplerCache_.Destroy();
}

void TextureCacheGX2::DeviceLost() {
	Clear(false);
	samplerCache_.Destroy();
	lastBoundTexture_ = nullptr;
	draw_ = nullptr;
}

void TextureCacheGX2::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
}

void TextureCacheGX2::SetFramebufferManager(FramebufferManagerGX2 *fbManager) {
	framebufferManager_ = fbManager;
}

void TextureCacheGX2::ReleaseTexture(TexCacheEntry *entry, bool delete_them) {
	GX2Texture *t = GX2Tex(entry);
	if (t) {
		if (lastBoundTexture_ == t)
			lastBoundTexture_ = nullptr;
		MEM2_free(t->surface.image);
		delete t;
		entry->texturePtr = nullptr;
	}
}

void TextureCacheGX2::ForgetLastTexture() {
	lastBoundTexture_ = nullptr;
}

void TextureCacheGX2::UpdateCurrentClut(GEPaletteFormat clutFormat, u32 clutBase, bool clutIndexIsSimple) {
	const u32 clutBaseBytes = clutBase * (clutFormat == GE_CMODE_32BIT_ABGR8888 ? sizeof(u32) : sizeof(u16));
	const u32 clutExtendedBytes = std::min(clutTotalBytes_ + clutBaseBytes, clutMaxBytes_);
	if (replacer_.Enabled())
		clutHash_ = XXH32((const char *)clutBufRaw_, clutExtendedBytes, 0xC0108888);
	else
		clutHash_ = XXH3_64bits((const char *)clutBufRaw_, clutExtendedBytes) & 0xFFFFFFFF;
	clutBuf_ = clutBufRaw_;

	clutAlphaLinear_ = false;
	clutAlphaLinearColor_ = 0;
	if (clutFormat == GE_CMODE_16BIT_ABGR4444 && clutIndexIsSimple) {
		const u16_le *clut = GetCurrentClut<u16_le>();
		clutAlphaLinear_ = true;
		clutAlphaLinearColor_ = clut[15] & 0x0FFF;
		for (int i = 0; i < 16; ++i) {
			u16 step = clutAlphaLinearColor_ | (i << 12);
			if (clut[i] != step) {
				clutAlphaLinear_ = false;
				break;
			}
		}
	}
	clutLastFormat_ = gstate.clutformat;
}

void TextureCacheGX2::BindTexture(TexCacheEntry *entry) {
	if (!entry)
		return;
	GX2Texture *t = GX2Tex(entry);
	if (t && t != lastBoundTexture_) {
		GX2SetPixelTexture(t, DRAW_BINDING_TEXTURE);
		lastBoundTexture_ = t;
	}
	int maxLevel = (entry->status & TexCacheEntry::STATUS_NO_MIPS) ? 0 : entry->maxLevel;
	SamplerCacheKey samplerKey = GetSamplingParams(maxLevel, entry);
	GX2SetPixelSampler(samplerCache_.GetOrCreateSampler(samplerKey), DRAW_BINDING_TEXTURE);
	gstate_c.SetUseShaderDepal(ShaderDepalMode::OFF);
}

void TextureCacheGX2::ApplySamplingParams(const SamplerCacheKey &key) {
	GX2SetPixelSampler(samplerCache_.GetOrCreateSampler(key), DRAW_BINDING_TEXTURE);
}

void TextureCacheGX2::Unbind() {
	ForgetLastTexture();
}

void TextureCacheGX2::BindAsClutTexture(Draw::Texture *tex, bool smooth) {
	draw_->BindTexture(DRAW_BINDING_DEPAL_TEXTURE, tex);
	GX2SetPixelSampler(smooth ? &samplerLinear2DClamp_ : &samplerPoint2DClamp_, DRAW_BINDING_DEPAL_TEXTURE);
}

void TextureCacheGX2::BuildTexture(TexCacheEntry *const entry) {
	BuildTexturePlan plan;
	if (!PrepareBuildTexture(plan, entry))
		return;

	// RGBA8888 for everything (and CLUT8 as R8 when the plan decodes to a palette index texture)
	Draw::DataFormat texFmt = plan.decodeToClut8 ? Draw::DataFormat::R8_UNORM : Draw::DataFormat::R8G8B8A8_UNORM;
	const int bpp = plan.decodeToClut8 ? 1 : 4;

	int tw, th;
	plan.GetMipSize(0, &tw, &th);
	tw = std::min(tw, 8192);
	th = std::min(th, 8192);

	GX2Texture *t = new GX2Texture();
	t->surface.width = tw;
	t->surface.height = th;
	t->surface.depth = 1;
	t->surface.mipLevels = 1;
	t->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	t->surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	t->surface.use = GX2_SURFACE_USE_TEXTURE;
	t->surface.format = plan.decodeToClut8 ? GX2_SURFACE_FORMAT_UNORM_R8 : GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
	t->compMap = plan.decodeToClut8 ? GX2_COMP_SEL(_r, _0, _0, _1) : kTex8888CompSel;
	t->viewNumSlices = 1;
	t->viewNumMips = 1;
	GX2CalcSurfaceSizeAndAlignment(&t->surface);
	GX2InitTextureRegs(t);
	t->surface.image = MEM2_alloc(t->surface.imageSize, t->surface.alignment);
	if (!t->surface.image) {
		ERROR_LOG(Log::G3D, "GX2: out of MEM2 for a %dx%d texture", tw, th);
		delete t;
		return;
	}

	// level 0 only for now (no mips, first layer of 3D textures)
	const int stride = t->surface.pitch * bpp;
	LoadTextureLevel(*entry, (uint8_t *)t->surface.image, t->surface.imageSize, stride, plan, plan.baseLevelSrc, texFmt, TexDecodeFlags{});
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, t->surface.image, t->surface.imageSize);

	entry->texturePtr = t;
	entry->status |= TexCacheEntry::STATUS_NO_MIPS;
	if (plan.doReplace)
		entry->SetAlphaStatus(TexCacheEntry::TexStatus(plan.replaced->AlphaStatus()));
}

bool TextureCacheGX2::GetCurrentTextureDebug(GPUDebugBuffer &buffer, int level, bool *isFramebuffer) {
	return false;  // TODO
}

void *TextureCacheGX2::GetNativeTextureView(const TexCacheEntry *entry, bool flat) const {
	return (void *)GX2Tex(entry);
}
