// Vertex decoder JIT for the Wii U's PowerPC 750 (Espresso).
//
// PSP vertex data is little endian; the decoded format is native (big endian) floats, R,G,B,A colour bytes and s8/s16
// normals (see the C steps in VertexDecoderCommon.cpp). Integer -> float conversions use the paired-single quantized
// loads: psq_l with a GQR set to u8/s8/u16/s16 and a scale loads two values and converts them to floats times 2^-scale in
// one instruction. 16-bit values are byte-swapped into a scratch word first (psq_l reads big endian). Floats are copied
// with lwbrx/stw. The GQRs are saved and restored around each call.
//
// Steps that aren't here (morph, skinning in the decoder, through-mode float UVs, the "double" UV variants) make Compile
// return null and the decoder runs the C steps, as on other platforms.

#include "ppsspp_config.h"
#if PPSSPP_ARCH(PPC750)

#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "Core/HDRemaster.h"
#include "GPU/GPUState.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/VertexDecoderPPCGqr.h"
#include <coreinit/core.h>

namespace {

// registers
enum : u32 {
	R0 = 0, R3 = 3, R4 = 4, R5 = 5, R6 = 6, R7 = 7, R8 = 8, R9 = 9, R10 = 10, R11 = 11, R12 = 12,
};
const u32 srcReg = R3, dstReg = R4, tmp1 = R7, tmp2 = R8, tmp3 = R9, scratchReg = R10, alphaReg = R11;
// through-mode UV bounds (u16 values)
const u32 minUReg = R5, maxUReg = R6, minVReg = R12, maxVReg = R0;
// FPRs: f1 = (uScale, vScale), f2 = (uOff, vOff), f5 = 0, f6 = 65535, temps f3 f4 f7 f8
enum : u32 { F1 = 1, F2 = 2, F3 = 3, F4 = 4, F5 = 5, F6 = 6, F7 = 7, F8 = 8 };

using namespace PpcVertexGqr;
u32 g_gqrSave[8];
u32 __attribute__((aligned(32))) g_scratch[8];
const float g_consts[2] = { 0.0f, 65535.0f };

u32 Spr(u32 spr) { return ((spr & 0x1F) << 16) | (((spr >> 5) & 0x1F) << 11); }

}  // namespace

