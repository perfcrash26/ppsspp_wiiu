// thin3d for GX2 (Wii U), adapted to the PPSSPP 1.20 DrawContext interface. Modeled on thin3d_d3d11.cpp (also an
// immediate-mode API); the GX2 parts (formats, MEM1/MEM2 surfaces, linear-copy readback, uniform swaps) come from
// the earlier Wii U build (2018-2020). Shaders are PPSSPP's GLSL_VULKAN text compiled at run time by CafeGLSL (WiiU/GX2ShaderCompiler).
//
// Byte order: the GPU reads uniform blocks as little-endian 32-bit words, so uniform data is swapped word by word on
// upload. Vertex attributes use GX2_ENDIAN_SWAP_DEFAULT (32-bit floats swapped by the fetch shader).
#include "ppsspp_config.h"

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <string>
#include <vector>

#include "Common/GPU/thin3d.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/Data/Convert/ColorConv.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/Log.h"
#include "Common/TimeUtil.h"

#include "WiiU/gx2/gx2_api.h"
#include <coreinit/cache.h>
#include "WiiU/GX2ShaderCompiler.h"
#include "WiiU/WiiUHeaps.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

namespace Draw {

static const GX2CompareFunction compareToGX2[] = { GX2_COMPARE_FUNC_NEVER, GX2_COMPARE_FUNC_LESS, GX2_COMPARE_FUNC_EQUAL, GX2_COMPARE_FUNC_LEQUAL, GX2_COMPARE_FUNC_GREATER, GX2_COMPARE_FUNC_NOT_EQUAL, GX2_COMPARE_FUNC_GEQUAL, GX2_COMPARE_FUNC_ALWAYS };

static const GX2StencilFunction stencilOpToGX2[] = {
	GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_ZERO, GX2_STENCIL_FUNCTION_REPLACE, GX2_STENCIL_FUNCTION_INCR_CLAMP, GX2_STENCIL_FUNCTION_DECR_CLAMP, GX2_STENCIL_FUNCTION_INV, GX2_STENCIL_FUNCTION_INCR_WRAP, GX2_STENCIL_FUNCTION_DECR_WRAP,
};

static const GX2PrimitiveMode primToGX2[] = {
	GX2_PRIMITIVE_MODE_POINTS, GX2_PRIMITIVE_MODE_LINES, GX2_PRIMITIVE_MODE_LINE_STRIP, GX2_PRIMITIVE_MODE_TRIANGLES, GX2_PRIMITIVE_MODE_TRIANGLE_STRIP,
	GX2_PRIMITIVE_MODE_INVALID, GX2_PRIMITIVE_MODE_INVALID, GX2_PRIMITIVE_MODE_INVALID, GX2_PRIMITIVE_MODE_INVALID, GX2_PRIMITIVE_MODE_INVALID, GX2_PRIMITIVE_MODE_INVALID,
};

static const GX2BlendCombineMode blendOpToGX2[] = {
	GX2_BLEND_COMBINE_MODE_ADD, GX2_BLEND_COMBINE_MODE_SUB, GX2_BLEND_COMBINE_MODE_REV_SUB, GX2_BLEND_COMBINE_MODE_MIN, GX2_BLEND_COMBINE_MODE_MAX,
};

static const GX2BlendMode blendToGX2[] = {
	GX2_BLEND_MODE_ZERO, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_SRC_COLOR, GX2_BLEND_MODE_INV_SRC_COLOR, GX2_BLEND_MODE_DST_COLOR, GX2_BLEND_MODE_INV_DST_COLOR, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_MODE_DST_ALPHA, GX2_BLEND_MODE_INV_DST_ALPHA, GX2_BLEND_MODE_BLEND_FACTOR, GX2_BLEND_MODE_INV_BLEND_FACTOR, GX2_BLEND_MODE_BLEND_FACTOR, GX2_BLEND_MODE_INV_BLEND_FACTOR, GX2_BLEND_MODE_SRC1_COLOR, GX2_BLEND_MODE_INV_SRC1_COLOR, GX2_BLEND_MODE_SRC1_ALPHA, GX2_BLEND_MODE_INV_SRC1_ALPHA,
};

static const GX2LogicOp logicOpToGX2[] = {
	GX2_LOGIC_OP_CLEAR, GX2_LOGIC_OP_SET, GX2_LOGIC_OP_COPY, GX2_LOGIC_OP_INV_COPY, GX2_LOGIC_OP_NOP, GX2_LOGIC_OP_INV, GX2_LOGIC_OP_AND, GX2_LOGIC_OP_NOT_AND, GX2_LOGIC_OP_OR, GX2_LOGIC_OP_NOR, GX2_LOGIC_OP_XOR, GX2_LOGIC_OP_EQUIV, GX2_LOGIC_OP_REV_AND, GX2_LOGIC_OP_INV_AND, GX2_LOGIC_OP_REV_OR, GX2_LOGIC_OP_INV_OR,
};

static const GX2TexClampMode taddrToGX2[] = {
	GX2_TEX_CLAMP_MODE_WRAP,
	GX2_TEX_CLAMP_MODE_MIRROR,
	GX2_TEX_CLAMP_MODE_CLAMP,
	GX2_TEX_CLAMP_MODE_CLAMP_BORDER,
};

static GX2SurfaceFormat dataFormatToGX2SurfaceFormat(DataFormat format) {
	switch (format) {
	case DataFormat::R8_UNORM: return GX2_SURFACE_FORMAT_UNORM_R8;
	case DataFormat::R8G8_UNORM: return GX2_SURFACE_FORMAT_UNORM_R8_G8;
	case DataFormat::R32_FLOAT: return GX2_SURFACE_FORMAT_FLOAT_R32;
	case DataFormat::R32G32_FLOAT: return GX2_SURFACE_FORMAT_FLOAT_R32_G32;
	case DataFormat::R32G32B32A32_FLOAT: return GX2_SURFACE_FORMAT_FLOAT_R32_G32_B32_A32;
	case DataFormat::A4R4G4B4_UNORM_PACK16: return GX2_SURFACE_FORMAT_UNORM_R4_G4_B4_A4;
	case DataFormat::A1R5G5B5_UNORM_PACK16: return GX2_SURFACE_FORMAT_UNORM_A1_B5_G5_R5;
	case DataFormat::R5G5B5A1_UNORM_PACK16: return GX2_SURFACE_FORMAT_UNORM_R5_G5_B5_A1;
	case DataFormat::R5G6B5_UNORM_PACK16: return GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
	case DataFormat::R8G8B8_UNORM:
	case DataFormat::R8G8B8A8_UNORM:
	case DataFormat::B8G8R8A8_UNORM: return GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
	case DataFormat::R8G8B8A8_UNORM_SRGB: return GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;
	case DataFormat::R16_FLOAT: return GX2_SURFACE_FORMAT_FLOAT_R16;
	case DataFormat::R16G16_FLOAT: return GX2_SURFACE_FORMAT_FLOAT_R16_G16;
	case DataFormat::R16G16B16A16_FLOAT: return GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16;
	case DataFormat::D16: return GX2_SURFACE_FORMAT_UNORM_D16;
	case DataFormat::D24_S8: return GX2_SURFACE_FORMAT_UNORM_D24_S8;
	case DataFormat::D32F: return GX2_SURFACE_FORMAT_FLOAT_D32;
	case DataFormat::D32F_S8: return GX2_SURFACE_FORMAT_FLOAT_D32_UINT_S8_X24;
	default: return GX2_SURFACE_FORMAT_INVALID;
	}
}

static u32 dataFormatToGX2SurfaceCompSelect(DataFormat format) {
	switch (format) {
	case DataFormat::R8_UNORM:
	case DataFormat::R16_FLOAT:
	case DataFormat::R32_FLOAT: return GX2_COMP_SEL(_r, _0, _0, _1);
	case DataFormat::R8G8_UNORM:
	case DataFormat::R16G16_FLOAT:
	case DataFormat::R32G32_FLOAT: return GX2_COMP_SEL(_r, _g, _0, _1);
	case DataFormat::R8G8B8_UNORM:
	case DataFormat::R5G6B5_UNORM_PACK16: return GX2_COMP_SEL(_r, _g, _b, _1);
	case DataFormat::B8G8R8A8_UNORM:
	case DataFormat::B8G8R8A8_UNORM_SRGB: return GX2_COMP_SEL(_b, _g, _r, _a);
	default: return GX2_COMP_SEL(_r, _g, _b, _a);
	}
}

static u32 swizzleToCompSelect(TextureSwizzle swizzle, u32 base) {
	switch (swizzle) {
	case TextureSwizzle::R8_AS_ALPHA: return GX2_COMP_SEL(_1, _1, _1, _r);
	case TextureSwizzle::R8_AS_GRAYSCALE: return GX2_COMP_SEL(_r, _r, _r, _1);
	case TextureSwizzle::R8_AS_PREMUL_ALPHA: return GX2_COMP_SEL(_r, _r, _r, _r);
	default: return base;
	}
}

static GX2AttribFormat dataFormatToGX2AttribFormat(DataFormat format) {
	switch (format) {
	case DataFormat::R8_UNORM: return GX2_ATTRIB_FORMAT_UNORM_8;
	case DataFormat::R8G8_UNORM: return GX2_ATTRIB_FORMAT_UNORM_8_8;
	case DataFormat::B8G8R8A8_UNORM:
	case DataFormat::R8G8B8A8_UNORM: return GX2_ATTRIB_FORMAT_UNORM_8_8_8_8;
	case DataFormat::R8G8B8A8_UINT: return GX2_ATTRIB_FORMAT_UINT_8_8_8_8;
	case DataFormat::R8G8B8A8_SNORM: return GX2_ATTRIB_FORMAT_SNORM_8_8_8_8;
	case DataFormat::R8G8B8A8_SINT: return GX2_ATTRIB_FORMAT_SINT_8_8_8_8;
	case DataFormat::R32_FLOAT: return GX2_ATTRIB_FORMAT_FLOAT_32;
	case DataFormat::R32G32_FLOAT: return GX2_ATTRIB_FORMAT_FLOAT_32_32;
	case DataFormat::R32G32B32_FLOAT: return GX2_ATTRIB_FORMAT_FLOAT_32_32_32;
	case DataFormat::R32G32B32A32_FLOAT: return GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32;
	default: return (GX2AttribFormat)-1;
	}
}

static u32 dataFormatToGX2AttribCompSelect(DataFormat format) {
	switch (format) {
	case DataFormat::R8_UNORM:
	case DataFormat::R32_FLOAT: return GX2_COMP_SEL(_x, _0, _0, _1);
	case DataFormat::R8G8_UNORM:
	case DataFormat::R32G32_FLOAT: return GX2_COMP_SEL(_x, _y, _0, _1);
	case DataFormat::R32G32B32_FLOAT: return GX2_COMP_SEL(_x, _y, _z, _1);
	case DataFormat::B8G8R8A8_UNORM: return GX2_COMP_SEL(_b, _g, _r, _a);
	// byte attributes in memory order r, g, b, a: with the default endian swap they arrive reversed
	case DataFormat::R8G8B8A8_UNORM:
	case DataFormat::R8G8B8A8_SNORM:
	case DataFormat::R8G8B8A8_UINT:
	case DataFormat::R8G8B8A8_SINT: return GX2_COMP_SEL(_a, _b, _g, _r);
	default: return GX2_COMP_SEL(_x, _y, _z, _w);
	}
}

// Swaps 32-bit words for the GPU (uniform blocks).
static void CopySwap32(void *dst, const void *src, size_t size) {
	const u32 *s = (const u32 *)src;
	u32 *d = (u32 *)dst;
	for (size_t n = size >> 2; n; n--)
		*d++ = __builtin_bswap32(*s++);
}

class GX2ShaderModule : public ShaderModule {
public:
	explicit GX2ShaderModule(ShaderStage stage) : stage_(stage) {}
	~GX2ShaderModule() {
		if (stage_ == ShaderStage::Vertex)
			GX2FreeCompiledShader(&vs);
		else
			GX2FreeCompiledShader(&ps);
	}
	ShaderStage GetStage() const override { return stage_; }

