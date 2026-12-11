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

#include <algorithm>
#include <cstring>
#include <coreinit/cache.h>


#include "Common/Log.h"
#include "Common/Profiler/Profiler.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/GX2/FramebufferManagerGX2.h"
#include "GPU/GX2/TextureCacheGX2.h"
#include "GPU/GX2/DrawEngineGX2.h"
#include "GPU/GX2/ShaderManagerGX2.h"
#include "WiiU/WiiUHeaps.h"
#include "WiiU/WiiUCopy.h"
#include "Core/MemMap.h"
#include "WiiU/WiiUMemArena.h"
#include "WiiU/WiiUGeWrites.h"
#include "WiiU/WiiUDmaCopy.h"
#include "WiiU/WiiUDmaTrust.h"
#include <dmae/sync.h>
namespace GeFront { bool OnWorker(); }  // GPU/GeFrontend.h
// GPU fetch: the GPU decodes the PSP's vertex bytes (copied raw into the vertex ring) in its fetch shader. Only on the
// GE worker thread (inline, the decode isn't on the critical path).
static bool UseGpuFetch() {
	return GeFront::OnWorker();
}
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

// Points, lines and rectangles are expanded to triangles; fans are converted by the index generator.
static const GX2PrimitiveMode gx2prim[8] = {
	GX2_PRIMITIVE_MODE_TRIANGLES,
	GX2_PRIMITIVE_MODE_TRIANGLES,
	GX2_PRIMITIVE_MODE_TRIANGLES,
	GX2_PRIMITIVE_MODE_TRIANGLES,
	GX2_PRIMITIVE_MODE_TRIANGLE_STRIP,
	GX2_PRIMITIVE_MODE_TRIANGLES,
	GX2_PRIMITIVE_MODE_TRIANGLES,
	GX2_PRIMITIVE_MODE_TRIANGLES,
};

enum {
	VERTEX_RING_SIZE = 1024 * 1024 * 16,  // both frame halves (GpuFrameRing.h)
	INDEX_RING_SIZE = 1024 * 1024 * 4,
};

// Decoded vertex formats as GX2 attribute streams. The vertex data is written by this big-endian CPU: 16- and 32-bit
// components are native and get swapped, 8-bit components are bytes in memory order (colors R, G, B, A) and don't.
struct DeclTypeInfo {
	u32 mask;
	GX2EndianSwapMode endianSwap;
	GX2AttribFormat format;
};