// --- encoders (Write32 is the emitter's) ---
#define D_(op, rt, ra, imm) Write32(((u32)(op) << 26) | ((u32)(rt) << 21) | ((u32)(ra) << 16) | ((u32)(imm) & 0xFFFF))
#define X_(rt, ra, rb, xo) Write32((31u << 26) | ((u32)(rt) << 21) | ((u32)(ra) << 16) | ((u32)(rb) << 11) | ((u32)(xo) << 1))
#define LWZ_(rt, ra, d) D_(32, rt, ra, d)
#define LBZ_(rt, ra, d) D_(34, rt, ra, d)
#define STW_(rs, ra, d) D_(36, rs, ra, d)
#define STB_(rs, ra, d) D_(38, rs, ra, d)
#define LHZ_(rt, ra, d) D_(40, rt, ra, d)
#define STH_(rs, ra, d) D_(44, rs, ra, d)
#define LFS_(ft, ra, d) D_(48, ft, ra, d)
#define STFS_(fs, ra, d) D_(52, fs, ra, d)
#define ADDI_(rt, ra, imm) D_(14, rt, ra, imm)
#define ADDIS_(rt, ra, imm) D_(15, rt, ra, imm)
#define LI_(rt, imm) D_(14, rt, 0, imm)
#define ORI_(ra, rs, imm) D_(24, rs, ra, imm)
#define CMPWI0_(ra, imm) D_(11, 0, ra, imm)
#define CMPLWI0_(ra, imm) D_(10, 0, ra, imm)
#define CMPLW0_(ra, rb) X_(0, ra, rb, 32)
#define LHBRX_(rt, ra, rb) X_(rt, ra, rb, 790)
#define LWBRX_(rt, ra, rb) X_(rt, ra, rb, 534)
#define AND_(ra, rs, rb) X_(rs, ra, rb, 28)
#define OR_(ra, rs, rb) X_(rs, ra, rb, 444)
#define MR_(ra, rs) OR_(ra, rs, rs)
#define NEG_(rt, ra) X_(rt, ra, 0, 104)
#define MFSPR_(rt, spr) Write32((31u << 26) | ((u32)(rt) << 21) | Spr(spr) | (339u << 1))
#define MTSPR_(spr, rs) Write32((31u << 26) | ((u32)(rs) << 21) | Spr(spr) | (467u << 1))
#define RLWINM_(ra, rs, sh, mb, me) Write32((21u << 26) | ((u32)(rs) << 21) | ((u32)(ra) << 16) | ((u32)(sh) << 11) | ((u32)(mb) << 6) | ((u32)(me) << 1))
#define RLWIMI_(ra, rs, sh, mb, me) Write32((20u << 26) | ((u32)(rs) << 21) | ((u32)(ra) << 16) | ((u32)(sh) << 11) | ((u32)(mb) << 6) | ((u32)(me) << 1))
#define PSQ_L_(fd, ra, d, w, i) Write32((56u << 26) | ((u32)(fd) << 21) | ((u32)(ra) << 16) | ((u32)(w) << 15) | ((u32)(i) << 12) | ((u32)(d) & 0xFFF))
#define PSQ_ST_(fs, ra, d, w, i) Write32((60u << 26) | ((u32)(fs) << 21) | ((u32)(ra) << 16) | ((u32)(w) << 15) | ((u32)(i) << 12) | ((u32)(d) & 0xFFF))
#define PS_MADD_(fd, fa, fc, fb) Write32((4u << 26) | ((u32)(fd) << 21) | ((u32)(fa) << 16) | ((u32)(fb) << 11) | ((u32)(fc) << 6) | (29u << 1))
#define FSEL_(fd, fa, fc, fb) Write32((63u << 26) | ((u32)(fd) << 21) | ((u32)(fa) << 16) | ((u32)(fb) << 11) | ((u32)(fc) << 6) | (23u << 1))
#define FSUBS_(fd, fa, fb) Write32((59u << 26) | ((u32)(fd) << 21) | ((u32)(fa) << 16) | ((u32)(fb) << 11) | (20u << 1))
// skip the next instruction unless the condition holds (bc BO=4 branch-if-false / BO=12 branch-if-true, +8)
#define BGE_SKIP1() Write32(0x40800008)  // bc 4,lt: skip when !(a < b)
#define BLE_SKIP1() Write32(0x40810008)  // bc 4,gt: skip when !(a > b)
#define BEQ_FWD(bytes) Write32(0x41820000 | ((u32)(bytes) & 0xFFFC))
#define BEQLR_() Write32(0x4D820020)
#define BLR_() Write32(0x4E800020)

// emitter helpers that need Write32 (protected in the emitter): small inline lambdas inside the class methods instead
#define LOADIMM(rt, v) do { const u32 v_ = (u32)(v); ADDIS_(rt, 0, (v_ >> 16) & 0xFFFF); ORI_(rt, rt, v_ & 0xFFFF); } while (0)
// lhbrx/lwbrx take reg+reg: the offset goes into the destination register first
#define LOAD16SW(rt, base, off) do { if (off) { LI_(rt, off); LHBRX_(rt, base, rt); } else { LHBRX_(rt, 0, base); } } while (0)
#define LOAD32SW(rt, base, off) do { if (off) { LI_(rt, off); LWBRX_(rt, base, rt); } else { LWBRX_(rt, 0, base); } } while (0)