	ShaderStage stage_;
	GX2VertexShader vs{};
	GX2PixelShader ps{};
};

class GX2Buffer : public Buffer {
public:
	GX2Buffer(size_t size, uint32_t usageFlags) : size_(size) {
		int align;
		if (usageFlags & VERTEXDATA) {
			align = GX2_VERTEX_BUFFER_ALIGNMENT;
			invMode_ = GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER;
		} else if (usageFlags & INDEXDATA) {
			align = GX2_INDEX_BUFFER_ALIGNMENT;
			invMode_ = GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER;
		} else {
			if (usageFlags & UNIFORM)
				needSwap_ = true;
			size_ = (size_ + 0x3F) & ~0x3F;
			align = GX2_UNIFORM_BLOCK_ALIGNMENT;
			invMode_ = GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK;
		}
		data_ = (u8 *)MEM2_alloc(size_, align);
	}
	~GX2Buffer() { MEM2_free(data_); }

	size_t size_;
	u8 *data_;
	GX2InvalidateMode invMode_;
	bool needSwap_ = false;
};

class GX2DepthStencilState : public DepthStencilState {
public:
	explicit GX2DepthStencilState(const DepthStencilStateDesc &d) : desc(d) {
		const StencilSetup &s = d.stencil;
		GX2InitDepthStencilControlReg(&reg, d.depthTestEnabled, d.depthWriteEnabled, compareToGX2[(int)d.depthCompare], d.stencilEnabled, d.stencilEnabled,
			compareToGX2[(int)s.compareOp], stencilOpToGX2[(int)s.passOp], stencilOpToGX2[(int)s.depthFailOp], stencilOpToGX2[(int)s.failOp],
			compareToGX2[(int)s.compareOp], stencilOpToGX2[(int)s.passOp], stencilOpToGX2[(int)s.depthFailOp], stencilOpToGX2[(int)s.failOp]);
	}
	DepthStencilStateDesc desc;
	GX2DepthStencilControlReg reg;
};

class GX2BlendState : public BlendState {
public:
	explicit GX2BlendState(const BlendStateDesc &desc) {
		GX2InitBlendControlReg(&reg, GX2_RENDER_TARGET_0, blendToGX2[(int)desc.srcCol], blendToGX2[(int)desc.dstCol], blendOpToGX2[(int)desc.eqCol],
			true, blendToGX2[(int)desc.srcAlpha], blendToGX2[(int)desc.dstAlpha], blendOpToGX2[(int)desc.eqAlpha]);
		GX2InitColorControlReg(&colorReg, desc.logicEnabled ? logicOpToGX2[(int)desc.logicOp] : GX2_LOGIC_OP_COPY, desc.enabled ? 0x01 : 0x00, false, desc.colorMask != 0);
		GX2InitTargetChannelMasksReg(&maskReg, (GX2ChannelMask)desc.colorMask, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
			(GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
	}
	GX2BlendControlReg reg;
	GX2ColorControlReg colorReg;
	GX2TargetChannelMaskReg maskReg;
};

class GX2RasterState : public RasterState {
public:
	explicit GX2RasterState(const RasterStateDesc &desc) {
		frontFace = desc.frontFace == Facing::CW ? GX2_FRONT_FACE_CW : GX2_FRONT_FACE_CCW;
		cullFront = desc.cull == CullMode::FRONT || desc.cull == CullMode::FRONT_AND_BACK;
		cullBack = desc.cull == CullMode::BACK || desc.cull == CullMode::FRONT_AND_BACK;
	}
	GX2FrontFace frontFace;
	BOOL cullFront;
	BOOL cullBack;
};

class GX2SamplerState : public SamplerState {
public:
	explicit GX2SamplerState(const SamplerStateDesc &desc) {
		static const GX2TexBorderType borderColorToGX2[] = {
			GX2_TEX_BORDER_TYPE_TRANSPARENT_BLACK,
			GX2_TEX_BORDER_TYPE_TRANSPARENT_BLACK,
			GX2_TEX_BORDER_TYPE_BLACK,
			GX2_TEX_BORDER_TYPE_WHITE,
		};
		GX2InitSampler(&sampler, taddrToGX2[(int)desc.wrapU], (GX2TexXYFilterMode)desc.magFilter);
		GX2InitSamplerBorderType(&sampler, borderColorToGX2[(int)desc.borderColor]);
		GX2InitSamplerClamping(&sampler, taddrToGX2[(int)desc.wrapU], taddrToGX2[(int)desc.wrapV], taddrToGX2[(int)desc.wrapW]);
		if (desc.shadowCompareEnabled)
			GX2InitSamplerDepthCompare(&sampler, compareToGX2[(int)desc.shadowCompareFunc]);
		GX2InitSamplerLOD(&sampler, 0.0f, 16.0f, 0.0f);
		GX2InitSamplerXYFilter(&sampler, (GX2TexXYFilterMode)desc.magFilter, (GX2TexXYFilterMode)desc.minFilter, GX2_TEX_ANISO_RATIO_NONE);
		GX2InitSamplerZMFilter(&sampler, (GX2TexZFilterMode)((int)desc.mipFilter + 1), (GX2TexMipFilterMode)((int)desc.mipFilter + 1));
	}
	GX2Sampler sampler{};
};

class GX2InputLayout : public InputLayout {
public:
	explicit GX2InputLayout(const InputLayoutDesc &desc) : stride(desc.stride) {
		std::vector<GX2AttribStream> streams;
		for (const AttributeDesc &a : desc.attributes) {
			GX2AttribStream el{};
			el.location = a.location;
			el.buffer = 0;
			el.offset = a.offset;
			el.format = dataFormatToGX2AttribFormat(a.format);
			el.type = GX2_ATTRIB_INDEX_PER_VERTEX;
			el.aluDivisor = 0;
			el.mask = dataFormatToGX2AttribCompSelect(a.format);
			el.endianSwap = GX2_ENDIAN_SWAP_DEFAULT;
			streams.push_back(el);
		}
		fs.size = GX2CalcFetchShaderSizeEx((u32)streams.size(), GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
		fs.program = (u8 *)MEM2_alloc(fs.size, GX2_SHADER_ALIGNMENT);
		GX2InitFetchShaderEx(&fs, (uint8_t *)fs.program, (u32)streams.size(), streams.data(), GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, fs.program, fs.size);
	}
	~GX2InputLayout() { MEM2_free(fs.program); }
	int stride;
	GX2FetchShader fs{};
};

class GX2Pipeline : public Pipeline {
public:
	explicit GX2Pipeline(const PipelineDesc &desc) {
		prim = primToGX2[(int)desc.prim];
		input = (GX2InputLayout *)desc.inputLayout;
		depthStencil = (GX2DepthStencilState *)desc.depthStencil;
		blend = (GX2BlendState *)desc.blend;
		raster = (GX2RasterState *)desc.raster;
		input->AddRef();
		depthStencil->AddRef();
		blend->AddRef();
		raster->AddRef();
		for (ShaderModule *shader : desc.shaders) {
			if (shader->GetStage() == ShaderStage::Vertex)
				vs = (GX2ShaderModule *)shader;
			else if (shader->GetStage() == ShaderStage::Fragment)
				ps = (GX2ShaderModule *)shader;
			else
				continue;
			shader->AddRef();
		}
		if (desc.uniformDesc && desc.uniformDesc->uniformBufferSize) {
			dynamicUniformsSize = desc.uniformDesc->uniformBufferSize;
			dynamicUniforms = new GX2Buffer(dynamicUniformsSize, BufferUsageFlag::DYNAMIC | BufferUsageFlag::UNIFORM);
		}
	}
	~GX2Pipeline() {
		input->Release();
		depthStencil->Release();
		blend->Release();
		raster->Release();
		if (vs)
			vs->Release();
		if (ps)
			ps->Release();
		if (dynamicUniforms)
			dynamicUniforms->Release();
	}
	GX2PrimitiveMode prim;
	GX2ShaderModule *vs = nullptr;
	GX2ShaderModule *ps = nullptr;
	GX2InputLayout *input;
	GX2DepthStencilState *depthStencil;
	GX2BlendState *blend;
	GX2RasterState *raster;
	GX2Buffer *dynamicUniforms = nullptr;
	size_t dynamicUniformsSize = 0;
	// UpdateDynamicUniformBuffer copies into the frame's upload ring (the GPU reads uniform blocks when a draw runs, so
	// one buffer written in place gave every draw of the frame the last values); the last values are kept here and
	// uploaded again on the pipeline's first use in a later frame
	std::vector<u8> uniformShadow;
	const u8 *uniforms = nullptr;
	uint32_t uniformsFrame = 0;
};

class GX2TextureObject : public Texture {
public:
	explicit GX2TextureObject(const TextureDesc &desc) {
		width_ = desc.width;
		height_ = desc.height;
		depth_ = 1;
		format_ = desc.format;
		tex.surface.width = desc.width;
		tex.surface.height = desc.height;
		tex.surface.depth = 1;
		tex.surface.mipLevels = 1;
		tex.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
		tex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
		tex.surface.use = GX2_SURFACE_USE_TEXTURE;
		tex.viewNumSlices = 1;
		tex.viewNumMips = 1;
		tex.surface.format = dataFormatToGX2SurfaceFormat(desc.format);
		tex.compMap = swizzleToCompSelect(desc.swizzle, dataFormatToGX2SurfaceCompSelect(desc.format));
		GX2CalcSurfaceSizeAndAlignment(&tex.surface);
		GX2InitTextureRegs(&tex);
		tex.surface.image = MEM2_alloc(tex.surface.imageSize, tex.surface.alignment);
		_assert_(tex.surface.image);
		if (!desc.initData.empty())
			Upload(desc.initData[0], desc.initDataCallback);
	}
	~GX2TextureObject() { MEM2_free(tex.surface.image); }

	// level 0 only (thin3d's own textures: UI, fonts, post-processing lookup tables)
	void Upload(const uint8_t *data, TextureCallback callback) {
		const int bpp = (int)DataFormatSizeInBytes(format_);
		const uint32_t byteStride = tex.surface.pitch * bpp;
		u8 *dst = (u8 *)tex.surface.image;
		if (callback && callback(dst, data, width_, height_, 1, byteStride, byteStride * height_)) {
			// written in place
		} else if (data) {
			for (int y = 0; y < height_; y++)
				memcpy(dst + y * byteStride, data + y * width_ * bpp, width_ * bpp);
		}
		// 16-bit formats: the GPU reads little-endian 16-bit texels
		if (bpp == 2) {
			u16 *p = (u16 *)dst;
			for (uint32_t n = tex.surface.imageSize / 2; n; n--, p++)
				*p = __builtin_bswap16(*p);
		}
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, tex.surface.image, tex.surface.imageSize);
	}

	GX2Texture tex{};
};


class GX2Framebuffer : public Framebuffer {
public:
	explicit GX2Framebuffer(const FramebufferDesc &desc) : tag_(desc.tag ? desc.tag : "") {
		width_ = desc.width;
		height_ = desc.height;
		colorBuffer.surface.width = desc.width;
		colorBuffer.surface.height = desc.height;
		colorBuffer.surface.depth = 1;
		colorBuffer.surface.mipLevels = 1;
		colorBuffer.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
		colorBuffer.surface.tileMode = GX2_TILE_MODE_DEFAULT;
		colorBuffer.surface.use = (GX2SurfaceUse)(GX2_SURFACE_USE_COLOR_BUFFER | GX2_SURFACE_USE_TEXTURE);
		colorBuffer.surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
		colorBuffer.viewNumSlices = 1;
		GX2CalcSurfaceSizeAndAlignment(&colorBuffer.surface);
		GX2InitColorBufferRegs(&colorBuffer);
		colorInMem1 = AllocSurface(&colorBuffer.surface);
		GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, colorBuffer.surface.image, colorBuffer.surface.imageSize);

		colorTexture.surface = colorBuffer.surface;
		colorTexture.compMap = GX2_COMP_SEL(_r, _g, _b, _a);
		colorTexture.viewNumSlices = 1;
		colorTexture.viewNumMips = 1;
		GX2InitTextureRegs(&colorTexture);

		if (desc.z_stencil) {
			depthBuffer.surface.width = desc.width;
			depthBuffer.surface.height = desc.height;
			depthBuffer.surface.depth = 1;
			depthBuffer.surface.mipLevels = 1;
			depthBuffer.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
			depthBuffer.surface.tileMode = GX2_TILE_MODE_DEFAULT;
			depthBuffer.surface.use = (GX2SurfaceUse)(GX2_SURFACE_USE_DEPTH_BUFFER | GX2_SURFACE_USE_TEXTURE);
			depthBuffer.surface.format = GX2_SURFACE_FORMAT_UNORM_D24_S8;
			depthBuffer.viewNumSlices = 1;
			GX2CalcSurfaceSizeAndAlignment(&depthBuffer.surface);
			depthBuffer.depthClear = 1.0f;
			GX2InitDepthBufferRegs(&depthBuffer);
			depthInMem1 = AllocSurface(&depthBuffer.surface);
			GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER, depthBuffer.surface.image, depthBuffer.surface.imageSize);

			depthTexture.surface = depthBuffer.surface;
			depthTexture.compMap = GX2_COMP_SEL(_x, _y, _0, _0);
			depthTexture.viewNumSlices = 1;
			depthTexture.viewNumMips = 1;
			GX2InitTextureRegs(&depthTexture);
		}
	}
	~GX2Framebuffer() {
		FreeSurface(colorBuffer.surface.image, colorInMem1);
		if (depthBuffer.surface.image)
			FreeSurface(depthBuffer.surface.image, depthInMem1);
	}
	const char *Tag() const override { return tag_.c_str(); }
	void UpdateTag(const char *tag) override { tag_ = tag ? tag : ""; }