static const DeclTypeInfo VComp[] = {
	{ GX2_COMP_SEL(_0, _0, _0, _0), GX2_ENDIAN_SWAP_DEFAULT, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32 }, // DEC_NONE,
	{ GX2_COMP_SEL(_x, _0, _0, _1), GX2_ENDIAN_SWAP_DEFAULT, GX2_ATTRIB_FORMAT_FLOAT_32 },          // DEC_FLOAT_1,
	{ GX2_COMP_SEL(_x, _y, _0, _1), GX2_ENDIAN_SWAP_DEFAULT, GX2_ATTRIB_FORMAT_FLOAT_32_32 },       // DEC_FLOAT_2,
	{ GX2_COMP_SEL(_x, _y, _z, _1), GX2_ENDIAN_SWAP_DEFAULT, GX2_ATTRIB_FORMAT_FLOAT_32_32_32 },    // DEC_FLOAT_3,
	{ GX2_COMP_SEL(_x, _y, _z, _w), GX2_ENDIAN_SWAP_DEFAULT, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32 }, // DEC_FLOAT_4,
	{ GX2_COMP_SEL(_x, _y, _z, _1), GX2_ENDIAN_SWAP_NONE, GX2_ATTRIB_FORMAT_SNORM_8_8_8_8 },        // DEC_S8_3,
	{ GX2_COMP_SEL(_x, _y, _z, _1), GX2_ENDIAN_SWAP_8_IN_16, GX2_ATTRIB_FORMAT_SNORM_16_16_16_16 }, // DEC_S16_3,
	{ GX2_COMP_SEL(_x, _0, _0, _1), GX2_ENDIAN_SWAP_NONE, GX2_ATTRIB_FORMAT_UNORM_8 },              // DEC_U8_1,
	{ GX2_COMP_SEL(_x, _y, _0, _1), GX2_ENDIAN_SWAP_NONE, GX2_ATTRIB_FORMAT_UNORM_8_8 },            // DEC_U8_2,
	{ GX2_COMP_SEL(_x, _y, _z, _1), GX2_ENDIAN_SWAP_NONE, GX2_ATTRIB_FORMAT_UNORM_8_8_8_8 },        // DEC_U8_3,
	{ GX2_COMP_SEL(_x, _y, _z, _w), GX2_ENDIAN_SWAP_NONE, GX2_ATTRIB_FORMAT_UNORM_8_8_8_8 },        // DEC_U8_4,
	{ GX2_COMP_SEL(_x, _0, _0, _1), GX2_ENDIAN_SWAP_8_IN_16, GX2_ATTRIB_FORMAT_UNORM_16 },          // DEC_U16_1,
	{ GX2_COMP_SEL(_x, _y, _0, _1), GX2_ENDIAN_SWAP_8_IN_16, GX2_ATTRIB_FORMAT_UNORM_16_16 },       // DEC_U16_2,
	{ GX2_COMP_SEL(_x, _y, _z, _1), GX2_ENDIAN_SWAP_8_IN_16, GX2_ATTRIB_FORMAT_UNORM_16_16_16_16 }, // DEC_U16_3,
	{ GX2_COMP_SEL(_x, _y, _z, _w), GX2_ENDIAN_SWAP_8_IN_16, GX2_ATTRIB_FORMAT_UNORM_16_16_16_16 }, // DEC_U16_4,
};

static void VertexAttribSetup(GX2AttribStream *e, u8 fmt, u8 offset, u32 location) {
	e->location = location;
	e->buffer = 0;
	e->offset = offset;
	e->format = VComp[fmt & 0xF].format;
	e->type = GX2_ATTRIB_INDEX_PER_VERTEX;
	e->aluDivisor = 0;
	e->mask = VComp[fmt & 0xF].mask;
	e->endianSwap = VComp[fmt & 0xF].endianSwap;
}

GX2FetchShader *BuildFetchShader(const GX2AttribStream *streams, u32 count) {  // also GpuFetchGX2.cpp
	GX2FetchShader *fs = new GX2FetchShader();
	fs->size = GX2CalcFetchShaderSizeEx(count, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
	fs->program = (u8 *)MEM2_alloc(fs->size, GX2_SHADER_ALIGNMENT);
	GX2InitFetchShaderEx(fs, (uint8_t *)fs->program, count, streams, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, fs->program, fs->size);
	return fs;
}

static void FreeFetchShader(GX2FetchShader *fs) {
	if (!fs)
		return;
	MEM2_free(fs->program);
	delete fs;
}

DrawEngineGX2::DrawEngineGX2(Draw::DrawContext *draw) : draw_(draw), fetchShaderMap_(64), pspFetchMap_(64) {
	decOptions_.expandAllWeightsToFloat = true;
	// S8 normals stay bytes: the fetch shader reads them as SNORM_8_8_8_8 (Step_NormalS8ToFloat was 6% of core 1 in God of
	// War on the console).
	decOptions_.expand8BitNormalsToFloat = false;
	InitDeviceObjects();
}

DrawEngineGX2::~DrawEngineGX2() {
	DestroyDeviceObjects();
}

void DrawEngineGX2::InitDeviceObjects() {
	// pushes 256-aligned (GX2_VERTEX_BUFFER_ALIGNMENT) and 64-aligned (GX2_INDEX_BUFFER_ALIGNMENT)
	const bool ok = vertRing_.Init(VERTEX_RING_SIZE, 256, "vertex") && indRing_.Init(INDEX_RING_SIZE, 64, "index");
	_assert_(ok);
	reuse_.Reset();
	tessDataTransfer = nullptr;  // no hardware tessellation
	draw_->SetInvalidationCallback(std::bind(&DrawEngineGX2::Invalidate, this, std::placeholders::_1));
}

void DrawEngineGX2::DestroyDeviceObjects() {
	if (draw_)
		draw_->SetInvalidationCallback(InvalidationCallback());
	ClearInputLayoutMap();
	vertRing_.Shutdown();
	indRing_.Shutdown();
	reuse_.Reset();
}

void DrawEngineGX2::DeviceLost() {
	DestroyDeviceObjects();
	draw_ = nullptr;
}

void DrawEngineGX2::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
	InitDeviceObjects();
}

