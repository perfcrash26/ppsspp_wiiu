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

#include "ppsspp_config.h"

#include <cstring>
#include <map>
#include <coreinit/cache.h>

#include "Common/GPU/thin3d.h"
#include "Common/Log.h"
#include "Common/CommonTypes.h"
#include "GPU/GPUState.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GX2/ShaderManagerGX2.h"
#include "GPU/Vulkan/DrawEngineVulkan.h"  // DRAW_BINDING_*: the GLSL_VULKAN generators' binding numbers
#include "WiiU/GX2ShaderCompiler.h"
#include "WiiU/WiiUHeaps.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

GX2FragmentShader::GX2FragmentShader(FShaderID id, const char *code, bool useHWTransform)
	: useHWTransform_(useHWTransform), id_(id) {
	source_ = code;
	failed_ = !GX2CompileGLSL(code, &shader_, FragmentShaderDesc(id));
}

GX2FragmentShader::~GX2FragmentShader() {
	if (!failed_)
		GX2FreeCompiledShader(&shader_);
}

std::string GX2FragmentShader::GetShaderString(DebugShaderStringType type) const {
	switch (type) {
	case SHADER_STRING_SOURCE_CODE: return source_;
	case SHADER_STRING_SHORT_DESC: return FragmentShaderDesc(id_);
	default: return "N/A";
	}
}

GX2VertexShaderObject::GX2VertexShaderObject(VShaderID id, const char *code, bool useHWTransform)
	: useHWTransform_(useHWTransform), id_(id) {
	source_ = code;
	failed_ = !GX2CompileGLSL(code, &shader_, VertexShaderDesc(id));
}

GX2VertexShaderObject::~GX2VertexShaderObject() {
	if (!failed_)
		GX2FreeCompiledShader(&shader_);
}

std::string GX2VertexShaderObject::GetShaderString(DebugShaderStringType type) const {
	switch (type) {
	case SHADER_STRING_SOURCE_CODE: return source_;
	case SHADER_STRING_SHORT_DESC: return VertexShaderDesc(id_);
	default: return "N/A";
	}
}

static constexpr size_t CODE_BUFFER_SIZE = 32768;

ShaderManagerGX2::ShaderManagerGX2(Draw::DrawContext *draw) : ShaderManagerCommon(draw) {
	codeBuffer_ = new char[CODE_BUFFER_SIZE];
	memset(&ub_base, 0, sizeof(ub_base));
	memset(&ub_lights, 0, sizeof(ub_lights));
	memset(&ub_bones, 0, sizeof(ub_bones));
	ring_ = (u8 *)MEM2_alloc(ringSize_, GX2_UNIFORM_BLOCK_ALIGNMENT);
	_assert_(ring_);
	half_ = ring_;
	// valid (zeroed) blocks before the first update
	gpuBase_ = PushUniforms(&ub_base, sizeof(ub_base));
	gpuLights_ = PushUniforms(&ub_lights, sizeof(ub_lights));
	gpuBones_ = PushUniforms(&ub_bones, sizeof(ub_bones));
	bonesPushed_ = 8;
	bonesStale_ = false;
}

ShaderManagerGX2::~ShaderManagerGX2() {
	ClearShaders();
	delete[] codeBuffer_;
	MEM2_free(ring_);
}

void ShaderManagerGX2::DeviceLost() {
	Clear();
	draw_ = nullptr;
}

void ShaderManagerGX2::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
}