	// MEM1 (eDRAM) when it fits, else MEM2
	static bool AllocSurface(GX2Surface *s) {
		s->image = MEM1_alloc(s->imageSize, s->alignment);
		if (s->image)
			return true;
		s->image = MEM2_alloc(s->imageSize, s->alignment);
		_assert_(s->image);
		return false;
	}
	static void FreeSurface(void *image, bool mem1) {
		if (mem1)
			MEM1_free(image);
		else
			MEM2_free(image);
	}

	GX2ColorBuffer colorBuffer{};
	GX2DepthBuffer depthBuffer{};
	GX2Texture colorTexture{};
	GX2Texture depthTexture{};
	bool colorInMem1 = false, depthInMem1 = false;
	std::string tag_;
};

class GX2DrawContext : public DrawContext {
public:
	GX2DrawContext(GX2ContextState *contextState, GX2ColorBuffer *colorBuffer, GX2DepthBuffer *depthBuffer);
	~GX2DrawContext();

	const DeviceCaps &GetDeviceCaps() const override { return caps_; }
	uint32_t GetSupportedShaderLanguages() const override { return (uint32_t)ShaderLanguage::GLSL_VULKAN; }
	uint32_t GetDataFormatSupport(DataFormat fmt) const override;

	InputLayout *CreateInputLayout(const InputLayoutDesc &desc) override { return new GX2InputLayout(desc); }
	DepthStencilState *CreateDepthStencilState(const DepthStencilStateDesc &desc) override { return new GX2DepthStencilState(desc); }
	BlendState *CreateBlendState(const BlendStateDesc &desc) override { return new GX2BlendState(desc); }
	SamplerState *CreateSamplerState(const SamplerStateDesc &desc) override { return new GX2SamplerState(desc); }
	RasterState *CreateRasterState(const RasterStateDesc &desc) override { return new GX2RasterState(desc); }
	Buffer *CreateBuffer(size_t size, uint32_t usageFlags) override { return new GX2Buffer(size, usageFlags); }
	Pipeline *CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) override;
	Texture *CreateTexture(const TextureDesc &desc) override { return new GX2TextureObject(desc); }
	ShaderModule *CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag) override;
	Framebuffer *CreateFramebuffer(const FramebufferDesc &desc) override { return new GX2Framebuffer(desc); }

	void UpdateBuffer(Buffer *buffer, const uint8_t *data, size_t offset, size_t size, UpdateBufferFlags flags) override;
	void UpdateTextureLevels(Texture *texture, const uint8_t **data, TextureCallback initDataCallback, int numLevels) override {
		((GX2TextureObject *)texture)->Upload(data ? data[0] : nullptr, initDataCallback);
	}

	void CopyFramebufferImage(Framebuffer *src, int level, int x, int y, int z, Framebuffer *dst, int dstLevel, int dstX, int dstY, int dstZ, int width, int height, int depth, Aspect aspects, const char *tag) override;
	bool BlitFramebuffer(Framebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, Framebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, Aspect aspects, FBBlitFilter filter, const char *tag) override {
		return false;  // the callers fall back to a draw
	}
	bool CopyFramebufferToMemory(Framebuffer *src, Aspect aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, ReadbackMode mode, const char *tag) override;

	void BindFramebufferAsRenderTarget(Framebuffer *fbo, const RenderPassInfo &rp, const char *tag) override;
	void BindFramebufferAsTexture(Framebuffer *fbo, int binding, Aspect aspect, int layer) override;
	void GetFramebufferDimensions(Framebuffer *fbo, int *w, int *h) override;

	void SetScissorRect(int left, int top, int width, int height) override;
	void SetViewport(const Viewport &viewport) override {
		GX2SetViewport(viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height, viewport.MinDepth, viewport.MaxDepth);
	}
	void SetBlendFactor(float color[4]) override {
		GX2SetBlendConstantColor(color[0], color[1], color[2], color[3]);
	}
	void SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask) override {
		::g_wiiuThin3dBindGen++;  // the draw path must send its depth-stencil state again
		GX2SetStencilMask(compareMask, writeMask, refValue, compareMask, writeMask, refValue);
	}

	void BindSamplerStates(int start, int count, SamplerState **states) override;
	void BindTextures(int start, int count, Texture **textures, TextureBindFlags flags) override;
	void BindNativeTexture(int index, void *nativeTexture) override;
	void BindVertexBuffer(Buffer *vertexBuffer, int offset) override;
	void BindIndexBuffer(Buffer *indexBuffer, int offset) override;
	void BindPipeline(Pipeline *pipeline) override;
	void UpdateDynamicUniformBuffer(const void *ub, size_t size) override;
	void Invalidate(InvalidationFlags flags) override;

	void Draw(int vertexCount, int offset) override;
	void DrawIndexed(int indexCount, int offset) override;
	void DrawUP(const void *vdata, int vertexCount) override;
	void DrawIndexedUP(const void *vdata, int vertexCount, const void *idata, int indexCount) override;
	void DrawIndexedClippedBatchUP(const void *vdata, int vertexCount, const void *idata, int indexCount, Slice<ClippedDraw> draws, const void *ub, size_t ubSize) override;
	void Clear(Aspect aspects, uint32_t colorval, float depthVal, int stencilVal) override;

	void BeginFrame(DebugFlags debugFlags) override;
	void EndFrame() override;
	void Present(PresentMode presentMode) override;
	PresentMode GetCurrentPresentMode() const override { return PresentMode::FIFO; }
	int GetFrameCount() override { return frameCount_; }

	std::string GetInfoString(InfoField info) const override {
		switch (info) {
		case InfoField::APIVERSION: return "GX2";
		case InfoField::VENDORSTRING: return "AMD";
		case InfoField::VENDOR: return "AMD";
		case InfoField::DRIVER: return "wut";
		case InfoField::SHADELANGVERSION: return "GLSL (CafeGLSL)";
		case InfoField::APINAME: return "GX2";
		default: return "?";
		}
	}
	uint64_t GetNativeObject(NativeObject obj, void *srcObject) override {
		switch (obj) {
		case NativeObject::CONTEXT: return (uintptr_t)contextState_;
		case NativeObject::BACKBUFFER_COLOR_VIEW: return (uintptr_t)curColor_;
		case NativeObject::BACKBUFFER_DEPTH_VIEW: return (uintptr_t)curDepth_;
		default: return 0;
		}
	}
	void HandleEvent(Event ev, int width, int height, void *param1, void *param2) override {}
	void SetInvalidationCallback(InvalidationCallback callback) override { invalidationCallback_ = callback; }

	void SetPresentCallback(std::function<void()> present) { present_ = std::move(present); }

	// GX2 state that the GPU backend changes behind thin3d's back (it draws directly): restore ours
	void RestoreState() {
		GX2SetContextState(contextState_);
		GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
		curPipeline_ = nullptr;
	}