void DrawEngineGX2::ClearInputLayoutMap() {
	fetchShaderMap_.Iterate([&](const u32 &key, GX2FetchShader *fs) { FreeFetchShader(fs); });
	fetchShaderMap_.Clear();
	pspFetchMap_.Iterate([&](const u32 &key, GX2FetchShader *fs) { FreeFetchShader(fs); });
	pspFetchMap_.Clear();
	FreeFetchShader(transformedFetchShader_);
	transformedFetchShader_ = nullptr;
}

void DrawEngineGX2::NotifyConfigChanged() {
	DrawEngineCommon::NotifyConfigChanged();
	ClearInputLayoutMap();
}

GX2FetchShader *DrawEngineGX2::SetupFetchShaderForDraw(GX2VertexShaderObject *vshader, const DecVtxFormat &decFmt) {
	GX2FetchShader *fs;
	if (fetchShaderMap_.Get(decFmt.id, &fs))
		return fs;
	GX2AttribStream streams[8];
	GX2AttribStream *e = streams;
	if (decFmt.w0fmt != 0)
		VertexAttribSetup(e++, decFmt.w0fmt, decFmt.w0off, LOC_W1);
	if (decFmt.w1fmt != 0)
		VertexAttribSetup(e++, decFmt.w1fmt, decFmt.w1off, LOC_W2);
	if (decFmt.uvfmt != 0)
		VertexAttribSetup(e++, decFmt.uvfmt, decFmt.uvoff, LOC_TEXCOORD);
	if (decFmt.c0fmt != 0)
		VertexAttribSetup(e++, decFmt.c0fmt, decFmt.c0off, LOC_COLOR0);
	if (decFmt.c1fmt != 0)
		VertexAttribSetup(e++, decFmt.c1fmt, decFmt.c1off, LOC_COLOR1);
	if (decFmt.nrmfmt != 0)
		VertexAttribSetup(e++, decFmt.nrmfmt, decFmt.nrmoff, LOC_NORMAL);
	VertexAttribSetup(e++, DecVtxFormat::PosFmt(), decFmt.posoff, LOC_POSITION);
	fs = BuildFetchShader(streams, (u32)(e - streams));
	fetchShaderMap_.Insert(decFmt.id, fs);
	return fs;
}

// The software transform path's vertices (TransformedVertex)
GX2FetchShader *DrawEngineGX2::TransformedFetchShader() {
	if (transformedFetchShader_)
		return transformedFetchShader_;
	GX2AttribStream streams[5];
	VertexAttribSetup(&streams[0], DEC_FLOAT_4, offsetof(TransformedVertex, pos), LOC_POSITION);
	VertexAttribSetup(&streams[1], DEC_FLOAT_3, offsetof(TransformedVertex, uv), LOC_TEXCOORD);
	VertexAttribSetup(&streams[2], DEC_U8_4, offsetof(TransformedVertex, color0), LOC_COLOR0);
	VertexAttribSetup(&streams[3], DEC_U8_4, offsetof(TransformedVertex, color1), LOC_COLOR1);
	// The software transform writes color0_32/color1_32 as native 0xAABBGGRR values, not bytes.
	streams[2].endianSwap = GX2_ENDIAN_SWAP_8_IN_32;
	streams[3].endianSwap = GX2_ENDIAN_SWAP_8_IN_32;
	VertexAttribSetup(&streams[4], DEC_FLOAT_1, offsetof(TransformedVertex, fog), LOC_NORMAL);
	transformedFetchShader_ = BuildFetchShader(streams, 5);
	return transformedFetchShader_;
}