void ShaderManagerGX2::Clear() {
	for (const auto &[_, fs] : fsCache_)
		delete fs;
	for (const auto &[_, vs] : vsCache_)
		delete vs;
	fsCache_.clear();
	vsCache_.clear();
	lastFSID_.set_invalid();
	lastVSID_.set_invalid();
	gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void ShaderManagerGX2::ClearShaders() {
	Clear();
	DirtyLastShader();
	gstate_c.Dirty(DIRTY_ALL_UNIFORMS);
}

void ShaderManagerGX2::DirtyLastShader() {
	lastFSID_.set_invalid();
	lastVSID_.set_invalid();
	lastVShader_ = nullptr;
	lastFShader_ = nullptr;
	ForgetBindings();
	gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

// thin3d (or a new frame) may have bound its own shaders and uniform blocks since
void ShaderManagerGX2::ForgetBindings() {
	memset(bound_, 0, sizeof(bound_));
}

// The GX2 bindings of a hardware draw. A draw that binds what the previous one bound skips the call (God of War:
// ~13 GX2 calls per draw, each recorded for the render thread).

void ShaderManagerGX2::DrawPack::Run() const {
	if (fs)
		::GX2SetFetchShader(&fetch);
	if (vs)
		::GX2SetVertexShader(vs);
	if (ps)
		::GX2SetPixelShader(ps);
	for (int i = 0; i < nub; i++) {
		if (ub[i].pixel)
			::GX2SetPixelUniformBlock(ub[i].loc, ub[i].size, ub[i].data);
		else
			::GX2SetVertexUniformBlock(ub[i].loc, ub[i].size, ub[i].data);
	}
}

void ShaderManagerGX2::BindShaders(const GX2FetchShader *fs, const GX2VertexShader *vs, const GX2PixelShader *ps, DrawPack *pk) {
	if (boundGen_ != g_wiiuThin3dBindGen) {
		ForgetBindings();
		boundGen_ = g_wiiuThin3dBindGen;
	}
	if (bound_[0] != fs) {
		if (pk) {
			pk->fs = true;
			pk->fetch = *fs;  // read at call time, like the queue wrapper's copy
		} else {
			GX2SetFetchShader(fs);
		}
		bound_[0] = fs;
	}
	if (bound_[1] != vs) {
		if (pk)
			pk->vs = vs;
		else
			GX2SetVertexShader(vs);
		bound_[1] = vs;
	}
	if (bound_[2] != ps) {
		if (pk)
			pk->ps = ps;
		else
			GX2SetPixelShader(ps);
		bound_[2] = ps;
	}
}

void ShaderManagerGX2::BeginFrame() {
	ringPos_ = 0;
	ForgetBindings();
	// as DrawEngineGX2's rings: this frame's half, one GPU-side invalidate per frame, CPU flushes per push
	half_ = ring_ + gx2q::FrameHalf() * (ringSize_ / 2);
	GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK, half_, ringSize_ / 2);
	gpuBase_ = PushUniforms(&ub_base, sizeof(ub_base));
	gpuLights_ = PushUniforms(&ub_lights, sizeof(ub_lights));
	gpuBones_ = PushUniforms(&ub_bones, sizeof(ub_bones));
	bonesPushed_ = 8;
	bonesStale_ = false;
}

void *ShaderManagerGX2::PushUniforms(const void *data, size_t size) {
	const size_t aligned = (size + GX2_UNIFORM_BLOCK_ALIGNMENT - 1) & ~(size_t)(GX2_UNIFORM_BLOCK_ALIGNMENT - 1);
	if (ringPos_ + aligned > ringSize_ / 2) {
		// a frame with more uniform updates than the ring holds: let the GPU finish before reusing it
		WARN_LOG_REPORT_ONCE(gx2ubring, Log::G3D, "GX2: uniform ring wrapped within a frame");
		GX2DrawDone();
		ringPos_ = 0;
		GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK, half_, ringSize_ / 2);
		// the current blocks (bound, or kept for later draws) were in the space about to be reused: copy them again
		gpuBase_ = PushAt(&ub_base, sizeof(ub_base));
		gpuLights_ = PushAt(&ub_lights, sizeof(ub_lights));
		gpuBones_ = PushAt(&ub_bones, bonesPushed_ * sizeof(ub_bones.bones[0]));
		ForgetBindings();
	}
	return PushAt(data, size);
}

// a copy at the ring position (the caller checked the space)
void *ShaderManagerGX2::PushAt(const void *data, size_t size) {
	const size_t aligned = (size + GX2_UNIFORM_BLOCK_ALIGNMENT - 1) & ~(size_t)(GX2_UNIFORM_BLOCK_ALIGNMENT - 1);
	u8 *dst = half_ + ringPos_;
	// whole 32-byte lines (256-byte aligned pushes): claim them instead of reading them from MEM2 first
	for (size_t i = 0; i < aligned; i += 32)
		asm volatile("dcbz 0,%0" : : "r"(dst + i) : "memory");
	const u32 *s = (const u32 *)data;
	u32 *d = (u32 *)dst;
	for (size_t n = size >> 2; n; n--)
		*d++ = __builtin_bswap32(*s++);  // the GPU reads little-endian words
	DCFlushRange(dst, (uint32_t)size);
	ringPos_ += aligned;
	return dst;
}