private:
	void ApplyPipeline();
	void PushUP(const void *data, size_t size, void **out);

	DeviceCaps caps_{};
	GX2ContextState *contextState_;
	GX2ColorBuffer *backColor_;
	GX2DepthBuffer *backDepth_;
	GX2ColorBuffer *curColor_;
	GX2DepthBuffer *curDepth_;
	void *readbackBuf_ = nullptr;  // CopyFramebufferToMemory's linear copy, kept between calls
	u32 readbackSize_ = 0;
	GX2Pipeline *curPipeline_ = nullptr;
	GX2Pipeline *appliedPipeline_ = nullptr;
	const void *indexData_ = nullptr;
	int frameCount_ = FRAME_TIME_HISTORY_LENGTH;
	InvalidationCallback invalidationCallback_;
	std::function<void()> present_;

	// upload ring for DrawUP & co. and the dynamic uniforms: each frame writes its half (the render thread may still run
	// the previous frame); a frame that fills its half waits for the GPU before starting over
	u8 *PushRing(const void *data, size_t size, GX2InvalidateMode mode, bool swap32);
	void PushUniforms(GX2Pipeline *p);
	u8 *upRing_ = nullptr;
	size_t upRingSize_ = 4 * 1024 * 1024;
	size_t upRingPos_ = 0;
	u8 *upHalf_ = nullptr;
	uint32_t frameId_ = 1;
};