void *DrawEngineGX2::PushVerts(const void *data, size_t size) {
	return vertRing_.Push(data, size);
}

// A push whose source lies in a recent block-transfer destination is served from one ring copy of that whole
// destination (VertexReuseGX2.h): the first push copies the region with one engine call (ordered after the transfer),
// later pushes from it make none.
u8 *DrawEngineGX2::MirrorPush(const u8 *src, size_t n) {
	const uint8_t *lo;
	size_t len;
	uint32_t gen;
	if (!WiiU_DmaWrittenRegion(src, n, &lo, &len, &gen))
		return nullptr;
	VertexReuseGX2::Mirror *m = reuse_.FindMirror(lo, len, gen, vertRing_.Wraps());
	if (!m) {
		u8 *ring = len <= 1024 * 1024 && !((uintptr_t)lo & 3) ? vertRing_.TryAlloc(len) : nullptr;
		if (!ring)
			return nullptr;
		const uint64_t fence = CopyIntoRing(ring, lo, len, 0);
		vertRing_.Advance(len);
		m = reuse_.AddMirror(lo, len, gen, vertRing_.Wraps(), ring, fence);
	}
	if (m->fence && !m->queued) {
		const uint64_t fence = m->fence;
		gx2q::Call([fence] { DMAEWaitDone(fence); });
		m->queued = true;
	}
	return m->ring + (src - lo);
}

// GPU fetch's raw copy of PSP vertex bytes into the ring, reused when the same bytes were copied before and are still
// valid (VertexReuseGX2.h).
u8 *DrawEngineGX2::PushRawVerts(const u8 *src, size_t n) {
	if (u8 *copy = reuse_.Find(src, n, vertRing_.Wraps()))
		return copy;
	u8 *dst = MirrorPush(src, n);
	if (!dst) {
		dst = vertRing_.Alloc(n);
		// copies of 1 KB and up go to the DMA engine; the render thread waits for the copy before the draws that follow
		if (const uint64_t fence = CopyIntoRing(dst, src, n, 1024))
			gx2q::Call([fence] { DMAEWaitDone(fence); });
		vertRing_.Advance(n);
	}
	reuse_.Note(src, n, vertRing_.Wraps(), dst);
	return dst;
}

// PSP memory [src, src + n) into the ring at dst: on the DMA engine for copies of minEngine bytes and up once it has
// proven itself this boot (WiiU/WiiUDmaTrust.h; returns its fence: the GPU must wait for it), else on the CPU
// (returns 0; the CPU read is ordered after pending engine copies by the barrier).
uint64_t DrawEngineGX2::CopyIntoRing(u8 *dst, const u8 *src, size_t n, size_t minEngine) {
	if (n >= minEngine && WiiU_DmaTrust() > 0) {
		if (const uint64_t fence = WiiU_DmaCopyToGpu(dst, src, n))
			return fence;
	}
	WiiU_DmaBarrier(src, n);
	GpuFrameRing::ClaimLines(dst, vertRing_.Aligned(n));
	memcpy(dst, src, n);
	DCFlushRange(dst, (uint32_t)n);
	return 0;
}

u8 *DrawEngineGX2::ReserveVerts(size_t size) {
	return vertRing_.Reserve(size);
}

void DrawEngineGX2::CommitVerts(u8 *dst, size_t used) {
	vertRing_.Commit(dst, used);
}

void *DrawEngineGX2::PushInds(const void *data, size_t size) {
	return indRing_.Push(data, size);
}

void DrawEngineGX2::BeginFrame() {
	DrawEngineCommon::BeginFrame();
	reuse_.BeginFrame();
	vertRing_.BeginFrame(gx2q::FrameHalf());
	indRing_.BeginFrame(gx2q::FrameHalf());
	lastRenderStepId_ = -1;
	shaderManager_->BeginFrame();
}

