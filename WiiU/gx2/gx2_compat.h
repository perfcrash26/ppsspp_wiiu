#pragma once
// Names from the old Wii U SDK (ext/wiiu) that the GX2 backend uses and wut spells differently.
#include <functional>  // before the _1/_0 swizzle macros below, which would break std::placeholders
#include <gx2/enum.h>
#include <gx2/shaders.h>
#include <gx2/utils.h>
#include <vpad/input.h>

#define GX2_SHADER_ALIGNMENT        0x100
#define GX2_CONTEXT_STATE_ALIGNMENT 0x100
#define GX2_UNIFORM_BLOCK_ALIGNMENT 0x100
#define GX2_DISPLAY_LIST_ALIGNMENT  0x20
#define GX2_VERTEX_BUFFER_ALIGNMENT 0x40
#define GX2_INDEX_BUFFER_ALIGNMENT  0x20

#ifndef GX2_COMP_SEL
// GX2_COMP_SEL(_r, _g, _b, _a) as in the old SDK, by token pasting: no global _x/_0/_1 macros (they break other code)
enum {
	GX2_SEL_x = 0, GX2_SEL_y = 1, GX2_SEL_z = 2, GX2_SEL_w = 3,
	GX2_SEL_r = 0, GX2_SEL_g = 1, GX2_SEL_b = 2, GX2_SEL_a = 3,
	GX2_SEL_0 = 4, GX2_SEL_1 = 5,
};
#define GX2_COMP_SEL(c0, c1, c2, c3) \
	(((u32)GX2_SEL##c0 << 24) | ((u32)GX2_SEL##c1 << 16) | ((u32)GX2_SEL##c2 << 8) | (u32)GX2_SEL##c3)
#endif

#define GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK ((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK))
#define GX2_PRIMITIVE_MODE_INVALID ((GX2PrimitiveMode)0)
#define GX2_SURFACE_FORMAT_UNORM_D24_S8 GX2_SURFACE_FORMAT_UNORM_R24_X8
#define GX2_SURFACE_FORMAT_UNORM_D16 GX2_SURFACE_FORMAT_UNORM_R16
#define GX2_SURFACE_FORMAT_FLOAT_D32 GX2_SURFACE_FORMAT_FLOAT_R32
#define GX2_SURFACE_FORMAT_FLOAT_D32_UINT_S8_X24 ((GX2SurfaceFormat)0x81c)
#define GX2_BLEND_MODE_BLEND_ALPHA ((GX2BlendMode)19)
#define GX2_BLEND_MODE_INV_BLEND_ALPHA ((GX2BlendMode)20)
#define GX2_ATTRIB_FORMAT_UNORM_16_16_16_16 ((GX2AttribFormat)0x00E)
#define GX2_ATTRIB_FORMAT_UNORM_16 ((GX2AttribFormat)0x002)
#define GX2_ATTRIB_FORMAT_UNORM_16_16 ((GX2AttribFormat)0x007)
#define GX2_ATTRIB_FORMAT_SNORM_16_16_16_16 ((GX2AttribFormat)0x20E)
#define VPAD_TOUCH_RESOLUTION_854x480 VPAD_TP_854X480

static inline void GX2InitFetchShader(GX2FetchShader *fetchShader, void *buffer, uint32_t attribCount,
                                      const GX2AttribStream *attribs) {
	GX2InitFetchShaderEx(fetchShader, (uint8_t *)buffer, attribCount, attribs, GX2_FETCH_SHADER_TESSELLATION_NONE,
	                     GX2_TESSELLATION_MODE_DISCRETE);
}

static inline uint32_t GX2CalcFetchShaderSize(uint32_t attribs) {
	return GX2CalcFetchShaderSizeEx(attribs, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
}

#ifdef __cplusplus
extern "C" {
#endif
// in libwut, not in its headers
void GX2AllocateTilingApertureEx(const GX2Surface *surface, uint32_t level, uint32_t depth, GX2EndianSwapMode mode,
                                 uint32_t *handle, void **ptr);
void GX2FreeTilingAperture(uint32_t handle);
#ifdef __cplusplus
}
#endif