GX2DrawContext::GX2DrawContext(GX2ContextState *contextState, GX2ColorBuffer *colorBuffer, GX2DepthBuffer *depthBuffer)
	: contextState_(contextState), backColor_(colorBuffer), backDepth_(depthBuffer), curColor_(colorBuffer), curDepth_(depthBuffer) {
	caps_.vendor = GPUVendor::VENDOR_AMD;
	caps_.maxTextureSize = 8192;
	caps_.coordConvention = CoordConvention::Direct3D11;
	caps_.preferredDepthBufferFormat = DataFormat::D24_S8;
	caps_.depthRangeMinusOneToOne = false;
	caps_.geometryShaderSupported = false;
	caps_.tesselationShaderSupported = false;
	caps_.dualSourceBlend = false;  // CafeGLSL has no index = 1 outputs
	caps_.logicOpSupported = true;
	caps_.framebufferCopySupported = true;
	caps_.framebufferBlitSupported = false;
	caps_.framebufferDepthCopySupported = true;
	caps_.framebufferDepthBlitSupported = false;
	caps_.textureNPOTFullySupported = true;
	caps_.fragmentShaderInt32Supported = true;
	caps_.fragmentShaderDepthWriteSupported = true;
	caps_.blendMinMaxSupported = true;
	caps_.textureDepthSupported = true;
	caps_.multiSampleLevelsMask = 1;
	caps_.provokingVertexLast = false;
	caps_.presentMaxInterval = 1;
	caps_.presentModesSupported = PresentMode::FIFO;
	caps_.deviceName = "GX2 (Latte)";

	shaderLanguageDesc_.Init(GLSL_VULKAN);
	// Generated shaders feed positions through a vertex buffer instead of gl_VertexIndex (the stencil upload VS
	// failed to compile with it in CafeGLSL)
	shaderLanguageDesc_.vertexIndex = false;
	// GX2 clip space has +Y up like D3D11, so the internal 2D passes (Draw2D, stencil upload, depth copy) flip Y the way
	// D3D11's do (ShaderWriter::EndVSMain). Without it, frames uploaded with DrawPixels (God of War's movies) and raster
	// blits landed upside down in the framebuffer.
	shaderLanguageDesc_.viewportYSign = "-";

	upRing_ = (u8 *)MEM2_alloc(upRingSize_, GX2_UNIFORM_BLOCK_ALIGNMENT);  // 256: slots serve as uniform blocks too
	upHalf_ = upRing_;
	CreatePresets();
}

GX2DrawContext::~GX2DrawContext() {
	DestroyPresets();
	MEM2_free(upRing_);
	if (readbackBuf_)
		MEM2_free(readbackBuf_);
}