static const JitLookup jitLookup[] = {
	{&VertexDecoder::Step_WeightsU8, &VertexDecoderJitCache::Jit_WeightsU8},
	{&VertexDecoder::Step_WeightsU16, &VertexDecoderJitCache::Jit_WeightsU16},
	{&VertexDecoder::Step_WeightsU8ToFloat, &VertexDecoderJitCache::Jit_WeightsU8ToFloat},
	{&VertexDecoder::Step_WeightsU16ToFloat, &VertexDecoderJitCache::Jit_WeightsU16ToFloat},
	{&VertexDecoder::Step_WeightsFloat, &VertexDecoderJitCache::Jit_WeightsFloat},

	{&VertexDecoder::Step_TcU8ToFloat, &VertexDecoderJitCache::Jit_TcU8ToFloat},
	{&VertexDecoder::Step_TcU16ToFloat, &VertexDecoderJitCache::Jit_TcU16ToFloat},
	{&VertexDecoder::Step_TcFloat, &VertexDecoderJitCache::Jit_TcFloat},
	{&VertexDecoder::Step_TcU8Prescale, &VertexDecoderJitCache::Jit_TcU8Prescale},
	{&VertexDecoder::Step_TcU16Prescale, &VertexDecoderJitCache::Jit_TcU16Prescale},
	{&VertexDecoder::Step_TcFloatPrescale, &VertexDecoderJitCache::Jit_TcFloatPrescale},
	{&VertexDecoder::Step_TcU16ThroughToFloat, &VertexDecoderJitCache::Jit_TcU16ThroughToFloat},

	{&VertexDecoder::Step_NormalS8, &VertexDecoderJitCache::Jit_NormalS8},
	{&VertexDecoder::Step_NormalS8ToFloat, &VertexDecoderJitCache::Jit_NormalS8ToFloat},
	{&VertexDecoder::Step_NormalS16, &VertexDecoderJitCache::Jit_NormalS16},
	{&VertexDecoder::Step_NormalFloat, &VertexDecoderJitCache::Jit_NormalFloat},

	{&VertexDecoder::Step_PosS8, &VertexDecoderJitCache::Jit_PosS8},
	{&VertexDecoder::Step_PosS16, &VertexDecoderJitCache::Jit_PosS16},
	{&VertexDecoder::Step_PosFloat, &VertexDecoderJitCache::Jit_PosFloat},
	{&VertexDecoder::Step_PosS8Through, &VertexDecoderJitCache::Jit_PosS8Through},
	{&VertexDecoder::Step_PosS16Through, &VertexDecoderJitCache::Jit_PosS16Through},
	{&VertexDecoder::Step_PosFloatThrough, &VertexDecoderJitCache::Jit_PosFloatThrough},

	{&VertexDecoder::Step_Color8888, &VertexDecoderJitCache::Jit_Color8888},
	{&VertexDecoder::Step_Color4444, &VertexDecoderJitCache::Jit_Color4444},
	{&VertexDecoder::Step_Color565, &VertexDecoderJitCache::Jit_Color565},
	{&VertexDecoder::Step_Color5551, &VertexDecoderJitCache::Jit_Color5551},
};