void DrawEngineGX2::Invalidate(InvalidationCallbackFlags flags) {
	if (flags & InvalidationCallbackFlags::RENDER_PASS_STATE) {
		// thin3d drew or switched targets: everything the GPU backend set directly may be gone
		gstate_c.Dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS | DIRTY_BLEND_STATE |
			DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
		shaderManager_->DirtyLastShader();
		textureCache_->ForgetLastTexture();
	}
}

void DrawEngineGX2::Flush() {
	if (!numDrawVerts_)
		return;

	const bool textureNeedsApply = SetTextureIfDirty();
	const GEPrimitiveType prim = prevPrim_;
	const bool tess = gstate_c.submitType == SubmitType::HW_BEZIER || gstate_c.submitType == SubmitType::HW_SPLINE;
	const bool useHWTransform = CanUseHardwareTransform(prim) && (tess || gstate.getShadeMode() != GE_SHADE_FLAT);

	if (useHWTransform) {
		if (!FlushHardware(prim, textureNeedsApply)) {
			ResetAfterDrawInline();  // a shader failed to compile: nothing drawn
			return;
		}
	} else {
		FlushSoftware(prim, textureNeedsApply);
	}

	ResetAfterDrawInline();
	framebufferManager_->SetColorUpdated(gstate_c.skipDrawReason);
	gpuCommon_->NotifyFlush();
	gx2q::Kick();  // publish this draw's GX2 records
}

// true: the texture must be applied once the draw state is known
bool DrawEngineGX2::SetTextureIfDirty() {
	if (gstate_c.IsDirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate.isModeClear() && gstate.isTextureMapEnabled()) {
		textureCache_->SetTexture();
		gstate_c.Clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		return true;
	}
	if (gstate.getTextureAddress(0) == (gstate.getFrameBufRawAddress() | 0x04000000))
		gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
	return false;
}

void DrawEngineGX2::UpdateVertexFullAlpha() {
	const bool hasColor = (lastVType_ & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
	if (gstate.isModeThrough()) {
		gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate.getMaterialAmbientA() == 255);
	} else {
		gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate.getMaterialAmbientA() == 255) && (!gstate.isLightingEnabled() || gstate.getAmbientA() == 255);
	}
}

// GPU fetch's raw UVs and 4444 colours are done in the vertex shader: its uniforms and ID change with them.
void DrawEngineGX2::UpdateRawFetchState(bool gpuFetch, const GpuFetchPlan &gf) {
	const float rawUv = gpuFetch ? gf.uvFactor : 0.0f;
	if (rawUv != lastRawUvFactor_ || (rawUv != 0.0f && memcmp(&gf.uv, &lastRawUv_, sizeof(UVScale)))) {
		shaderManager_->fetchVs.rawUvFactor = rawUv;
		shaderManager_->fetchVs.rawUv = gf.uv;
		lastRawUvFactor_ = rawUv;
		lastRawUv_ = gf.uv;
		gstate_c.Dirty(DIRTY_UVSCALEOFFSET | DIRTY_VERTEXSHADER_STATE);
	}
	const bool rawCol4444 = gpuFetch && gf.col4444;
	if (rawCol4444 != lastRawCol4444_) {
		shaderManager_->fetchVs.rawCol4444 = rawCol4444;
		lastRawCol4444_ = rawCol4444;
		gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE);
	}
}