uint64_t ShaderManagerGX2::UpdateUniforms(bool useBufferedRendering, int bonesNeeded) {
	// Push only the bone matrices the draw's shader reads, and only for a draw that reads them (GoW: ~1350 bone
	// pushes/frame of 8 matrices, 2.7 used; uniform copy 1.2 -> 0.8 ms/frame).
	uint64_t dirty = gstate_c.GetDirtyUniforms();
	if (dirty != 0) {
		if (dirty & DIRTY_BASE_UNIFORMS) {
			BaseUpdateUniforms(&ub_base, dirty, true, useBufferedRendering);
			if ((dirty & DIRTY_UVSCALEOFFSET) && fetchVs.rawUvFactor != 0.0f && gstate_c.submitType != SubmitType::HW_BEZIER &&
			    gstate_c.submitType != SubmitType::HW_SPLINE) {
				// GPU-side vertex fetch (VS_BIT_RAW_UV): the decoder's prescale moves here. Without a prescale the common
				// code left the texture size factors in [0], [1].
				const float widthFactor = ub_base.uvScaleOffset[0], heightFactor = ub_base.uvScaleOffset[1];
				const float k = fetchVs.rawUvFactor;
				ub_base.uvScaleOffset[0] = fetchVs.rawUv.uScale * k * widthFactor;
				ub_base.uvScaleOffset[1] = fetchVs.rawUv.vScale * k * heightFactor;
				ub_base.uvScaleOffset[2] = fetchVs.rawUv.uOff * widthFactor;
				ub_base.uvScaleOffset[3] = fetchVs.rawUv.vOff * heightFactor;
			}
			gpuBase_ = PushUniforms(&ub_base, sizeof(ub_base));
		}
		if (dirty & DIRTY_LIGHT_UNIFORMS) {
			LightUpdateUniforms(&ub_lights, dirty);
			gpuLights_ = PushUniforms(&ub_lights, sizeof(ub_lights));
		}
		if (dirty & DIRTY_BONE_UNIFORMS) {
			BoneUpdateUniforms(&ub_bones, dirty);
			bonesStale_ = true;
		}
	}
	if (bonesNeeded > 0 && (bonesStale_ || bonesNeeded > bonesPushed_)) {
		const int n = bonesNeeded;
		gpuBones_ = PushUniforms(&ub_bones, n * sizeof(ub_bones.bones[0]));
		bonesPushed_ = n;
		bonesStale_ = false;
	}
	gstate_c.CleanUniforms();
	return dirty;
}

void ShaderManagerGX2::BindUniforms(DrawPack *pk) {
	if (boundGen_ != g_wiiuThin3dBindGen) {
		ForgetBindings();
		boundGen_ = g_wiiuThin3dBindGen;
	}
	auto bind = [&](bool pixel, uint32_t loc, uint32_t size, const void *data) {
		if (pk) {
			pk->ub[pk->nub++] = { pixel, loc, size, data };
		} else if (pixel) {
			GX2SetPixelUniformBlock(loc, size, data);
		} else {
			GX2SetVertexUniformBlock(loc, size, data);
		}
	};
	if (bound_[3] != gpuBase_) {
		bind(false, DRAW_BINDING_DYNUBO_BASE, sizeof(ub_base), gpuBase_);
		bind(true, DRAW_BINDING_DYNUBO_BASE, sizeof(ub_base), gpuBase_);
		bound_[3] = gpuBase_;
	}
	if (bound_[4] != gpuLights_) {
		bind(false, DRAW_BINDING_DYNUBO_LIGHT, sizeof(ub_lights), gpuLights_);
		bound_[4] = gpuLights_;
	}
	if (bound_[5] != gpuBones_) {
		bind(false, DRAW_BINDING_DYNUBO_BONE, bonesPushed_ * sizeof(ub_bones.bones[0]), gpuBones_);
		bound_[5] = gpuBones_;
	}
}