JittedVertexDecoder VertexDecoderJitCache::Compile(const VertexDecoder &dec, int32_t *jittedSize) {
	dec_ = &dec;
	if (g_DoubleTextureCoordinates || dec.morphcount > 1 || dec.skinInDecode)
		return nullptr;
	bool prescale = false, posThroughFloat = false, tcThroughBounds = false;
	for (int i = 0; i < dec.numSteps_; i++) {
		const StepFunction f = dec.steps_[i];
		if (f == &VertexDecoder::Step_TcU8Prescale || f == &VertexDecoder::Step_TcU16Prescale || f == &VertexDecoder::Step_TcFloatPrescale)
			prescale = true;
		if (f == &VertexDecoder::Step_PosFloatThrough)
			posThroughFloat = true;
		if (f == &VertexDecoder::Step_TcU16ThroughToFloat)
			tcThroughBounds = true;
	}
	if (prescale && tcThroughBounds)
		return nullptr;  // both want r6
	// a full cache: the C steps (the cache is cleared only on a config change; a decoder is at most ~650 bytes, ppcref
	// TestVertexJitCacheFull)
	if (GetSpaceLeft() < 4096)
		return nullptr;

	BeginWrite(4096);
	const u8 *start = AlignCode16();

	// args: r3 src, r4 dst, r5 count, r6 UVScale*
	CMPWI0_(R5, 0);
	BEQLR_();
	MTSPR_(9, R5);  // ctr = count
	LOADIMM(R12, (uintptr_t)g_gqrSave);
	for (int i = 1; i < 8; i++) {
		MFSPR_(R0, kUgqr + i);
		STW_(R0, R12, i * 4);
	}
	for (int i = 1; i < 8; i++) {
		LOADIMM(R0, kGqr[i]);
		MTSPR_(kUgqr + i, R0);
	}
	Write32(0x4C00012C);  // isync: the quantized loads below must see the new GQRs
	LOADIMM(scratchReg, (uintptr_t)g_scratch);
	if (prescale) {
		PSQ_L_(F1, R6, 0, 0, GQ_FLOAT);  // uScale, vScale
		PSQ_L_(F2, R6, 8, 0, GQ_FLOAT);  // uOff, vOff
	}
	if (posThroughFloat) {
		LOADIMM(tmp1, (uintptr_t)g_consts);
		LFS_(F5, tmp1, 0);
		LFS_(F6, tmp1, 4);
	}
	if (dec.col)
		LI_(alphaReg, 0xFF);
	if (tcThroughBounds) {
		LOADIMM(tmp1, (uintptr_t)&gstate_c.vertBounds);
		LHZ_(minUReg, tmp1, offsetof(KnownVertexBounds, minU));
		LHZ_(maxUReg, tmp1, offsetof(KnownVertexBounds, maxU));
		LHZ_(minVReg, tmp1, offsetof(KnownVertexBounds, minV));
		LHZ_(maxVReg, tmp1, offsetof(KnownVertexBounds, maxV));
	}

	const u8 *loopStart = GetCodePtr();
	for (int i = 0; i < dec.numSteps_; i++) {
		if (!CompileStep(dec, i)) {
			EndWrite();
			ResetCodePtr(GetOffset(start));
			char temp[1024]{};
			dec.ToString(temp, true);
			WARN_LOG(Log::G3D, "Could not compile vertex decoder, failed at step %s: %s", GetStepFunctionName(dec.steps_[i]), temp);
			return nullptr;
		}
	}
	ADDI_(srcReg, srcReg, dec.VertexSize());
	ADDI_(dstReg, dstReg, dec.decFmt.stride);
	{
		const s32 back = (s32)(loopStart - GetCodePtr());
		Write32((16u << 26) | (16u << 21) | ((u32)back & 0xFFFC));  // bdnz loopStart
	}

	if (dec.col) {
		// any vertex alpha below 255 clears gstate_c.vertexFullAlpha
		RLWINM_(alphaReg, alphaReg, 0, 24, 31);
		CMPLWI0_(alphaReg, 0xFF);
		BEQ_FWD(20);  // over the 4 instructions below
		LOADIMM(tmp1, (uintptr_t)&gstate_c.vertexFullAlpha);
		LI_(tmp2, 0);
		STB_(tmp2, tmp1, 0);
	}
	if (tcThroughBounds) {
		LOADIMM(tmp1, (uintptr_t)&gstate_c.vertBounds);
		STH_(minUReg, tmp1, offsetof(KnownVertexBounds, minU));
		STH_(maxUReg, tmp1, offsetof(KnownVertexBounds, maxU));
		STH_(minVReg, tmp1, offsetof(KnownVertexBounds, minV));
		STH_(maxVReg, tmp1, offsetof(KnownVertexBounds, maxV));
	}
	LOADIMM(tmp1, (uintptr_t)g_gqrSave);
	for (int i = 1; i < 8; i++) {
		LWZ_(tmp2, tmp1, i * 4);
		MTSPR_(kUgqr + i, tmp2);
	}
	BLR_();

	EndWrite();
	*jittedSize = (int32_t)(GetCodePtr() - start);
	return (JittedVertexDecoder)start;
}