// Hardware transform: decode straight into the vertex ring (copying from decoded_ was 26% of core 1 in God of War), or
// with GPU fetch let GX2 read the PSP vertex bytes. false: a shader failed to compile (nothing drawn).
bool DrawEngineGX2::FlushHardware(GEPrimitiveType prim, bool textureNeedsApply) {
	int vertexCount;
	int maxIndex;
	bool useElements;
	const u32 stride = dec_->GetDecVtxFmt().stride;
	u8 *vdst = nullptr;
	GpuFetchPlan gf{};
	const bool gpuFetch = UseGpuFetch() && PlanGpuFetch(&gf);
	UpdateRawFetchState(gpuFetch, gf);
	if (gpuFetch) {
		DecodeIndsAndGetData(&prim, &vertexCount, &maxIndex, &useElements, false);
	} else {
		if (numDecodedVerts_ == 0) {
			// the decoded count is at most the deferred draws' index ranges, capped like DecodeVerts caps it
			size_t bound = 0;
			for (int i = decodeVertsCounter_; i < numDrawVerts_; i++)
				bound += drawVerts_[i].indexUpperBound - drawVerts_[i].indexLowerBound + 1;
			vdst = ReserveVerts(std::min(bound, (size_t)VERTEX_BUFFER_MAX) * stride);
		}
		DecodeVerts(dec_, vdst ? vdst : decoded_);
		DecodeIndsAndGetData(&prim, &vertexCount, &maxIndex, &useElements, false);
	}
	gpuStats.numUncachedVertsDrawn += vertexCount;
	UpdateVertexFullAlpha();

	if (textureNeedsApply) {
		gstate_c.dstSquared = false;
		textureCache_->ApplyTexture();
		if (gstate_c.dstSquared)
			gstate_c.Dirty(DIRTY_BLEND_STATE);
	}

	ApplyDrawState(prim);
	ApplyDrawStateLate(true, dynState_.stencilRef);

	GX2VertexShaderObject *vshader;
	GX2FragmentShader *fshader;
	shaderManager_->GetShaders(prim, dec_->VertexType(), &vshader, &fshader, pipelineState_, true, useHWTessellation_, decOptions_.expandAllWeightsToFloat, applySkinInDecode_);
	const int vSize = numDecodedVerts_ * stride;
	if (vdst)
		CommitVerts(vdst, vSize);  // even for a failed shader: the ring space is used either way
	if (vshader->Failed() || fshader->Failed())
		return false;

	HwDrawBuffers b;
	b.fetchShader = gpuFetch ? PspFetchShader(lastVType_, gf.delta) : SetupFetchShaderForDraw(vshader, dec_->GetDecVtxFmt());
	if (gpuFetch) {
		b.aPtr = gf.buffer;
		b.aSize = gf.bytes;
		b.aStride = gf.stride;
	} else {
		b.aPtr = vdst ? vdst : PushVerts(decoded_, vSize);
		b.aSize = vSize;
		b.aStride = stride;
	}
	IssueHardwareDraw(prim, vshader, fshader, b, vertexCount, useElements);
	if (useDepthRaster_)
		DepthRasterSubmitRaw(prim, dec_, dec_->VertexType(), vertexCount);
	return true;
}

// Binds, uniforms, the attribute buffer and the draw. Recording to the render thread, they go in one queued record
// (thousands of records a frame fewer in God of War).
void DrawEngineGX2::IssueHardwareDraw(GEPrimitiveType prim, GX2VertexShaderObject *vshader, GX2FragmentShader *fshader,
                                      const HwDrawBuffers &b, int vertexCount, bool useElements) {
	const bool merged = gx2q::Recording();
	ShaderManagerGX2::DrawPack pack;
	ShaderManagerGX2::DrawPack *pk = merged ? &pack : nullptr;
	shaderManager_->BindShaders(b.fetchShader, vshader->GetShader(), fshader->GetShader(), pk);
	{
		const u32 vt = dec_->VertexType();
		// as the shader ID (ComputeVertexShaderID): the shader reads TranslateNumBones(n) matrices (at least 4)
		const int bonesNeeded = !applySkinInDecode_ && vertTypeIsSkinningEnabled(vt) ? TranslateNumBones(vertTypeGetNumBoneWeights(vt)) : 0;
		shaderManager_->UpdateUniforms(framebufferManager_->UseBufferedRendering(), bonesNeeded);
	}
	shaderManager_->BindUniforms(pk);

	const u32 aSize = b.aSize, aStride = b.aStride;
	void *aPtr = b.aPtr;
	if (!merged)
		GX2SetAttribBuffer(0, aSize, aStride, aPtr);
	const GX2PrimitiveMode pm = gx2prim[prim];
	const u32 cnt = (u32)vertexCount;
	if (cnt == 0) {
		if (merged)
			gx2q::Call([pack] { pack.Run(); });  // the binds were marked done: issue them anyway
	} else if (useElements) {
		void *iptr = PushInds(decIndex_, 2 * vertexCount);
		if (merged)
			gx2q::Call([=] {
				pack.Run();
				::GX2SetAttribBuffer(0, aSize, aStride, aPtr);
				::GX2DrawIndexedEx(pm, cnt, GX2_INDEX_TYPE_U16, iptr, 0, 1);
			});
		else
			GX2DrawIndexedEx(pm, cnt, GX2_INDEX_TYPE_U16, iptr, 0, 1);
	} else {
		if (merged)
			gx2q::Call([=] {
				pack.Run();
				::GX2SetAttribBuffer(0, aSize, aStride, aPtr);
				::GX2DrawEx(pm, cnt, 0, 1);
			});
		else
			GX2DrawEx(pm, cnt, 0, 1);
	}
}

