// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Wii U (GX2) draw engine, modeled on DrawEngineD3D11.

#pragma once

#include "Common/Data/Collections/Hashmaps.h"
#include "GPU/GPUState.h"
#include "GPU/Common/GPUDebugInterface.h"
#include "GPU/Common/IndexGenerator.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/GX2/GpuFrameRing.h"
#include "GPU/GX2/StateMappingGX2.h"
#include "GPU/GX2/VertexReuseGX2.h"
#include "WiiU/gx2/gx2_api.h"

class GX2VertexShaderObject;
class GX2FragmentShader;
class ShaderManagerGX2;
class TextureCacheGX2;
class FramebufferManagerGX2;
struct SoftwareTransformResult;

// GLSL_VULKAN vertex inputs, as GX2 attribute locations (DrawEngineGX2.cpp, GpuFetchGX2.cpp) (GPU/Common/ShaderCommon.h PspAttributeLocation)
enum {
	LOC_POSITION = 0,
	LOC_TEXCOORD = 1,
	LOC_NORMAL = 2,
	LOC_W1 = 3,
	LOC_W2 = 4,
	LOC_COLOR0 = 5,
	LOC_COLOR1 = 6,
};

class DrawEngineGX2 : public DrawEngineCommon {
public:
	explicit DrawEngineGX2(Draw::DrawContext *draw);
	~DrawEngineGX2();

	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;

	void SetShaderManager(ShaderManagerGX2 *shaderManager) { shaderManager_ = shaderManager; }
	void SetTextureCache(TextureCacheGX2 *textureCache) { textureCache_ = textureCache; }
	void SetFramebufferManager(FramebufferManagerGX2 *fbManager) { framebufferManager_ = fbManager; }

	void InitDeviceObjects();
	void DestroyDeviceObjects();

	void BeginFrame() override;
	void Flush() override;
	void FinishDeferred() { DecodeVerts(dec_, decoded_); }
	void NotifyConfigChanged() override;
	void ClearInputLayoutMap();

private:
	void Invalidate(InvalidationCallbackFlags flags);
	void ApplyDrawState(int prim);
	void ApplyBlendState();
	void ApplyRasterState(int prim);
	void ApplyDepthStencilState();
	void ApplyViewportScissor();
	void ApplyDrawStateLate(bool applyStencilRef, uint8_t stencilRef);
	GX2FetchShader *SetupFetchShaderForDraw(GX2VertexShaderObject *vshader, const DecVtxFormat &decFmt);
	GX2FetchShader *TransformedFetchShader();
	void *PushVerts(const void *data, size_t size);
	u8 *PushRawVerts(const u8 *src, size_t n);  // GPU fetch's copy into the ring, with vertex reuse
	u8 *MirrorPush(const u8 *src, size_t n);    // served from a block-transfer destination's ring copy (null: not served)
	uint64_t CopyIntoRing(u8 *dst, const u8 *src, size_t n, size_t minEngine);  // engine fence or 0 (CPU copy)
	void *PushInds(const void *data, size_t size);
	// Room for up to `size` bytes in the vertex ring, its lines claimed; CommitVerts then keeps the `used` bytes.
	u8 *ReserveVerts(size_t size);
	void CommitVerts(u8 *dst, size_t used);

	Draw::DrawContext *draw_;

	DenseHashMap<u32, GX2FetchShader *> fetchShaderMap_;  // by DecVtxFormat id
	// GPU-side vertex fetch: the GPU reads the PSP vertex data directly for formats whose PSP layout
	// GX2 can fetch as is, and the CPU decode is skipped
	struct GpuFetchPlan {
		void *buffer;   // 256-byte-aligned address handed to GX2 (heap alias of the PSP data on the console)
		u32 bytes;      // covered by the attribute buffer, from `buffer`
		u32 stride;     // the PSP vertex size
		u32 delta;      // bytes from `buffer` to the first vertex (added to the fetch shader's offsets)
		float uvFactor; // normalisation of the fetched UVs relative to the decoder's (0: no UVs)
		UVScale uv;
		bool col4444;   // 4444 colour fetched as two bytes (VS_BIT_RAW_COL4444)
	};
	bool PlanGpuFetch(GpuFetchPlan *plan);
	// Flush, by path
	bool SetTextureIfDirty();
	void UpdateVertexFullAlpha();
	void UpdateRawFetchState(bool gpuFetch, const GpuFetchPlan &gf);
	bool FlushHardware(GEPrimitiveType prim, bool textureNeedsApply);
	struct HwDrawBuffers {
		GX2FetchShader *fetchShader = nullptr;
		void *aPtr = nullptr;
		u32 aSize = 0, aStride = 0;
	};
	void IssueHardwareDraw(GEPrimitiveType prim, GX2VertexShaderObject *vshader, GX2FragmentShader *fshader, const HwDrawBuffers &b,
	                       int vertexCount, bool useElements);
	void FlushSoftware(GEPrimitiveType prim, bool textureNeedsApply);
	void IssueSoftwareDraw(GEPrimitiveType prim, const VertexDecoder *swDec, const SoftwareTransformResult &result, u16 *inds);
	void ApplySoftwareClear(const SoftwareTransformResult &result);
	GX2FetchShader *PspFetchShader(u32 vtype, u32 delta);
	DenseHashMap<u32, GX2FetchShader *> pspFetchMap_;
	float lastRawUvFactor_ = 0.0f;
	// the depth-stencil / stencil mask records last sent (valid while lastDsGen_ == g_wiiuThin3dBindGen)
	GX2DepthStencilControlReg lastDs_{};
	uint8_t lastStencilCmp_ = 0, lastStencilWrite_ = 0, lastStencilRef_ = 0;
	uint32_t lastDsGen_ = ~0u;
	bool lastRawCol4444_ = false;
	UVScale lastRawUv_{};
	GX2FetchShader *transformedFetchShader_ = nullptr;

	ShaderManagerGX2 *shaderManager_ = nullptr;
	TextureCacheGX2 *textureCache_ = nullptr;
	FramebufferManagerGX2 *framebufferManager_ = nullptr;

	// per-frame rings (the GPU reads them when it executes the draws; reset after the swap's GX2DrawDone)
	GpuFrameRing vertRing_, indRing_;
	VertexReuseGX2 reuse_;  // GPU fetch's vertex copies

	GX2DynamicState dynState_{};
	int lastRenderStepId_ = -1;
};