void ShaderManagerGX2::GetShaders(int prim, u32 vertexType, GX2VertexShaderObject **vshader, GX2FragmentShader **fshader, const ComputedPipelineState &pipelineState, bool useHWTransform, bool useHWTessellation, bool weightsAsFloat, bool useSkinInDecode) {
	VShaderID VSID;
	FShaderID FSID;

	if (gstate_c.IsDirty(DIRTY_VERTEXSHADER_STATE)) {
		gstate_c.Clean(DIRTY_VERTEXSHADER_STATE);
		ComputeVertexShaderID(&VSID, vertexType, useHWTransform, useHWTessellation, weightsAsFloat, useSkinInDecode);
		if (useHWTransform) {  // GPU-side vertex fetch (fetchVs)
			VSID.SetBit(VS_BIT_RAW_UV, (vertexType & GE_VTYPE_TC_MASK) != 0 && fetchVs.rawUvFactor != 0.0f);
			VSID.SetBit(VS_BIT_RAW_COL4444, (vertexType & GE_VTYPE_COL_MASK) != 0 && fetchVs.rawCol4444);
		}
	} else {
		VSID = lastVSID_;
	}

	if (gstate_c.IsDirty(DIRTY_FRAGMENTSHADER_STATE)) {
		gstate_c.Clean(DIRTY_FRAGMENTSHADER_STATE);
		ComputeFragmentShaderID(&FSID, pipelineState, draw_->GetBugs());
	} else {
		FSID = lastFSID_;
	}

	if (lastVShader_ != nullptr && lastFShader_ != nullptr && VSID == lastVSID_ && FSID == lastFSID_) {
		*vshader = lastVShader_;
		*fshader = lastFShader_;
		return;
	}

	VSCache::iterator vsIter = vsCache_.find(VSID);
	GX2VertexShaderObject *vs;
	if (vsIter == vsCache_.end()) {
		std::string genErrorString;
		uint32_t attrMask;
		uint64_t uniformMask;
		VertexShaderFlags flags;
		GenerateVertexShader(VSID, codeBuffer_, draw_->GetShaderLanguageDesc(), draw_->GetBugs(), &attrMask, &uniformMask, &flags, &genErrorString);
		_assert_msg_(strlen(codeBuffer_) < CODE_BUFFER_SIZE, "VS length error: %d", (int)strlen(codeBuffer_));
		vs = new GX2VertexShaderObject(VSID, codeBuffer_, useHWTransform);
		vsCache_[VSID] = vs;
	} else {
		vs = vsIter->second;
	}
	lastVSID_ = VSID;

	FSCache::iterator fsIter = fsCache_.find(FSID);
	GX2FragmentShader *fs;
	if (fsIter == fsCache_.end()) {
		std::string genErrorString;
		uint64_t uniformMask;
		FragmentShaderFlags flags;
		GenerateFragmentShader(FSID, codeBuffer_, draw_->GetShaderLanguageDesc(), draw_->GetBugs(), &uniformMask, &flags, &genErrorString);
		_assert_msg_(strlen(codeBuffer_) < CODE_BUFFER_SIZE, "FS length error: %d", (int)strlen(codeBuffer_));
		fs = new GX2FragmentShader(FSID, codeBuffer_, useHWTransform);
		fsCache_[FSID] = fs;
	} else {
		fs = fsIter->second;
	}
	lastFSID_ = FSID;

	lastVShader_ = vs;
	lastFShader_ = fs;
	*vshader = vs;
	*fshader = fs;
}

std::vector<std::string> ShaderManagerGX2::DebugGetShaderIDs(DebugShaderType type) {
	std::string id;
	std::vector<std::string> ids;
	if (type == SHADER_TYPE_VERTEX) {
		for (auto iter : vsCache_) {
			iter.first.ToString(&id);
			ids.push_back(id);
		}
	} else if (type == SHADER_TYPE_FRAGMENT) {
		for (auto iter : fsCache_) {
			iter.first.ToString(&id);
			ids.push_back(id);
		}
	}
	return ids;
}

std::string ShaderManagerGX2::DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) {
	ShaderID shaderId;
	shaderId.FromString(id);
	if (type == SHADER_TYPE_VERTEX) {
		auto iter = vsCache_.find(VShaderID(shaderId));
		return iter == vsCache_.end() ? "" : iter->second->GetShaderString(stringType);
	} else if (type == SHADER_TYPE_FRAGMENT) {
		auto iter = fsCache_.find(FShaderID(shaderId));
		return iter == fsCache_.end() ? "" : iter->second->GetShaderString(stringType);
	}
	return "N/A";
}