bool VertexDecoderJitCache::CompileStep(const VertexDecoder &dec, int step) {
	for (size_t i = 0; i < ARRAY_SIZE(jitLookup); i++) {
		if (dec.steps_[step] == jitLookup[i].func) {
			((*this).*jitLookup[i].jitFunc)();
			return true;
		}
	}
	return false;
}

// --- weights (at the start of the vertex), padded with zeros to a multiple of 4 ---
void VertexDecoderJitCache::Jit_WeightsU8() {
	int j;
	for (j = 0; j < dec_->nweights; j++) {
		LBZ_(tmp1, srcReg, j);
		STB_(tmp1, dstReg, dec_->decFmt.w0off + j);
	}
	if (j & 3) {
		LI_(tmp1, 0);
		for (; j & 3; j++)
			STB_(tmp1, dstReg, dec_->decFmt.w0off + j);
	}
}

void VertexDecoderJitCache::Jit_WeightsU16() {
	int j;
	for (j = 0; j < dec_->nweights; j++) {
		LOAD16SW(tmp1, srcReg, j * 2);
		STH_(tmp1, dstReg, dec_->decFmt.w0off + j * 2);
	}
	if (j & 3) {
		LI_(tmp1, 0);
		for (; j & 3; j++)
			STH_(tmp1, dstReg, dec_->decFmt.w0off + j * 2);
	}
}

void VertexDecoderJitCache::Jit_WeightsU8ToFloat() {
	int j;
	for (j = 0; j + 2 <= dec_->nweights; j += 2) {
		PSQ_L_(F3, srcReg, j, 0, GQ_U8_7);
		PSQ_ST_(F3, dstReg, dec_->decFmt.w0off + j * 4, 0, GQ_FLOAT);
	}
	if (j < dec_->nweights) {
		PSQ_L_(F3, srcReg, j, 1, GQ_U8_7);
		PSQ_ST_(F3, dstReg, dec_->decFmt.w0off + j * 4, 1, GQ_FLOAT);
		j++;
	}
	if (j & 3) {
		LI_(tmp1, 0);
		for (; j & 3; j++)
			STW_(tmp1, dstReg, dec_->decFmt.w0off + j * 4);
	}
}

void VertexDecoderJitCache::Jit_WeightsU16ToFloat() {
	int j;
	for (j = 0; j < dec_->nweights; j++) {
		LOAD16SW(tmp1, srcReg, j * 2);
		STH_(tmp1, scratchReg, j * 2);
	}
	for (j = 0; j + 2 <= dec_->nweights; j += 2) {
		PSQ_L_(F3, scratchReg, j * 2, 0, GQ_U16_15);
		PSQ_ST_(F3, dstReg, dec_->decFmt.w0off + j * 4, 0, GQ_FLOAT);
	}
	if (j < dec_->nweights) {
		PSQ_L_(F3, scratchReg, j * 2, 1, GQ_U16_15);
		PSQ_ST_(F3, dstReg, dec_->decFmt.w0off + j * 4, 1, GQ_FLOAT);
		j++;
	}
	if (j & 3) {
		LI_(tmp1, 0);
		for (; j & 3; j++)
			STW_(tmp1, dstReg, dec_->decFmt.w0off + j * 4);
	}
}

void VertexDecoderJitCache::Jit_WeightsFloat() {
	int j;
	for (j = 0; j < dec_->nweights; j++) {
		LOAD32SW(tmp1, srcReg, j * 4);
		STW_(tmp1, dstReg, dec_->decFmt.w0off + j * 4);
	}
	if (j & 3) {
		LI_(tmp1, 0);
		for (; j & 3; j++)
			STW_(tmp1, dstReg, dec_->decFmt.w0off + j * 4);
	}
}

