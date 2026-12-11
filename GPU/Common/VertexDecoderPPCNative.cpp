// Native vertex decoder for the Wii U's PowerPC 750 (Espresso): the JIT's steps (VertexDecoderPPC.cpp) as C++ with
// paired-single asm, for the threaded GE on core 0, where JIT code in the codegen area can't run. The formats it
// doesn't handle use the C steps (VertexDecoder::DecodeVertsOffJitCore).
#include "ppsspp_config.h"

#if PPSSPP_ARCH(PPC750)

#include <cstring>

#include <coreinit/core.h>

#include "Common/CommonTypes.h"
#include "Core/HDRemaster.h"
#include "GPU/GPUState.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/VertexDecoderPPCGqr.h"
#include "WiiU/WiiUCores.h"

using namespace PpcVertexGqr;

// --- native decoder (Wii U): the JIT's steps as C++ with paired-single asm. Each asm block keeps its paired values in
// fixed FPRs (fr1-fr4) and declares them clobbered: the compiler moves FPRs with fmr, which copies ps0 only.
namespace {
enum RpxKind : u8 {
	RK_W_FLOAT, RK_W_U8, RK_W_U16, RK_TC_U8P, RK_TC_U16P, RK_TC_FP, RK_TC_U8F, RK_TC_U16F, RK_TC_F, RK_NRM_S8,
	RK_NRM_S8F, RK_NRM_S16, RK_NRM_F, RK_POS_S8, RK_POS_S16, RK_POS_F, RK_COL_8888, RK_COL_4444, RK_COL_565,
	RK_COL_5551, RK_UNSUPPORTED
};
struct RpxMap {
	StepFunction f;
	RpxKind k;
};
const RpxMap kRpxMap[] = {
	{&VertexDecoder::Step_WeightsFloat, RK_W_FLOAT}, {&VertexDecoder::Step_WeightsU8, RK_W_U8},
	{&VertexDecoder::Step_WeightsU16, RK_W_U16}, {&VertexDecoder::Step_TcU8Prescale, RK_TC_U8P},
	{&VertexDecoder::Step_TcU16Prescale, RK_TC_U16P}, {&VertexDecoder::Step_TcFloatPrescale, RK_TC_FP},
	{&VertexDecoder::Step_TcU8ToFloat, RK_TC_U8F}, {&VertexDecoder::Step_TcU16ToFloat, RK_TC_U16F},
	{&VertexDecoder::Step_TcFloat, RK_TC_F}, {&VertexDecoder::Step_NormalS8, RK_NRM_S8},
	{&VertexDecoder::Step_NormalS8ToFloat, RK_NRM_S8F}, {&VertexDecoder::Step_NormalS16, RK_NRM_S16},
	{&VertexDecoder::Step_NormalFloat, RK_NRM_F}, {&VertexDecoder::Step_PosS8, RK_POS_S8},
	{&VertexDecoder::Step_PosS16, RK_POS_S16}, {&VertexDecoder::Step_PosFloat, RK_POS_F},
	{&VertexDecoder::Step_Color8888, RK_COL_8888}, {&VertexDecoder::Step_Color4444, RK_COL_4444},
	{&VertexDecoder::Step_Color565, RK_COL_565}, {&VertexDecoder::Step_Color5551, RK_COL_5551},
};

RpxKind RpxKindOf(StepFunction f) {
	for (const RpxMap &m : kRpxMap)
		if (m.f == f)
			return m.k;
	return RK_UNSUPPORTED;
}

inline u32 Ld32le(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
inline u16 Ld16le(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
inline void St32(u8 *p, u32 v) { memcpy(p, &v, 4); }  // big-endian host: the JIT's stw
inline void St16(u8 *p, u16 v) { memcpy(p, &v, 2); }
inline u32 Expand5(u32 x) { return (x << 3) | (x >> 2); }

// psq on fixed FPRs; GQR numbers as in the JIT: 1 float, 2 u8/7, 3 s8/7, 4 u16/15, 5 s16/15
#define NATIVE_PAIR_PRESCALE(srcp, qr, uvp, dstp)                                                                      \
	asm volatile("psq_l 3,0(%0),0," #qr "\n\tpsq_l 1,0(%1),0,1\n\tpsq_l 2,8(%1),0,1\n\tps_madd 3,3,1,2\n\t"     \
	             "psq_st 3,0(%2),0,1" : : "b"(srcp), "b"(uvp), "b"(dstp) : "fr1", "fr2", "fr3", "memory")
#define NATIVE_PAIR_TOFLOAT(srcp, qr, dstp) \
	asm volatile("psq_l 3,0(%0),0," #qr "\n\tpsq_st 3,0(%1),0,1" : : "b"(srcp), "b"(dstp) : "fr3", "memory")
#define NATIVE_TRIPLE_TOFLOAT(srcp, qr, step, dstp)                                                                    \
	asm volatile("psq_l 3,0(%0),0," #qr "\n\tpsq_l 4," #step "(%0),1," #qr "\n\tpsq_st 3,0(%1),0,1\n\t"           \
	             "psq_st 4,8(%1),1,1" : : "b"(srcp), "b"(dstp) : "fr3", "fr4", "memory")
}  // namespace

bool VertexDecoderJitCache::NativeSupports(const VertexDecoder &dec) {
	if (g_DoubleTextureCoordinates || dec.morphcount > 1 || dec.skinInDecode || dec.numSteps_ <= 0)
		return false;
	for (int i = 0; i < dec.numSteps_; i++)
		if (RpxKindOf(dec.steps_[i]) == RK_UNSUPPORTED)
			return false;
	return true;
}

void VertexDecoderJitCache::NativeDecode(const VertexDecoder &dec, const u8 *src, u8 *dst, int count, const UVScale *uv) {
	if (count <= 0)
		return;
	RpxKind kinds[8];
	const int n = std::min(dec.numSteps_, 8);
	for (int i = 0; i < n; i++)
		kinds[i] = RpxKindOf(dec.steps_[i]);
	u32 saved[8];
#define NATIVE_GQR(i)                                                                                                    \
	do {                                                                                                              \
		u32 v_;                                                                                                       \
		asm volatile("mfspr %0, %1" : "=r"(v_) : "i"(kUgqr + i));                                                       \
		saved[i] = v_;                                                                                                \
		asm volatile("mtspr %0, %1" : : "i"(kUgqr + i), "r"(kGqr[i]));                                                  \
	} while (0)
	NATIVE_GQR(1); NATIVE_GQR(2); NATIVE_GQR(3); NATIVE_GQR(4); NATIVE_GQR(5); NATIVE_GQR(6); NATIVE_GQR(7);
#undef NATIVE_GQR
	asm volatile("isync" ::: "memory");
	u32 alpha = 0xFF;
	bool hasCol = false;
	u32 __attribute__((aligned(8))) scratch[2];
	const int stride = dec.decFmt.stride, size = dec.VertexSize();
	const DecVtxFormat &f = dec.decFmt;
	for (int v = 0; v < count; v++, src += size, dst += stride) {
		for (int i = 0; i < n; i++) {
			switch (kinds[i]) {
			case RK_W_FLOAT: {
				int j = 0;
				for (; j < dec.nweights; j++)
					St32(dst + f.w0off + j * 4, Ld32le(src + j * 4));
				for (; j & 3; j++)
					St32(dst + f.w0off + j * 4, 0);
				break;
			}
			case RK_W_U8: {
				int j = 0;
				for (; j < dec.nweights; j++)
					dst[f.w0off + j] = src[j];
				for (; j & 3; j++)
					dst[f.w0off + j] = 0;
				break;
			}
			case RK_W_U16: {
				int j = 0;
				for (; j < dec.nweights; j++)
					St16(dst + f.w0off + j * 2, Ld16le(src + j * 2));
				for (; j & 3; j++)
					St16(dst + f.w0off + j * 2, 0);
				break;
			}
			case RK_TC_U8P:
				NATIVE_PAIR_PRESCALE(src + dec.tcoff, 2, uv, dst + f.uvoff);
				break;
			case RK_TC_U16P:
				scratch[0] = ((u32)Ld16le(src + dec.tcoff) << 16) | Ld16le(src + dec.tcoff + 2);
				NATIVE_PAIR_PRESCALE(scratch, 4, uv, dst + f.uvoff);
				break;
			case RK_TC_FP:
				scratch[0] = Ld32le(src + dec.tcoff);
				scratch[1] = Ld32le(src + dec.tcoff + 4);
				NATIVE_PAIR_PRESCALE(scratch, 1, uv, dst + f.uvoff);
				break;
			case RK_TC_U8F:
				NATIVE_PAIR_TOFLOAT(src + dec.tcoff, 2, dst + f.uvoff);
				break;
			case RK_TC_U16F:
				scratch[0] = ((u32)Ld16le(src + dec.tcoff) << 16) | Ld16le(src + dec.tcoff + 2);
				NATIVE_PAIR_TOFLOAT(scratch, 4, dst + f.uvoff);
				break;
			case RK_TC_F:
				St32(dst + f.uvoff, Ld32le(src + dec.tcoff));
				St32(dst + f.uvoff + 4, Ld32le(src + dec.tcoff + 4));
				break;
			case RK_NRM_S8:
				dst[f.nrmoff] = src[dec.nrmoff];
				dst[f.nrmoff + 1] = src[dec.nrmoff + 1];
				dst[f.nrmoff + 2] = src[dec.nrmoff + 2];
				dst[f.nrmoff + 3] = 0;
				break;
			case RK_NRM_S8F:
				NATIVE_TRIPLE_TOFLOAT(src + dec.nrmoff, 3, 2, dst + f.nrmoff);
				break;
			case RK_NRM_S16:
				for (int j = 0; j < 3; j++)
					St16(dst + f.nrmoff + j * 2, Ld16le(src + dec.nrmoff + j * 2));
				St16(dst + f.nrmoff + 6, 0);
				break;
			case RK_NRM_F:
				for (int j = 0; j < 3; j++)
					St32(dst + f.nrmoff + j * 4, Ld32le(src + dec.nrmoff + j * 4));
				break;
			case RK_POS_S8:
				NATIVE_TRIPLE_TOFLOAT(src + dec.posoff, 3, 2, dst + f.posoff);
				break;
			case RK_POS_S16: {
				u16 *s = (u16 *)scratch;
				s[0] = Ld16le(src + dec.posoff);
				s[1] = Ld16le(src + dec.posoff + 2);
				s[2] = Ld16le(src + dec.posoff + 4);
				NATIVE_TRIPLE_TOFLOAT(scratch, 5, 4, dst + f.posoff);
				break;
			}
			case RK_POS_F:
				for (int j = 0; j < 3; j++)
					St32(dst + f.posoff + j * 4, Ld32le(src + dec.posoff + j * 4));
				break;
			case RK_COL_8888: {
				u32 w;
				memcpy(&w, src + dec.coloff, 4);  // the JIT's lwz: bytes R G B A kept in memory order
				St32(dst + f.c0off, w);
				alpha &= w;
				hasCol = true;
				break;
			}
			case RK_COL_4444: {
				const u32 c = Ld16le(src + dec.coloff);
				const u32 w = ((c & 0xF) * 17) << 24 | (((c >> 4) & 0xF) * 17) << 16 | (((c >> 8) & 0xF) * 17) << 8 | ((c >> 12) * 17);
				St32(dst + f.c0off, w);
				alpha &= w;
				hasCol = true;
				break;
			}
			case RK_COL_565: {
				const u32 c = Ld16le(src + dec.coloff);
				const u32 g6 = (c >> 5) & 0x3F;
				const u32 w = Expand5(c & 0x1F) << 24 | ((g6 << 2) | (g6 >> 4)) << 16 | Expand5((c >> 11) & 0x1F) << 8 | 0xFF;
				St32(dst + f.c0off, w);
				hasCol = true;
				break;
			}
			case RK_COL_5551: {
				const u32 c = Ld16le(src + dec.coloff);
				const u32 w = Expand5(c & 0x1F) << 24 | Expand5((c >> 5) & 0x1F) << 16 | Expand5((c >> 10) & 0x1F) << 8 | ((c & 0x8000) ? 0xFF : 0);
				St32(dst + f.c0off, w);
				alpha &= w;
				hasCol = true;
				break;
			}
			default:
				break;
			}
		}
	}
	if (hasCol && (alpha & 0xFF) != 0xFF)
		gstate_c.vertexFullAlpha = false;
#define NATIVE_GQR_RESTORE(i) asm volatile("mtspr %0, %1" : : "i"(kUgqr + i), "r"(saved[i]))
	NATIVE_GQR_RESTORE(1); NATIVE_GQR_RESTORE(2); NATIVE_GQR_RESTORE(3); NATIVE_GQR_RESTORE(4); NATIVE_GQR_RESTORE(5);
	NATIVE_GQR_RESTORE(6); NATIVE_GQR_RESTORE(7);
#undef NATIVE_GQR_RESTORE
}

// The threaded GE decodes on core 0, where JIT code (in the codegen area, executable from core 1 only) can't run: the
// native decoder when it handles the format, else the C steps. On core 1, false: the normal path (JIT or steps).
bool VertexDecoder::DecodeVertsOffJitCore(u8 *decodedptr, const u8 *startPtr, const UVScale *uvScaleOffset, int count) const {
	if (OSGetCoreId() == 1) {
		if (jitted_)
			WiiU_CodegenCheckExec("vertex JIT");
		return false;
	}
	if (nativeOk_) {
		VertexDecoderJitCache::NativeDecode(*this, startPtr, decodedptr, count, uvScaleOffset);
		return true;
	}
	const u8 *ptr = startPtr;
	u8 *decoded = decodedptr;
	prescaleUV_ = uvScaleOffset;
	for (; count; count--) {
		for (int i = 0; i < numSteps_; i++)
			steps_[i](this, ptr, decoded);
		ptr += size;
		decoded += decFmt.stride;
	}
	return true;
}

#endif  // PPSSPP_ARCH(PPC750)