// Software transform (flat shading, or what the hardware path can't do): transformed vertices, or a clear.
void DrawEngineGX2::FlushSoftware(GEPrimitiveType prim, bool textureNeedsApply) {
	PROFILE_THIS_SCOPE("soft");
	const VertexDecoder *swDec = dec_;
	if (swDec->nweights != 0) {
		u32 withSkinning = lastVType_ | (1 << 26);
		if (withSkinning != lastVType_)
			swDec = GetVertexDecoder(withSkinning);
	}
	DecodeVerts(swDec, decoded_);
	const int vertexCount = DecodeInds();
	UpdateVertexFullAlpha();

	gpuStats.numUncachedVertsDrawn += vertexCount;
	prim = IndexGenerator::GeneralPrim((GEPrimitiveType)drawInds_[0].prim);

	u16 *inds = decIndex_;
	SoftwareTransformResult result{};
	SoftwareTransformParams params{};
	params.decoded = decoded_;
	params.transformed = transformed_;
	params.transformedExpanded = transformedExpanded_;
	params.fbman = framebufferManager_;
	params.texCache = textureCache_;
	params.allowClear = true;
	params.allowSeparateAlphaClear = false;
	params.flippedY = false;
	params.usesHalfZ = true;

	if (gstate.getShadeMode() == GE_SHADE_FLAT)
		IndexBufferProvokingLastToFirst(prim, inds, vertexCount);

	if (gstate_c.IsDirty(DIRTY_VIEWPORTSCISSOR_STATE)) {
		ViewportAndScissor vpAndScissor;
		ConvertViewportAndScissor(
			framebufferManager_->GetDisplayLayoutConfigCopy(),
			framebufferManager_->UseBufferedRendering(),
			framebufferManager_->GetRenderWidth(), framebufferManager_->GetRenderHeight(),
			framebufferManager_->GetTargetBufferWidth(), framebufferManager_->GetTargetBufferHeight(),
			vpAndScissor);
		UpdateCachedViewportState(vpAndScissor);
	}

	if (useDepthRaster_)
		DepthRasterPredecoded(prim, decoded_, numDecodedVerts_, swDec, vertexCount);

	SoftwareTransform swTransform(params);
	{
		const Lin::Vec3 trans(gstate_c.vpXOffset, -gstate_c.vpYOffset, gstate_c.vpZOffset * 0.5f + 0.5f);
		const Lin::Vec3 scale(gstate_c.vpWidthScale, -gstate_c.vpHeightScale, gstate_c.vpDepthScale * 0.5f);
		swTransform.SetProjMatrix(gstate.projMatrix, gstate_c.vpWidth < 0, gstate_c.vpHeight < 0, trans, scale);
		swTransform.Transform(prim, swDec->VertexType(), swDec->GetDecVtxFmt(), numDecodedVerts_, &result);
	}
	if (result.action == SW_CLEAR && everUsedEqualDepth_ && gstate.isClearModeDepthMask() && result.depth > 0.0f && result.depth < 1.0f)
		result.action = SW_NOT_READY;

	if (textureNeedsApply) {
		gstate_c.pixelMapped = result.pixelMapped;
		textureCache_->ApplyTexture();
		gstate_c.pixelMapped = false;
	}

	ApplyDrawState(prim);

	if (result.action == SW_NOT_READY)
		swTransform.BuildDrawingParams(prim, vertexCount, swDec->VertexType(), inds, RemainingIndices(inds), numDecodedVerts_, VERTEX_BUFFER_MAX, &result);
	if (result.setSafeSize)
		framebufferManager_->SetSafeSize(result.safeWidth, result.safeHeight);

	ApplyDrawStateLate(result.setStencil, result.stencilValue);

	// a draw of 0 indices hangs the console GPU until GX2DrawDone times out (1 s; Cemu ignores it): NFS's HUD, when
	// software transform culls every triangle
	if (result.action == SW_DRAW_INDEXED && result.drawNumTrans != 0)
		IssueSoftwareDraw(prim, swDec, result, inds);
	else if (result.action == SW_CLEAR)
		ApplySoftwareClear(result);
}