// --- texture coordinates ---
// u16 pair (little endian) -> scratch word as two big-endian u16, u first; leaves the word in tmp1
#define SWAP_U16_PAIR_TO_SCRATCH(off) do { LOAD32SW(tmp1, srcReg, off); RLWINM_(tmp1, tmp1, 16, 0, 31); STW_(tmp1, scratchReg, 0); } while (0)

void VertexDecoderJitCache::Jit_TcU8ToFloat() {
	PSQ_L_(F3, srcReg, dec_->tcoff, 0, GQ_U8_7);
	PSQ_ST_(F3, dstReg, dec_->decFmt.uvoff, 0, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_TcU16ToFloat() {
	SWAP_U16_PAIR_TO_SCRATCH(dec_->tcoff);
	PSQ_L_(F3, scratchReg, 0, 0, GQ_U16_15);
	PSQ_ST_(F3, dstReg, dec_->decFmt.uvoff, 0, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_TcFloat() {
	LOAD32SW(tmp1, srcReg, dec_->tcoff);
	LOAD32SW(tmp2, srcReg, dec_->tcoff + 4);
	STW_(tmp1, dstReg, dec_->decFmt.uvoff);
	STW_(tmp2, dstReg, dec_->decFmt.uvoff + 4);
}

void VertexDecoderJitCache::Jit_TcU8Prescale() {
	PSQ_L_(F3, srcReg, dec_->tcoff, 0, GQ_U8_7);
	PS_MADD_(F3, F3, F1, F2);
	PSQ_ST_(F3, dstReg, dec_->decFmt.uvoff, 0, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_TcU16Prescale() {
	SWAP_U16_PAIR_TO_SCRATCH(dec_->tcoff);
	PSQ_L_(F3, scratchReg, 0, 0, GQ_U16_15);
	PS_MADD_(F3, F3, F1, F2);
	PSQ_ST_(F3, dstReg, dec_->decFmt.uvoff, 0, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_TcFloatPrescale() {
	LOAD32SW(tmp1, srcReg, dec_->tcoff);
	LOAD32SW(tmp2, srcReg, dec_->tcoff + 4);
	STW_(tmp1, scratchReg, 0);
	STW_(tmp2, scratchReg, 4);
	PSQ_L_(F3, scratchReg, 0, 0, GQ_FLOAT);
	PS_MADD_(F3, F3, F1, F2);
	PSQ_ST_(F3, dstReg, dec_->decFmt.uvoff, 0, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_TcU16ThroughToFloat() {
	SWAP_U16_PAIR_TO_SCRATCH(dec_->tcoff);
	PSQ_L_(F3, scratchReg, 0, 0, GQ_U16_0);
	PSQ_ST_(F3, dstReg, dec_->decFmt.uvoff, 0, GQ_FLOAT);
	// bounds: tmp1 = u << 16 | v
	RLWINM_(tmp2, tmp1, 16, 16, 31);  // u
	RLWINM_(tmp3, tmp1, 0, 16, 31);   // v
	CMPLW0_(tmp2, minUReg);
	BGE_SKIP1();
	MR_(minUReg, tmp2);
	CMPLW0_(tmp2, maxUReg);
	BLE_SKIP1();
	MR_(maxUReg, tmp2);
	CMPLW0_(tmp3, minVReg);
	BGE_SKIP1();
	MR_(minVReg, tmp3);
	CMPLW0_(tmp3, maxVReg);
	BLE_SKIP1();
	MR_(maxVReg, tmp3);
}

// --- normals ---
void VertexDecoderJitCache::Jit_NormalS8() {
	for (int j = 0; j < 3; j++) {
		LBZ_(tmp1, srcReg, dec_->nrmoff + j);
		STB_(tmp1, dstReg, dec_->decFmt.nrmoff + j);
	}
	LI_(tmp1, 0);
	STB_(tmp1, dstReg, dec_->decFmt.nrmoff + 3);
}

void VertexDecoderJitCache::Jit_NormalS8ToFloat() {
	PSQ_L_(F3, srcReg, dec_->nrmoff, 0, GQ_S8_7);
	PSQ_L_(F4, srcReg, dec_->nrmoff + 2, 1, GQ_S8_7);
	PSQ_ST_(F3, dstReg, dec_->decFmt.nrmoff, 0, GQ_FLOAT);
	PSQ_ST_(F4, dstReg, dec_->decFmt.nrmoff + 8, 1, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_NormalS16() {
	for (int j = 0; j < 3; j++) {
		LOAD16SW(tmp1, srcReg, dec_->nrmoff + j * 2);
		STH_(tmp1, dstReg, dec_->decFmt.nrmoff + j * 2);
	}
	LI_(tmp1, 0);
	STH_(tmp1, dstReg, dec_->decFmt.nrmoff + 6);
}

void VertexDecoderJitCache::Jit_NormalFloat() {
	for (int j = 0; j < 3; j++) {
		LOAD32SW(tmp1, srcReg, dec_->nrmoff + j * 4);
		STW_(tmp1, dstReg, dec_->decFmt.nrmoff + j * 4);
	}
}

// --- positions ---
void VertexDecoderJitCache::Jit_PosS8() {
	PSQ_L_(F3, srcReg, dec_->posoff, 0, GQ_S8_7);
	PSQ_L_(F4, srcReg, dec_->posoff + 2, 1, GQ_S8_7);
	PSQ_ST_(F3, dstReg, dec_->decFmt.posoff, 0, GQ_FLOAT);
	PSQ_ST_(F4, dstReg, dec_->decFmt.posoff + 8, 1, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_PosS16() {
	for (int j = 0; j < 3; j++) {
		LOAD16SW(tmp1, srcReg, dec_->posoff + j * 2);
		STH_(tmp1, scratchReg, j * 2);
	}
	PSQ_L_(F3, scratchReg, 0, 0, GQ_S16_15);
	PSQ_L_(F4, scratchReg, 4, 1, GQ_S16_15);
	PSQ_ST_(F3, dstReg, dec_->decFmt.posoff, 0, GQ_FLOAT);
	PSQ_ST_(F4, dstReg, dec_->decFmt.posoff + 8, 1, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_PosFloat() {
	for (int j = 0; j < 3; j++) {
		LOAD32SW(tmp1, srcReg, dec_->posoff + j * 4);
		STW_(tmp1, dstReg, dec_->decFmt.posoff + j * 4);
	}
}

void VertexDecoderJitCache::Jit_PosS8Through() {
	LI_(tmp1, 0);
	for (int j = 0; j < 3; j++)
		STW_(tmp1, dstReg, dec_->decFmt.posoff + j * 4);
}

void VertexDecoderJitCache::Jit_PosS16Through() {
	// x, y signed; z unsigned
	for (int j = 0; j < 3; j++) {
		LOAD16SW(tmp1, srcReg, dec_->posoff + j * 2);
		STH_(tmp1, scratchReg, j * 2);
	}
	PSQ_L_(F3, scratchReg, 0, 0, GQ_S16_0);
	PSQ_L_(F4, scratchReg, 4, 1, GQ_U16_0);
	PSQ_ST_(F3, dstReg, dec_->decFmt.posoff, 0, GQ_FLOAT);
	PSQ_ST_(F4, dstReg, dec_->decFmt.posoff + 8, 1, GQ_FLOAT);
}

void VertexDecoderJitCache::Jit_PosFloatThrough() {
	LOAD32SW(tmp1, srcReg, dec_->posoff);
	LOAD32SW(tmp2, srcReg, dec_->posoff + 4);
	LOAD32SW(tmp3, srcReg, dec_->posoff + 8);
	STW_(tmp1, dstReg, dec_->decFmt.posoff);
	STW_(tmp2, dstReg, dec_->decFmt.posoff + 4);
	STW_(tmp3, scratchReg, 0);
	LFS_(F3, scratchReg, 0);
	// z clamped to [0, 65535]
	FSEL_(F3, F3, F3, F5);   // z >= 0 ? z : 0
	FSUBS_(F4, F6, F3);      // 65535 - z
	FSEL_(F3, F4, F3, F6);   // z <= 65535 ? z : 65535
	STFS_(F3, dstReg, dec_->decFmt.posoff + 8);
}

// --- colours: R,G,B,A bytes; alphaReg accumulates the AND of all alphas (low byte) ---
void VertexDecoderJitCache::Jit_Color8888() {
	LWZ_(tmp1, srcReg, dec_->coloff);
	STW_(tmp1, dstReg, dec_->decFmt.c0off);
	AND_(alphaReg, alphaReg, tmp1);
}

void VertexDecoderJitCache::Jit_Color565() {
	LOAD16SW(tmp1, srcReg, dec_->coloff);
	// c = b5 << 11 | g6 << 5 | r5 -> word R8 G8 B8 FF
	RLWINM_(tmp2, tmp1, 27, 0, 4);       // r5 -> bits 0-4
	RLWIMI_(tmp2, tmp1, 13, 8, 13);      // g6 -> bits 8-13
	RLWIMI_(tmp2, tmp1, 0, 16, 20);      // b5 -> bits 16-20
	RLWIMI_(tmp2, tmp2, 27, 5, 7);       // r: low 3 bits = top 3
	RLWIMI_(tmp2, tmp2, 26, 14, 15);     // g: low 2 bits = top 2
	RLWIMI_(tmp2, tmp2, 27, 21, 23);     // b
	ORI_(tmp2, tmp2, 0xFF);
	STW_(tmp2, dstReg, dec_->decFmt.c0off);
}

void VertexDecoderJitCache::Jit_Color5551() {
	LOAD16SW(tmp1, srcReg, dec_->coloff);
	// c = a1 << 15 | b5 << 10 | g5 << 5 | r5
	RLWINM_(tmp2, tmp1, 27, 0, 4);
	RLWIMI_(tmp2, tmp1, 14, 8, 12);
	RLWIMI_(tmp2, tmp1, 1, 16, 20);
	RLWIMI_(tmp2, tmp2, 27, 5, 7);
	RLWIMI_(tmp2, tmp2, 27, 13, 15);
	RLWIMI_(tmp2, tmp2, 27, 21, 23);
	RLWINM_(tmp3, tmp1, 17, 31, 31);     // a1
	NEG_(tmp3, tmp3);                    // 0 or all ones
	RLWIMI_(tmp2, tmp3, 0, 24, 31);
	STW_(tmp2, dstReg, dec_->decFmt.c0off);
	AND_(alphaReg, alphaReg, tmp2);
}

void VertexDecoderJitCache::Jit_Color4444() {
	LOAD16SW(tmp1, srcReg, dec_->coloff);
	// c = a4 << 12 | b4 << 8 | g4 << 4 | r4
	RLWINM_(tmp2, tmp1, 28, 0, 3);       // r4 -> bits 0-3
	RLWIMI_(tmp2, tmp1, 16, 8, 11);      // g4 -> 8-11
	RLWIMI_(tmp2, tmp1, 4, 16, 19);      // b4 -> 16-19
	RLWIMI_(tmp2, tmp1, 24, 24, 27);     // a4 -> 24-27
	RLWIMI_(tmp2, tmp2, 28, 4, 7);       // each nibble doubled: x * 17
	RLWIMI_(tmp2, tmp2, 28, 12, 15);
	RLWIMI_(tmp2, tmp2, 28, 20, 23);
	RLWIMI_(tmp2, tmp2, 28, 28, 31);
	STW_(tmp2, dstReg, dec_->decFmt.c0off);
	AND_(alphaReg, alphaReg, tmp2);
}

#endif  // PPSSPP_ARCH(PPC750)
