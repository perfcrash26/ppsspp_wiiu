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

// Wii U (GX2) shader manager, modeled on ShaderManagerD3D11. The game's shaders come from the shared generators as
// GLSL_VULKAN text and are compiled by CafeGLSL (WiiU/GX2ShaderCompiler, with the SD disk cache).

#pragma once

#include <map>
#include <string>

#include "Common/CommonTypes.h"
#include "GPU/Common/ShaderCommon.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "WiiU/gx2/gx2_api.h"

class GX2FragmentShader {
public:
	GX2FragmentShader(FShaderID id, const char *code, bool useHWTransform);
	~GX2FragmentShader();

	const std::string &source() const { return source_; }
	bool Failed() const { return failed_; }
	bool UseHWTransform() const { return useHWTransform_; }
	std::string GetShaderString(DebugShaderStringType type) const;
	GX2PixelShader *GetShader() { return &shader_; }

protected:
	GX2PixelShader shader_{};
	std::string source_;
	bool failed_ = false;
	bool useHWTransform_;
	FShaderID id_;
};

class GX2VertexShaderObject {
public:
	GX2VertexShaderObject(VShaderID id, const char *code, bool useHWTransform);
	~GX2VertexShaderObject();

	const std::string &source() const { return source_; }
	bool Failed() const { return failed_; }
	bool UseHWTransform() const { return useHWTransform_; }
	std::string GetShaderString(DebugShaderStringType type) const;
	GX2VertexShader *GetShader() { return &shader_; }

protected:
	GX2VertexShader shader_{};
	std::string source_;
	bool failed_ = false;
	bool useHWTransform_;
	VShaderID id_;
};

class ShaderManagerGX2 : public ShaderManagerCommon {
public:
	// GPU-side vertex fetch (set by DrawEngineGX2, which dirties the shader ID and uniforms on a change): the vertex
	// shader gets the PSP UVs unscaled and applies rawUv (the draws' prescale) times rawUvFactor (normalisation: 255/128
	// for u8, 65535/32768 for u16, 1 for float; 0 = off) (VS_BIT_RAW_UV), and the 4444 colour as its two bytes
	// (VS_BIT_RAW_COL4444).
	struct FetchVs { float rawUvFactor = 0.0f; bool rawCol4444 = false; UVScale rawUv{}; } fetchVs;

	explicit ShaderManagerGX2(Draw::DrawContext *draw);
	~ShaderManagerGX2();

	void GetShaders(int prim, u32 vertexType, GX2VertexShaderObject **vshader, GX2FragmentShader **fshader, const ComputedPipelineState &pipelineState, bool useHWTransform, bool useHWTessellation, bool weightsAsFloat, bool useSkinInDecode);
	void ClearShaders() override;
	void DirtyLastShader() override;

	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;
	int GetNumVertexShaders() const { return (int)vsCache_.size(); }
	int GetNumFragmentShaders() const { return (int)fsCache_.size(); }

	std::vector<std::string> DebugGetShaderIDs(DebugShaderType type) override;
	std::string DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) override;

	// Applies dirty uniform changes into fresh ring space (the GPU reads uniform blocks when it executes a draw).
	// bonesNeeded: bone matrices the draw's vertex shader reads (0: none); only those are pushed, when needed
	uint64_t UpdateUniforms(bool useBufferedRendering, int bonesNeeded = 8);
	// the binds a draw needs, carried in the draw's own queue record instead of one record per GX2 call
	struct DrawPack {
		bool fs = false;
		GX2FetchShader fetch;
		const GX2VertexShader *vs = nullptr;
		const GX2PixelShader *ps = nullptr;
		struct Ub { bool pixel; uint32_t loc, size; const void *data; } ub[4];
		int nub = 0;
		void Run() const;  // on the render thread, in the order the calls were made
	};
	void BindUniforms(DrawPack *pk = nullptr);
	void BindShaders(const GX2FetchShader *fs, const GX2VertexShader *vs, const GX2PixelShader *ps, DrawPack *pk = nullptr);
	void ForgetBindings();
	// The previous frame is finished (after the swap's GX2DrawDone): the uniform ring starts over.
	void BeginFrame();

private:
	void Clear();
	void *PushUniforms(const void *data, size_t size);
	void *PushAt(const void *data, size_t size);

	typedef std::map<FShaderID, GX2FragmentShader *> FSCache;
	FSCache fsCache_;
	typedef std::map<VShaderID, GX2VertexShaderObject *> VSCache;
	VSCache vsCache_;

	char *codeBuffer_;

	UB_VS_FS_Base ub_base;
	UB_VS_Lights ub_lights;
	UB_VS_Bones ub_bones;

	// current GPU copies (in the ring), little-endian words
	void *gpuBase_ = nullptr;
	void *gpuLights_ = nullptr;
	void *gpuBones_ = nullptr;
	int bonesPushed_ = 8;      // matrices in the block at gpuBones_
	bool bonesStale_ = false;  // ub_bones changed since that push

	u8 *ring_ = nullptr;
	size_t ringSize_ = 4 * 1024 * 1024;
	size_t ringPos_ = 0;
	u8 *half_ = nullptr;  // this frame's half of ring_ (DrawEngineGX2.h)
	const void *bound_[6] = {};  // fetch, vertex, pixel shader; base, lights, bones blocks (BindShaders/BindUniforms)
	uint32_t boundGen_ = 0;  // thin3d bind generation the bindings belong to

	GX2FragmentShader *lastFShader_ = nullptr;
	GX2VertexShaderObject *lastVShader_ = nullptr;
	FShaderID lastFSID_;
	VShaderID lastVSID_;
};