ShaderModule *GX2DrawContext::CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag) {
	if (language != GLSL_VULKAN) {
		ERROR_LOG(Log::G3D, "GX2: unsupported shader language %d for %s", (int)language, tag);
		return nullptr;
	}
	std::string src((const char *)data, dataSize);
	GX2ShaderModule *m = new GX2ShaderModule(stage);
	bool ok = false;
	if (stage == ShaderStage::Vertex)
		ok = GX2CompileGLSL(src.c_str(), &m->vs, tag ? tag : "thin3d vs");
	else if (stage == ShaderStage::Fragment)
		ok = GX2CompileGLSL(src.c_str(), &m->ps, tag ? tag : "thin3d ps");
	if (!ok) {
		m->Release();
		return nullptr;
	}
	return m;
}

Pipeline *GX2DrawContext::CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) {
	return new GX2Pipeline(desc);
}

void GX2DrawContext::UpdateBuffer(Buffer *buffer_, const uint8_t *data, size_t offset, size_t size, UpdateBufferFlags flags) {
	GX2Buffer *buffer = (GX2Buffer *)buffer_;
	if (buffer->needSwap_ && !(offset & 3) && !(size & 3))
		CopySwap32(buffer->data_ + offset, data, size);
	else
		memcpy(buffer->data_ + offset, data, size);
	GX2Invalidate(buffer->invMode_, buffer->data_ + offset, size);
}

void GX2DrawContext::UpdateDynamicUniformBuffer(const void *ub, size_t size) {
	if (!curPipeline_ || !curPipeline_->dynamicUniforms || curPipeline_->dynamicUniformsSize < size) {
		ERROR_LOG(Log::G3D, "GX2: UpdateDynamicUniformBuffer without a pipeline with %d bytes of uniforms", (int)size);
		return;
	}
	GX2Pipeline *p = curPipeline_;
	p->uniformShadow.assign((const u8 *)ub, (const u8 *)ub + size);
	PushUniforms(p);
}

void GX2DrawContext::PushUniforms(GX2Pipeline *p) {
	p->uniforms = PushRing(p->uniformShadow.data(), p->uniformShadow.size(), GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, true);
	p->uniformsFrame = frameId_;
}

void GX2DrawContext::Invalidate(InvalidationFlags flags) {
	if (flags & InvalidationFlags::CACHED_RENDER_STATE)
		RestoreState();
}

void GX2DrawContext::BindPipeline(Pipeline *pipeline) {
	curPipeline_ = (GX2Pipeline *)pipeline;
}

void GX2DrawContext::ApplyPipeline() {
	GX2Pipeline *p = curPipeline_;
	if (!p)
		return;
	::g_wiiuThin3dBindGen++;  // thin3d binds its own shaders and uniform blocks (WiiU/GX2Queue.h)
	GX2SetFetchShader(&p->input->fs);
	if (p->vs)
		GX2SetVertexShader(&p->vs->vs);
	if (p->ps)
		GX2SetPixelShader(&p->ps->ps);
	GX2SetBlendControlReg(&p->blend->reg);
	GX2SetColorControlReg(&p->blend->colorReg);
	GX2SetTargetChannelMasksReg(&p->blend->maskReg);
	GX2SetDepthStencilControlReg(&p->depthStencil->reg);
	GX2SetCullOnlyControl(p->raster->frontFace, p->raster->cullFront, p->raster->cullBack);
	if (p->dynamicUniforms) {
		if (!p->uniformShadow.empty() && p->uniformsFrame != frameId_)
			PushUniforms(p);  // first use this frame: last frame's ring slot may be overwritten
		const void *ub = p->uniforms && !p->uniformShadow.empty() ? p->uniforms : p->dynamicUniforms->data_;
		// thin3d's uniform block is binding 0 in both stages (ShaderWriter's GLSL_VULKAN output)
		GX2SetVertexUniformBlock(0, (u32)p->dynamicUniforms->size_, ub);
		GX2SetPixelUniformBlock(0, (u32)p->dynamicUniforms->size_, ub);
	}
	appliedPipeline_ = p;
}

u8 *GX2DrawContext::PushRing(const void *data, size_t size, GX2InvalidateMode mode, bool swap32) {
	size_t aligned = (size + 0xFF) & ~(size_t)0xFF;
	if (upRingPos_ + aligned > upRingSize_ / 2) {
		GX2DrawDone();  // the GPU may still read this half's start (this frame's earlier draws)
		upRingPos_ = 0;
	}
	u8 *dst = upHalf_ + upRingPos_;
	if (swap32)
		CopySwap32(dst, data, size);
	else
		memcpy(dst, data, size);
	GX2Invalidate(mode, dst, size);
	upRingPos_ += aligned;
	return dst;
}

void GX2DrawContext::PushUP(const void *data, size_t size, void **out) {
	*out = PushRing(data, size, GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, false);
}

void GX2DrawContext::BindVertexBuffer(Buffer *buffer, int offset) {
	if (!buffer || !curPipeline_)
		return;
	GX2Buffer *vbo = (GX2Buffer *)buffer;
	GX2SetAttribBuffer(0, (u32)(vbo->size_ - offset), curPipeline_->input->stride, vbo->data_ + offset);
}

void GX2DrawContext::BindIndexBuffer(Buffer *indexBuffer, int offset) {
	indexData_ = indexBuffer ? ((GX2Buffer *)indexBuffer)->data_ + offset : nullptr;
}

void GX2DrawContext::Draw(int vertexCount, int offset) {
	if (!curPipeline_ || !vertexCount)
		return;
	ApplyPipeline();
	GX2DrawEx(curPipeline_->prim, vertexCount, offset, 1);
}

void GX2DrawContext::DrawIndexed(int indexCount, int offset) {
	if (!curPipeline_ || !indexData_ || !indexCount)
		return;
	ApplyPipeline();
	GX2DrawIndexedEx(curPipeline_->prim, indexCount, GX2_INDEX_TYPE_U16, (const u16 *)indexData_ + offset, 0, 1);
}

void GX2DrawContext::DrawUP(const void *vdata, int vertexCount) {
	if (!curPipeline_ || !vertexCount)
		return;
	const int stride = curPipeline_->input->stride;
	void *v;
	PushUP(vdata, (size_t)vertexCount * stride, &v);
	GX2SetAttribBuffer(0, vertexCount * stride, stride, v);
	ApplyPipeline();
	GX2DrawEx(curPipeline_->prim, vertexCount, 0, 1);
}

void GX2DrawContext::DrawIndexedUP(const void *vdata, int vertexCount, const void *idata, int indexCount) {
	if (!curPipeline_ || !vertexCount || !indexCount)
		return;
	const int stride = curPipeline_->input->stride;
	void *v, *i;
	PushUP(vdata, (size_t)vertexCount * stride, &v);
	PushUP(idata, (size_t)indexCount * sizeof(u16), &i);
	GX2SetAttribBuffer(0, vertexCount * stride, stride, v);
	ApplyPipeline();
	GX2DrawIndexedEx(curPipeline_->prim, indexCount, GX2_INDEX_TYPE_U16, i, 0, 1);
}