void DrawEngineGX2::IssueSoftwareDraw(GEPrimitiveType prim, const VertexDecoder *swDec, const SoftwareTransformResult &result, u16 *inds) {
	GX2VertexShaderObject *vshader;
	GX2FragmentShader *fshader;
	shaderManager_->GetShaders(prim, swDec->VertexType(), &vshader, &fshader, pipelineState_, false, false, decOptions_.expandAllWeightsToFloat, true);
	if (vshader->Failed() || fshader->Failed())
		return;
	shaderManager_->BindShaders(TransformedFetchShader(), vshader->GetShader(), fshader->GetShader());
	shaderManager_->UpdateUniforms(framebufferManager_->UseBufferedRendering(), 0);  // sw transform: no bones
	shaderManager_->BindUniforms();
	const u32 stride = sizeof(TransformedVertex);
	const int vSize = numDecodedVerts_ * stride;
	void *vptr = PushVerts(result.drawBuffer, vSize);
	GX2SetAttribBuffer(0, vSize, stride, vptr);
	void *iptr = PushInds(inds, sizeof(uint16_t) * result.drawNumTrans);
	GX2DrawIndexedEx(gx2prim[prim], result.drawNumTrans, GX2_INDEX_TYPE_U16, iptr, 0, 1);
}

void DrawEngineGX2::ApplySoftwareClear(const SoftwareTransformResult &result) {
	const u32 clearColor = result.color;
	const float clearDepth = result.depth;
	Draw::Aspect clearFlag = Draw::Aspect::NO_BIT;
	if (gstate.isClearModeColorMask()) clearFlag |= Draw::Aspect::COLOR_BIT;
	if (gstate.isClearModeAlphaMask()) clearFlag |= Draw::Aspect::STENCIL_BIT;
	if (gstate.isClearModeDepthMask()) clearFlag |= Draw::Aspect::DEPTH_BIT;
	const uint8_t clearStencil = clearColor >> 24;
	draw_->Clear(clearFlag, clearColor, clearDepth, clearStencil);
	// thin3d's clear reloads the context state: our directly set state must be redone
	gstate_c.Dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
	shaderManager_->DirtyLastShader();
	textureCache_->ForgetLastTexture();
	if (gstate_c.Use(GPU_USE_CLEAR_RAM_HACK) && gstate.isClearModeColorMask() && (gstate.isClearModeAlphaMask() || gstate_c.framebufFormat == GE_FORMAT_565)) {
		const int scissorX1 = gstate.getScissorX1();
		const int scissorY1 = gstate.getScissorY1();
		const int scissorX2 = gstate.getScissorX2() + 1;
		const int scissorY2 = gstate.getScissorY2() + 1;
		framebufferManager_->ApplyClearToMemory(scissorX1, scissorY1, scissorX2, scissorY2, clearColor);
		WiiU_GeSyncPoint();  // vertex copy reuse: the clear wrote PSP memory (rare: no earlier copy is reused)
	}
}