void GX2DrawContext::DrawIndexedClippedBatchUP(const void *vdata, int vertexCount, const void *idata, int indexCount, Slice<ClippedDraw> draws, const void *ub, size_t ubSize) {
	if (draws.is_empty() || !vertexCount || !indexCount)
		return;
	curPipeline_ = (GX2Pipeline *)draws[0].pipeline;
	const int stride = curPipeline_->input->stride;
	void *v, *idx;
	PushUP(vdata, (size_t)vertexCount * stride, &v);
	PushUP(idata, (size_t)indexCount * sizeof(u16), &idx);
	GX2SetAttribBuffer(0, vertexCount * stride, stride, v);
	UpdateDynamicUniformBuffer(ub, ubSize);
	ApplyPipeline();
	for (size_t n = 0; n < draws.size(); n++) {
		const ClippedDraw &d = draws[n];
		if (d.pipeline != curPipeline_) {
			curPipeline_ = (GX2Pipeline *)d.pipeline;
			UpdateDynamicUniformBuffer(ub, ubSize);
			ApplyPipeline();
		}
		if (d.bindTexture) {
			GX2TextureObject *t = (GX2TextureObject *)d.bindTexture;
			GX2SetPixelTexture(&t->tex, 0);
		} else if (d.bindFramebufferAsTex) {
			BindFramebufferAsTexture(d.bindFramebufferAsTex, 0, d.aspect, 0);
		} else if (d.bindNativeTexture) {
			GX2SetPixelTexture((GX2Texture *)d.bindNativeTexture, 0);
		}
		if (d.samplerState)
			GX2SetPixelSampler(&((GX2SamplerState *)d.samplerState)->sampler, 0);
		if (!d.indexCount)
			continue;  // a 0-count draw hangs the console GPU (DrawEngineGX2 skips them too)
		SetScissorRect(d.clipx, d.clipy, d.clipw, d.cliph);
		GX2DrawIndexedEx(curPipeline_->prim, d.indexCount, GX2_INDEX_TYPE_U16, (const u16 *)idx + d.indexOffset, 0, 1);
	}
}

uint32_t GX2DrawContext::GetDataFormatSupport(DataFormat fmt) const {
	uint32_t support = 0;
	if (dataFormatToGX2AttribFormat(fmt) != (GX2AttribFormat)-1)
		support |= FMT_INPUTLAYOUT;
	GX2SurfaceFormat sfmt = dataFormatToGX2SurfaceFormat(fmt);
	if (sfmt != GX2_SURFACE_FORMAT_INVALID) {
		if (DataFormatIsDepthStencil(fmt))
			support |= FMT_DEPTHSTENCIL | FMT_TEXTURE;
		else
			support |= FMT_TEXTURE | FMT_RENDERTARGET;
	}
	return support;
}

void GX2DrawContext::BindTextures(int start, int count, Texture **textures, TextureBindFlags flags) {
	for (int i = 0; i < count; i++) {
		GX2TextureObject *t = (GX2TextureObject *)textures[i];
		if (t && t->tex.surface.image)
			GX2SetPixelTexture(&t->tex, start + i);
	}
}

void GX2DrawContext::BindNativeTexture(int index, void *nativeTexture) {
	if (nativeTexture)
		GX2SetPixelTexture((GX2Texture *)nativeTexture, index);
}

void GX2DrawContext::BindSamplerStates(int start, int count, SamplerState **states) {
	for (int i = 0; i < count; i++) {
		GX2SamplerState *s = (GX2SamplerState *)states[i];
		if (s)
			GX2SetPixelSampler(&s->sampler, start + i);
	}
}

void GX2DrawContext::SetScissorRect(int left, int top, int width, int height) {
	// keep it inside the render target (GX2 would write outside otherwise)
	const int w = (int)curColor_->surface.width, h = (int)curColor_->surface.height;
	left = std::clamp(left, 0, w);
	top = std::clamp(top, 0, h);
	width = std::clamp(width, 0, w - left);
	height = std::clamp(height, 0, h - top);
	GX2SetScissor(left, top, width, height);
}

// See Clear: fast-cleared depth tiles read back as these fields, not the clear call's values.
static void SetDepthClearValues(GX2DepthBuffer *db, float depth, int stencil) {
	db->depthClear = depth;
	db->stencilClear = (uint32_t)stencil & 0xFF;
}

void GX2DrawContext::Clear(Aspect aspects, uint32_t colorval, float depthVal, int stencilVal) {
	float f[4];
	Uint8x4ToFloat4(f, colorval);
	int flags = 0;
	if (aspects & Aspect::DEPTH_BIT)
		flags |= GX2_CLEAR_FLAGS_DEPTH;
	if (aspects & Aspect::STENCIL_BIT)
		flags |= GX2_CLEAR_FLAGS_STENCIL;
	const bool color = (aspects & Aspect::COLOR_BIT);
	// GoW was gray on the console: the hardware's fast depth clear leaves tiles that read back as the
	// depth buffer's own depthClear/stencilClear fields (programmed by GX2SetDepthBuffer), not the clear call's values.
	// Ours were 0, so a cleared buffer read as depth 0: GoW's LEQUAL test failed everywhere (GTA's GEQUAL passed).
	// nullDC and Citra set depthClear to their clear value. Set them here; the buffer is rebound after the clear.
	// (GoW clears depth only through the render-pass clear, so BindFramebufferAsRenderTarget does it too.)
	if (flags && curDepth_)
		SetDepthClearValues(curDepth_, depthVal, stencilVal);
	if (color && flags && curDepth_)
		GX2ClearBuffersEx(curColor_, curDepth_, f[0], f[1], f[2], f[3], depthVal, stencilVal, (GX2ClearFlags)flags);
	else if (color)
		GX2ClearColor(curColor_, f[0], f[1], f[2], f[3]);
	else if (flags && curDepth_)
		GX2ClearDepthStencilEx(curDepth_, depthVal, stencilVal, (GX2ClearFlags)flags);
	// the clears change GPU state
	RestoreState();
	GX2SetColorBuffer(curColor_, GX2_RENDER_TARGET_0);
	if (curDepth_)
		GX2SetDepthBuffer(curDepth_);
}

void GX2DrawContext::BeginFrame(DebugFlags debugFlags) {
	RestoreState();
	// this frame's half of the upload ring (the render thread may still finish the previous frame, GX2Queue.h)
	upHalf_ = upRing_ + gx2q::FrameHalf() * (upRingSize_ / 2);
	upRingPos_ = 0;
	frameId_++;
	FrameTimeData &frameTimeData = frameTimeHistory_[frameCount_];
	frameTimeData.frameBegin = time_now_d();
	frameTimeData.afterFenceWait = frameTimeData.frameBegin;
}

void GX2DrawContext::EndFrame() {
	frameTimeHistory_[frameCount_].firstSubmit = time_now_d();
	curPipeline_ = nullptr;
}

void GX2DrawContext::Present(PresentMode presentMode) {
	// The swap itself (scan buffers, GX2SwapScanBuffers) is the platform's (GX2GraphicsContext::Present).
	frameTimeHistory_[frameCount_].queuePresent = time_now_d();
	if (present_)
		present_();
	RestoreState();
	curColor_ = backColor_;
	curDepth_ = backDepth_;
	frameCount_++;
}

void GX2DrawContext::CopyFramebufferImage(Framebuffer *srcfb, int level, int x, int y, int z, Framebuffer *dstfb, int dstLevel, int dstX, int dstY, int dstZ, int width, int height, int depth, Aspect aspects, const char *tag) {
	GX2Rect srcRegion = { x, y, x + width, y + height };
	GX2Point dstCoords = { dstX, dstY };
	GX2Surface *src, *dst;
	if (aspects & Aspect::COLOR_BIT) {
		src = &((GX2Framebuffer *)srcfb)->colorBuffer.surface;
		dst = &((GX2Framebuffer *)dstfb)->colorBuffer.surface;
		GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, src->image, src->imageSize);
	} else {
		src = &((GX2Framebuffer *)srcfb)->depthBuffer.surface;
		dst = &((GX2Framebuffer *)dstfb)->depthBuffer.surface;
		GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER, src->image, src->imageSize);
	}
	if (!src->image || !dst->image)
		return;
	GX2CopySurfaceEx(src, level, z, dst, dstLevel, dstZ, 1, &srcRegion, &dstCoords);
	RestoreState();
	GX2SetColorBuffer(curColor_, GX2_RENDER_TARGET_0);
	if (curDepth_)
		GX2SetDepthBuffer(curDepth_);
}

bool GX2DrawContext::CopyFramebufferToMemory(Framebuffer *src, Aspect aspect, int bx, int by, int bw, int bh, DataFormat format, void *pixels, int pixelStride, ReadbackMode mode, const char *tag) {
	if (aspect != Aspect::COLOR_BIT)
		return false;  // TODO: depth/stencil readback
	GX2Framebuffer *fb = (GX2Framebuffer *)src;
	GX2Surface *surface = fb ? &fb->colorBuffer.surface : &backColor_->surface;
	GX2DrawDone();
	GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, surface->image, surface->imageSize);
	if (bx >= (int)surface->width || by >= (int)surface->height)
		return true;
	bw = std::min(bw, (int)surface->width - bx);
	bh = std::min(bh, (int)surface->height - by);
	// Copy to a linear surface with the GPU and read that: works the same on the console and in Cemu (which has no
	// tiling apertures).
	GX2Surface lin = *surface;
	lin.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	lin.aa = GX2_AA_MODE1X;
	lin.mipLevels = 1;
	lin.swizzle = 0;
	lin.image = nullptr;
	lin.mipmaps = nullptr;
	GX2CalcSurfaceSizeAndAlignment(&lin);
	// One readback buffer, kept and only grown: freeing it after each copy corrupted the MEM2 heap in Cemu (which
	// seems to write GPU copy results back into guest memory late, into whatever the heap put there next). Rounded up
	// to whole cache lines with room for 64 extra rows.
	const u32 needSize = (lin.imageSize + lin.pitch * 4 * 64 + 63) & ~63u;
	if (needSize > readbackSize_ || lin.alignment > 4096) {
		if (readbackBuf_)
			MEM2_free(readbackBuf_);
		readbackSize_ = std::max<u32>(needSize, 1024 * 1024);
		readbackBuf_ = MEM2_alloc(readbackSize_, 4096);
		if (!readbackBuf_) {
			readbackSize_ = 0;
			return false;
		}
	}
	const u32 allocSize = readbackSize_;
	lin.image = readbackBuf_;
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU, lin.image, allocSize);
	GX2CopySurface(surface, 0, 0, &lin, 0, 0);
	GX2DrawDone();
	DCInvalidateRange(lin.image, allocSize);
	u32 *srcPixels = (u32 *)lin.image + by * lin.pitch + bx;
	// 8888 color buffers come back as A, B, G, R in memory (the color buffer's 8-in-32 endian swap; seen in Cemu,
	// and on the console): swap the rows read to R, G, B, A.
	const bool swap8888 = surface->format == GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8 || surface->format == GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;
	if (swap8888) {
		for (int y = 0; y < bh; y++) {
			u32 *row = srcPixels + y * lin.pitch;
			for (int x = 0; x < bw; x++)
				row[x] = __builtin_bswap32(row[x]);
		}
	}
	ConvertFromRGBA8888((u8 *)pixels, (const u8 *)srcPixels, pixelStride, lin.pitch, bw, bh, format);
	RestoreState();
	GX2SetColorBuffer(curColor_, GX2_RENDER_TARGET_0);
	if (curDepth_)
		GX2SetDepthBuffer(curDepth_);
	return true;
}

void GX2DrawContext::BindFramebufferAsRenderTarget(Framebuffer *fbo_, const RenderPassInfo &rp, const char *tag) {
	GX2Framebuffer *fbo = (GX2Framebuffer *)fbo_;
	if (fbo) {
		curColor_ = &fbo->colorBuffer;
		curDepth_ = fbo->depthBuffer.surface.image ? &fbo->depthBuffer : nullptr;
	} else {
		curColor_ = backColor_;
		curDepth_ = backDepth_;
	}
	float f[4];
	Uint8x4ToFloat4(f, rp.clearColor);
	int flags = 0;
	if (rp.depth == RPAction::CLEAR)
		flags |= GX2_CLEAR_FLAGS_DEPTH;
	if (rp.stencil == RPAction::CLEAR)
		flags |= GX2_CLEAR_FLAGS_STENCIL;
	const float rpClearDepth = rp.clearDepth;
	if (flags && curDepth_) {
		SetDepthClearValues(curDepth_, rpClearDepth, rp.clearStencil);
	}
	if (rp.color == RPAction::CLEAR && flags && curDepth_)
		GX2ClearBuffersEx(curColor_, curDepth_, f[0], f[1], f[2], f[3], rpClearDepth, rp.clearStencil, (GX2ClearFlags)flags);
	else if (rp.color == RPAction::CLEAR)
		GX2ClearColor(curColor_, f[0], f[1], f[2], f[3]);
	else if (flags && curDepth_)
		GX2ClearDepthStencilEx(curDepth_, rpClearDepth, rp.clearStencil, (GX2ClearFlags)flags);
	RestoreState();
	GX2SetColorBuffer(curColor_, GX2_RENDER_TARGET_0);
	if (curDepth_)
		GX2SetDepthBuffer(curDepth_);
	GX2SetViewport(0.0f, 0.0f, (float)curColor_->surface.width, (float)curColor_->surface.height, 0.0f, 1.0f);
	GX2SetScissor(0, 0, curColor_->surface.width, curColor_->surface.height);
}

void GX2DrawContext::BindFramebufferAsTexture(Framebuffer *fbo_, int binding, Aspect aspect, int layer) {
	GX2Framebuffer *fbo = (GX2Framebuffer *)fbo_;
	if (!fbo)
		return;
	if (aspect & Aspect::DEPTH_BIT) {
		GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER, fbo->depthBuffer.surface.image, fbo->depthBuffer.surface.imageSize);
		GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, fbo->depthTexture.surface.image, fbo->depthTexture.surface.imageSize);
		GX2SetPixelTexture(&fbo->depthTexture, binding);
	} else {
		GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, fbo->colorBuffer.surface.image, fbo->colorBuffer.surface.imageSize);
		GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, fbo->colorTexture.surface.image, fbo->colorTexture.surface.imageSize);
		GX2SetPixelTexture(&fbo->colorTexture, binding);
	}
}

void GX2DrawContext::GetFramebufferDimensions(Framebuffer *fbo_, int *w, int *h) {
	GX2Framebuffer *fbo = (GX2Framebuffer *)fbo_;
	const GX2Surface &s = fbo ? fbo->colorBuffer.surface : backColor_->surface;
	*w = s.width;
	*h = s.height;
}

DrawContext *T3DCreateGX2Context(GX2ContextState *contextState, GX2ColorBuffer *colorBuffer, GX2DepthBuffer *depthBuffer, std::function<void()> present) {
	GX2DrawContext *draw = new GX2DrawContext(contextState, colorBuffer, depthBuffer);
	draw->SetPresentCallback(std::move(present));
	return draw;
}

}  // namespace Draw
