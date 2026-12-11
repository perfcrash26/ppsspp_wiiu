// Copyright (c) 2026- PPSSPP Project.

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
#if PPSSPP_ARCH(POWERPC)

#include <cstddef>
#include <cstdio>
#include <cstring>

#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MIPS/PPC/IrPpcJit.h"

// FPU basics. Mapped FPRs hold singles as doubles (lfs/stfs); arithmetic is the single-precision forms, the same
// instructions the interpreter's C compiles to. Raw bits (guest memory, GPR moves, constants) go straight to the
// FPR's MIPSState word rather than through an FPR (big-endian rule 2: through a GPR, never a guest-endian lfs).

#define CONDITIONAL_DISABLE(flag) if (jo.Disabled(JitDisable::flag)) { CompIR_Generic(inst); return; }
#define INVALIDOP { _assert_msg_(false, "Invalid IR inst %d", (int)inst.op); CompIR_Generic(inst); return; }

namespace MIPSComp {

using namespace PpcGen;
using namespace PpcIRJitConstants;

// bc BO/BI on cr0's unordered bit.
static constexpr u32 BC_UN = (12u << 21) | (3u << 16);
static constexpr u32 BC_NOT_UN = (4u << 21) | (3u << 16);

// dest = src as raw bits, for interpreter copies that are bit copies (Vec4Mov's memcpy). A lane can hold integer
// bits (vf2i results, masked writes). Copies the interpreter does through float variables go lfs -> stfs instead
// (Vec4Blend). A src only in a register (dirty, home stale) is a float result: stfs of it is exact.
void PpcIRJitBackend::CopyFPRBits(IRReg dest, IRReg src) {
	if (dest == src)
		return;
	if (regs_.IsFPRHomeValid(src)) {
		LWZ(SCRATCH2, REG_CTX, FPRHome(src));
		regs_.DiscardFPR(dest);
		STW(SCRATCH2, REG_CTX, FPRHome(dest));
	} else {
		PPCReg s = regs_.F(src);
		regs_.DiscardFPR(dest);
		SFS(s, REG_CTX, FPRHome(dest));
	}
}

// The interpreter's float functions, as the C it runs (f[d] = fn(f[s])).
// sqrtf, correctly rounded like newlib's __ieee754_sqrtf (a bit-by-bit loop, about 1% of the emulator thread in God of
// War), without the loop: frsqrte, four Newton steps on 1/sqrt in double (error ~1e-16), round to single,
// then fix the rounding with the midpoints next to the candidate (25 significant bits, so their squares are exact
// in double). Positive normal inputs only; zero, negatives, denormals, inf and NaN keep sqrtf (its NaN bits).
// Checked exhaustively on the host for every positive normal float with the estimate off by +-3% (frsqrte promises
// 1/32): 6.39e9 cases, 0 mismatches.
static float FastSqrtF(float xf) {
	uint32_t bits;
	memcpy(&bits, &xf, 4);
	if (bits - 0x00800000u >= 0x7F000000u)
		return sqrtf(xf);
	const double x = xf;
	double r;
	asm("frsqrte %0,%1" : "=f"(r) : "f"(x));
	const double h = 0.5 * x;
	for (int i = 0; i < 4; i++)
		r = r * (1.5 - h * r * r);
	float f = (float)(x * r);
	uint32_t fb;
	memcpy(&fb, &f, 4);
	const uint32_t ub = fb + 1, db = fb - 1;
	float up, dn;
	memcpy(&up, &ub, 4);
	memcpy(&dn, &db, 4);
	const double fd = f;
	const double mhi = 0.5 * (fd + (double)up);
	if (mhi * mhi < x) {
		f = up;
	} else {
		const double mlo = 0.5 * (fd + (double)dn);
		if (mlo * mlo > x)
			f = dn;
	}
	return f;
}
static float FastRSqrtF(float x) { return 1.0f / FastSqrtF(x); }
static float SinF(float x) { return vfpu_sin(x); }
static float CosF(float x) { return vfpu_cos(x); }
static float AsinF(float x) { return vfpu_asin(x); }

// f[dest] = func(f[src1]) through a direct C call: lfs -> f1, call, stfs f1, like the interpreter's compiled C.
// The functions are pure (no MIPSState, no downcount), so REG_DOWNCOUNT (callee-saved) stays as it is.
void PpcIRJitBackend::CallFloatFunc(IRInst inst, const void *func) {
	FlushAll();
	LFS(FPR1, REG_CTX, FPRHome(inst.src1));
	QuickCallFunction((void *)func);
	regs_.DiscardFPR(inst.dest);
	SFS(FPR1, REG_CTX, FPRHome(inst.dest));
}

// SCRATCH2 = the FPR's bits.
void PpcIRJitBackend::FPRBitsToScratch2(IRReg fpr) {
	if (regs_.IsFPRHomeValid(fpr)) {
		LWZ(SCRATCH2, REG_CTX, FPRHome(fpr));
	} else {
		int slot = NextFScratchSlot();
		SFS(regs_.F(fpr), REG_CTX, slot);
		LWZ(SCRATCH2, REG_CTX, slot);
	}
}

void PpcIRJitBackend::CompIR_FLoad(IRInst inst) {
	CONDITIONAL_DISABLE(LSU_FPU);

	switch (inst.op) {
	case IROp::LoadFloat:
		if (!regs_.IsGPRImm(inst.src1))
			regs_.MapGPR(inst.src1);
		LWBRX(SCRATCH2, REG_MEMBASE, GuestAddressReg(inst.src1, (s32)inst.constant));
		regs_.DiscardFPR(inst.dest);
		STW(SCRATCH2, REG_CTX, FPRHome(inst.dest));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_FStore(IRInst inst) {
	CONDITIONAL_DISABLE(LSU_FPU);

	switch (inst.op) {
	case IROp::StoreFloat:
		if (!regs_.IsGPRImm(inst.src1))
			regs_.MapGPR(inst.src1);
		FPRBitsToScratch2(inst.src3);
		STWBRX(SCRATCH2, REG_MEMBASE, GuestAddressReg(inst.src1, (s32)inst.constant));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_FAssign(IRInst inst) {
	CONDITIONAL_DISABLE(FPU);

	switch (inst.op) {
	case IROp::FMov:
		// The interpreter's f[d] = f[s] compiles to lfsx/stfsx (a float round trip, which Cemu's lfs can change for
		// signalling NaNs): map (lfs) + fmr + the flush's stfs is the same round trip. Not a bit copy.
		if (inst.dest != inst.src1) {
			regs_.Map(inst);
			FMR(regs_.F(inst.dest), regs_.F(inst.src1));
		}
		break;

	case IROp::FAbs:
		regs_.Map(inst);
		FABS(regs_.F(inst.dest), regs_.F(inst.src1));
		break;

	case IROp::FSign:
		// The interpreter's bit test: +-0 -> 0.0f, else 1.0f with the input's sign (bits, branchless).
		FPRBitsToScratch2(inst.src1);
		RLWINM(SCRATCH3, SCRATCH2, 1, 0, 30);  // bits << 1: zero only for +-0
		RLWINM(SCRATCH2, SCRATCH2, 0, 0, 0);   // the sign
		ORIS(SCRATCH2, SCRATCH2, 0x3F80);      // sign | 1.0f
		NEG(SCRATCH1, SCRATCH3);
		OR(SCRATCH1, SCRATCH1, SCRATCH3);
		SRAWI(SCRATCH1, SCRATCH1, 31);         // -1 unless +-0
		AND(SCRATCH2, SCRATCH2, SCRATCH1);
		regs_.DiscardFPR(inst.dest);
		STW(SCRATCH2, REG_CTX, FPRHome(inst.dest));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_FArith(IRInst inst) {
	CONDITIONAL_DISABLE(FPU);

	switch (inst.op) {
	case IROp::FAdd:
		regs_.Map(inst);
		FADDS(regs_.F(inst.dest), regs_.F(inst.src1), regs_.F(inst.src2));
		break;

	case IROp::FSub:
		regs_.Map(inst);
		FSUBS(regs_.F(inst.dest), regs_.F(inst.src1), regs_.F(inst.src2));
		break;

	case IROp::FMul:
		// The interpreter's inf * 0 rule stores 0x7fc00000, which is what fmuls itself gives on PowerPC: the only
		// NaN from two non-NaN inputs is VXIMZ, and its default QNaN (0x7FF8...0 as a double) stores as 0x7fc00000.
		// (The rule exists for x86, whose default NaN is negative.) Cemu's interpreter gives an x86-style NaN here.
		regs_.Map(inst);
		FMULS(regs_.F(inst.dest), regs_.F(inst.src1), regs_.F(inst.src2));
		break;

	case IROp::FDiv:
		regs_.Map(inst);
		FDIVS(regs_.F(inst.dest), regs_.F(inst.src1), regs_.F(inst.src2));
		break;

	case IROp::FNeg:
		regs_.Map(inst);
		FNEG(regs_.F(inst.dest), regs_.F(inst.src1));
		break;

	case IROp::FSqrt:
		// No fsqrts on the Espresso: the interpreter calls sqrtf, so call it too (without the IRInterpret round trip).
		CallFloatFunc(inst, (const void *)&FastSqrtF);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_FSpecial(IRInst inst) {
	CONDITIONAL_DISABLE(FPU);

	switch (inst.op) {
	case IROp::FSin:
		CallFloatFunc(inst, (const void *)&SinF);
		break;
	case IROp::FCos:
		CallFloatFunc(inst, (const void *)&CosF);
		break;
	case IROp::FRSqrt:
		CallFloatFunc(inst, (const void *)&FastRSqrtF);
		break;
	case IROp::FAsin:
		CallFloatFunc(inst, (const void *)&AsinF);
		break;

	case IROp::FRecip:
	{
		// 1.0f / x: fdivs, as the C compiles.
		regs_.Map(inst);
		int slot = NextFScratchSlot();
		LIS(SCRATCH1, 0x3F80);
		STW(SCRATCH1, REG_CTX, slot);
		LFS(FSCRATCH1, REG_CTX, slot);
		FDIVS(regs_.F(inst.dest), FSCRATCH1, regs_.F(inst.src1));
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_FCvt(IRInst inst) {
	CONDITIONAL_DISABLE(FPU);

	switch (inst.op) {
	case IROp::FCvtSW:
	{
		// No fcfid on the 750: (double)(0x43300000:int^0x80000000) - (double)0x4330000080000000 is exact, then one
		// rounding to single, as the C (float)int does.
		static_assert(offsetof(MIPSState, jitScratch) + sizeof(MIPSState::jitScratch) < 32768, "jitScratch out of reach");
		const int js = (int)offsetof(MIPSState, jitScratch);
		FPRBitsToScratch2(inst.src1);
		XORIS(SCRATCH2, SCRATCH2, 0x8000);
		STW(SCRATCH2, REG_CTX, js + 4);
		LIS(SCRATCH2, 0x4330);
		STW(SCRATCH2, REG_CTX, js);
		LFD(FSCRATCH1, REG_CTX, js);
		LFD(FSCRATCH2, REG_CTX, js + 16);
		FSUB(FSCRATCH1, FSCRATCH1, FSCRATCH2);
		FRSP(regs_.MapFPR(inst.dest, MIPSMap::NOINIT), FSCRATCH1);
		break;
	}

	case IROp::FCvtScaledSW:
	{
		// (float)int * 2^-n: FCvtSW's magic double with the exponent lowered by n gives int * 2^-n exactly, then one
		// rounding to single; the same value as the C rounding to float first (the scale is exact: |int| >= 1).
		// The subtrahend (2^(52-n) + 2^(31-n)) goes to jitScratch[2..3] (jitScratch[4..5] holds n = 0's).
		const int js = (int)offsetof(MIPSState, jitScratch);
		const u16 hi = (u16)(0x4330 - ((inst.src2 & 0x1F) << 4));
		FPRBitsToScratch2(inst.src1);
		XORIS(SCRATCH2, SCRATCH2, 0x8000);
		STW(SCRATCH2, REG_CTX, js + 4);
		LIS(SCRATCH2, hi);
		STW(SCRATCH2, REG_CTX, js);
		int sub = js + 16;
		if ((inst.src2 & 0x1F) != 0) {
			STW(SCRATCH2, REG_CTX, js + 8);
			LIS(SCRATCH2, 0x8000);
			STW(SCRATCH2, REG_CTX, js + 12);
			sub = js + 8;
		}
		LFD(FSCRATCH1, REG_CTX, js);
		LFD(FSCRATCH2, REG_CTX, sub);
		FSUB(FSCRATCH1, FSCRATCH1, FSCRATCH2);
		FRSP(regs_.MapFPR(inst.dest, MIPSMap::NOINIT), FSCRATCH1);
		break;
	}

	case IROp::FCvtWS:
	{
		// The C: NaN -> 0x7fffffff, else by fcr31 & 3 (MIPS 0 nearest-even, 1 cast, 2 ceil, 3 floor; the PPC RN
		// encoding), each (int) of an exact integral value: fctiw in that mode, same saturation for +-inf and range.
		PPCReg s = regs_.MapFPR(inst.src1);
		PPCReg mode = regs_.MapGPR(IRREG_FCR31);
		FloatToIntHome(inst.dest, s, 0, s, mode);
		break;
	}

	case IROp::FCvtScaledWS:
	{
		// The C: NaN -> 0x7fffffff; sv = src * 2^n (a single product); sv > INT_MAX -> 0x7fffffff, sv <= INT_MIN ->
		// 0x80000000 (fctiw's saturation: sv is a float, so > INT_MAX means >= 2^31); else rounded by mode src2 >> 6.
		// The product goes to dest's FPR (FloatToIntHome uses both scratch FPRs); it is NaN only for a NaN src.
		regs_.Map(inst);
		PPCReg s = regs_.F(inst.src1);
		// The multiply stays for n = 0 (by 1.0f, as the C): a denormal src then follows FPSCR NI as the C does.
		int n = inst.src2 & 0x1F;
		if (n != 0) {
			int slot = NextFScratchSlot();
			LIS(SCRATCH1, (u16)((127 + n) << 7));
			STW(SCRATCH1, REG_CTX, slot);
			LFS(FSCRATCH2, REG_CTX, slot);
		} else {
			LFS(FSCRATCH2, REG_CTX, (int)offsetof(MIPSState, jitScratch) + 60);
		}
		PPCReg v = regs_.F(inst.dest);
		FMULS(v, s, FSCRATCH2);
		// IRRoundMode in src2 >> 6 uses the PPC RN encoding (CAST_1 = toward zero: fctiwz).
		FloatToIntHome(inst.dest, v, (inst.src2 >> 6) & 3, v, INVALID_REG);
		break;
	}

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_FCompare(IRInst inst) {
	CONDITIONAL_DISABLE(FPU_COMP);

	switch (inst.op) {
	case IROp::FCmp:
	{
		if (inst.dest == IRFpCompareMode::False) {
			regs_.SetGPRImm(IRREG_FPCOND, 0);
			break;
		}
		regs_.MapWithExtra(inst, { { 'G', IRREG_FPCOND, 1, MIPSMap::NOINIT } });
		// fcmpu cr0: LT 0, GT 1, EQ 2, UN 3 (a NaN sets UN only). Fold the mode into one bit, then take it.
		FCMPU(0, regs_.F(inst.src1), regs_.F(inst.src2));
		int bit = 0;
		bool invert = false;
		switch (inst.dest) {
		case IRFpCompareMode::EitherUnordered: bit = 3; break;                        // !(a > b || a < b || a == b)
		case IRFpCompareMode::EqualOrdered: bit = 2; break;                           // a == b
		case IRFpCompareMode::EqualUnordered: CROR(2, 2, 3); bit = 2; break;          // a == b || isnan
		case IRFpCompareMode::LessEqualOrdered: CROR(0, 0, 2); bit = 0; break;        // a <= b
		case IRFpCompareMode::LessEqualUnordered: bit = 1; invert = true; break;      // !(a > b)
		case IRFpCompareMode::LessOrdered: bit = 0; break;                            // a < b
		case IRFpCompareMode::LessUnordered: CROR(0, 0, 3); bit = 0; break;           // !(a >= b)
		default:
			_assert_msg_(false, "Unexpected IRFpCompareMode %d", inst.dest);
		}
		PPCReg d = regs_.R(IRREG_FPCOND);
		MFCR(SCRATCH1);
		RLWINM(d, SCRATCH1, bit + 1, 31, 31);
		if (invert)
			XORI(d, d, 1);
		regs_.MarkGPRDirty(IRREG_FPCOND);
		break;
	}

	case IROp::FCmpVfpuBit:
	{
		// IRInterpreter: C float compares (a NaN makes all but NE false), the rest on the raw bits (math_util.h's
		// my_isnan etc). The 0/1 result goes to CC bit (dest >> 4).
		const int bit = inst.dest >> 4;
		switch (VCondition(inst.dest & 0xF)) {
		case VC_EQ: case VC_NE: case VC_LT: case VC_LE: case VC_GT: case VC_GE:
		{
			regs_.MapWithExtra(inst, { { 'G', IRREG_VFPU_CC, 1, MIPSMap::INIT } });
			FCMPU(0, regs_.F(inst.src1), regs_.F(inst.src2));
			int crBit = 2;
			bool invert = false;
			switch (VCondition(inst.dest & 0xF)) {
			case VC_EQ: crBit = 2; break;
			case VC_NE: crBit = 2; invert = true; break;
			case VC_LT: crBit = 0; break;
			case VC_LE: CROR(0, 0, 2); crBit = 0; break;
			case VC_GT: crBit = 1; break;
			default: CROR(1, 1, 2); crBit = 1; break;  // VC_GE
			}
			MFCR(SCRATCH1);
			RLWINM(SCRATCH1, SCRATCH1, crBit + 1, 31, 31);
			if (invert)
				XORI(SCRATCH1, SCRATCH1, 1);
			break;
		}
		case VC_EZ: case VC_NZ: case VC_EN: case VC_NN: case VC_EI: case VC_NI: case VC_ES: case VC_NS:
		{
			regs_.MapGPR(IRREG_VFPU_CC, MIPSMap::INIT);
			FPRBitsToScratch2(inst.src1);
			RLWINM(SCRATCH2, SCRATCH2, 0, 1, 31);  // |x| bits
			const int c = inst.dest & 0xF;
			if (c == VC_EZ || c == VC_NZ) {
				CNTLZW(SCRATCH1, SCRATCH2);
				SRWI(SCRATCH1, SCRATCH1, 5);  // 1 when zero
			} else {
				LIS(SCRATCH1, 0x7F80);
				CMPL(SCRATCH2, SCRATCH1);  // unsigned: GT = NaN, EQ = inf
				if (c == VC_ES || c == VC_NS)
					CROR(1, 1, 2);
				const int crBit = (c == VC_EI || c == VC_NI) ? 2 : 1;
				MFCR(SCRATCH1);
				RLWINM(SCRATCH1, SCRATCH1, crBit + 1, 31, 31);
			}
			if (c & 4)  // NZ NN NI NS
				XORI(SCRATCH1, SCRATCH1, 1);
			break;
		}
		case VC_TR:
			regs_.MapGPR(IRREG_VFPU_CC, MIPSMap::INIT);
			LI(SCRATCH1, 1);
			break;
		default:  // VC_FL
			regs_.MapGPR(IRREG_VFPU_CC, MIPSMap::INIT);
			LI(SCRATCH1, 0);
			break;
		}
		PPCReg cc = regs_.R(IRREG_VFPU_CC);
		RLWIMI(cc, SCRATCH1, bit, 31 - bit, 31 - bit);
		regs_.MarkGPRDirty(IRREG_VFPU_CC);
		break;
	}

	case IROp::FCmovVfpuCC:
	{
		// dest = src1 when CC bit (src2 & 0xF) equals (src2 >> 7).
		regs_.MapWithExtra(inst, { { 'G', IRREG_VFPU_CC, 1, MIPSMap::INIT } });
		constexpr u32 BC_EQ = (12u << 21) | (2u << 16);
		constexpr u32 BC_NE = (4u << 21) | (2u << 16);
		ANDI(SCRATCH1, regs_.R(IRREG_VFPU_CC), (u16)(1u << (inst.src2 & 0xF)));  // andi. sets cr0
		u8 *skip = BcForward(((u32)inst.src2 >> 7) & 1 ? BC_EQ : BC_NE);
		if (regs_.F(inst.dest) != regs_.F(inst.src1))
			FMR(regs_.F(inst.dest), regs_.F(inst.src1));
		SetBcTarget(skip);
		break;
	}

	case IROp::FCmpVfpuAggregate:
	{
		// any (0x10): cc & mask != 0; all (0x20): cc & mask == mask (so a zero mask sets "all").
		regs_.MapGPR(IRREG_VFPU_CC, MIPSMap::INIT);
		PPCReg cc = regs_.R(IRREG_VFPU_CC);
		const u16 mask = (u16)inst.dest;
		ANDI(SCRATCH1, cc, mask);
		CNTLZW(SCRATCH2, SCRATCH1);
		SRWI(SCRATCH2, SCRATCH2, 5);
		XORI(SCRATCH2, SCRATCH2, 1);  // any
		XORI(SCRATCH1, SCRATCH1, mask);
		CNTLZW(SCRATCH1, SCRATCH1);
		SRWI(SCRATCH1, SCRATCH1, 5);  // all
		SLWI(SCRATCH1, SCRATCH1, 5);
		SLWI(SCRATCH2, SCRATCH2, 4);
		OR(SCRATCH1, SCRATCH1, SCRATCH2);
		RLWIMI(cc, SCRATCH1, 0, 26, 27);  // bits 5..4
		regs_.MarkGPRDirty(IRREG_VFPU_CC);
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_FCondAssign(IRInst inst) {
	CONDITIONAL_DISABLE(FPU);

	switch (inst.op) {
	case IROp::FMin:
	case IROp::FMax:
	{
		// IRInterpreter: no NaN -> std::min(a, b) = b < a ? b : a, std::max(a, b) = a < b ? b : a.
		// A NaN -> the same on the raw bits as signed ints, min and max swapped when both are negative.
		const bool isMin = inst.op == IROp::FMin;
		constexpr u32 BC_LT = (12u << 21) | (0u << 16);
		constexpr u32 BC_GT = (12u << 21) | (1u << 16);
		constexpr u32 BC_NOT_LT = (4u << 21) | (0u << 16);
		constexpr u32 BC_NOT_GT = (4u << 21) | (1u << 16);
		constexpr u32 BC_ALWAYS = 20u << 21;

		regs_.Map(inst);
		PPCReg a = regs_.F(inst.src1), b = regs_.F(inst.src2), d = regs_.F(inst.dest);
		FCMPU(0, a, b);
		u8 *nanPath = BcForward(BC_UN);
		u8 *pickB = BcForward(isMin ? BC_GT : BC_LT);
		if (d != a)
			FMR(d, a);
		u8 *done1 = BcForward(BC_ALWAYS);
		SetBcTarget(pickB);
		if (d != b)
			FMR(d, b);
		u8 *done2 = BcForward(BC_ALWAYS);

		SetBcTarget(nanPath);
		int sa = NextFScratchSlot(), sb = NextFScratchSlot();
		SFS(a, REG_CTX, sa);
		SFS(b, REG_CTX, sb);
		LWZ(SCRATCH1, REG_CTX, sa);
		LWZ(SCRATCH2, REG_CTX, sb);
		AND(SCRATCH3, SCRATCH1, SCRATCH2);
		CMPI(SCRATCH3, 0);
		u8 *bothNeg = BcForward(BC_LT);
		// Not both negative: min -> take b if b < a; max -> take b if a < b.
		CMP(SCRATCH1, SCRATCH2);
		u8 *keepA1 = BcForward(isMin ? BC_NOT_GT : BC_NOT_LT);
		MR(SCRATCH1, SCRATCH2);
		SetBcTarget(keepA1);
		u8 *store1 = BcForward(BC_ALWAYS);
		// Both negative: the other one.
		SetBcTarget(bothNeg);
		CMP(SCRATCH1, SCRATCH2);
		u8 *keepA2 = BcForward(isMin ? BC_NOT_LT : BC_NOT_GT);
		MR(SCRATCH1, SCRATCH2);
		SetBcTarget(keepA2);
		SetBcTarget(store1);
		STW(SCRATCH1, REG_CTX, sa);
		LFS(d, REG_CTX, sa);

		SetBcTarget(done1);
		SetBcTarget(done2);
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_FRound(IRInst inst) {
	CONDITIONAL_DISABLE(FPU);

	switch (inst.op) {
	case IROp::FTrunc:
	{
		// fctiwz saturates like the interpreter for +-inf and out-of-range values; only NaN differs (fctiwz gives
		// 0x80000000, the interpreter 0x7fffffff). -0 gives 0 either way.
		const int js = (int)offsetof(MIPSState, jitScratch);
		PPCReg s = regs_.MapFPR(inst.src1);
		FCTIWZ(FSCRATCH1, s);
		SFD(FSCRATCH1, REG_CTX, js);
		LWZ(SCRATCH2, REG_CTX, js + 4);
		FCMPU(0, s, s);
		u8 *ordered = BcForward(BC_NOT_UN);
		MOVI2R(SCRATCH2, 0x7fffffff);
		SetBcTarget(ordered);
		regs_.DiscardFPR(inst.dest);
		STW(SCRATCH2, REG_CTX, FPRHome(inst.dest));
		break;
	}

	case IROp::FRound:
	case IROp::FCeil:
	case IROp::FFloor:
	{
		// The C: NaN -> 0x7fffffff, +-inf saturate; else (int) of round_ieee_754 (nearest, ties to even) / ceilf /
		// floorf, an exact integral value: fctiw in RN 0 / 2 / 3 gives the same, saturation included.
		PPCReg s = regs_.MapFPR(inst.src1);
		int rn = inst.op == IROp::FRound ? 0 : inst.op == IROp::FCeil ? 2 : 3;
		FloatToIntHome(inst.dest, s, rn, s, INVALID_REG);
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_FSat(IRInst inst) {
	CONDITIONAL_DISABLE(FPU);

	switch (inst.op) {
	case IROp::FSat0_1:
	case IROp::FSatMinus1_1:
	{
		// vfpu_clamp: v >= max ? max : (v <= min ? min : v). Ordered compares only: a NaN keeps v, -0 against
		// min +0 gives +0 (v <= min), against min -1 stays -0.
		constexpr u32 BC_LT = (12u << 21) | (0u << 16);
		constexpr u32 BC_GT = (12u << 21) | (1u << 16);
		constexpr u32 BC_ALWAYS = 20u << 21;
		const int one = NextFScratchSlot(), lo = NextFScratchSlot();
		LIS(SCRATCH1, 0x3F80);
		STW(SCRATCH1, REG_CTX, one);
		if (inst.op == IROp::FSat0_1)
			LI(SCRATCH1, 0);
		else
			LIS(SCRATCH1, (u16)0xBF80);
		STW(SCRATCH1, REG_CTX, lo);
		regs_.Map(inst);
		PPCReg s = regs_.F(inst.src1), d = regs_.F(inst.dest);
		LFS(FSCRATCH1, REG_CTX, one);
		FCMPU(0, s, FSCRATCH1);
		u8 *belowMax1 = BcForward(BC_LT);
		u8 *belowMax2 = BcForward(BC_UN);
		FMR(d, FSCRATCH1);
		u8 *done1 = BcForward(BC_ALWAYS);
		SetBcTarget(belowMax1);
		SetBcTarget(belowMax2);
		LFS(FSCRATCH1, REG_CTX, lo);
		FCMPU(0, s, FSCRATCH1);
		u8 *keep1 = BcForward(BC_GT);
		u8 *keep2 = BcForward(BC_UN);
		FMR(d, FSCRATCH1);
		u8 *done2 = BcForward(BC_ALWAYS);
		SetBcTarget(keep1);
		SetBcTarget(keep2);
		if (d != s)
			FMR(d, s);
		SetBcTarget(done1);
		SetBcTarget(done2);
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

// No FPSCR RN switching (Cemu's interpreter ignores RN in fctiw, and mtfsb serializes): |v| < 2^23 rounds to the
// nearest even integer as the double (v + 1.5*2^52) - 1.5*2^52 (exact, RN 0), then +-1 when that passed v for
// ceil / floor; |v| >= 2^23 is already integral (or inf / NaN). fctiwz of the integral value then saturates like
// the C's (int) of floorf / ceilf / round_ieee_754 (fctiwz too). Constants: jitScratch[12..13] = 1.5*2^52,
// [14] = 2^23f, [15] = 1.0f.
void PpcIRJitBackend::FloatToIntHome(IRReg dest, PPCReg v, int rn, PPCReg nanCheck, PPCReg modeReg) {
	constexpr u32 BC_EQ = (12u << 21) | (2u << 16);
	constexpr u32 BC_LT = (12u << 21) | (0u << 16);
	constexpr u32 BC_GT = (12u << 21) | (1u << 16);
	constexpr u32 BC_NOT_LT = (4u << 21) | (0u << 16);
	constexpr u32 BC_NOT_GT = (4u << 21) | (1u << 16);
	constexpr u32 BC_ALWAYS = 20u << 21;
	const int js = (int)offsetof(MIPSState, jitScratch);
	auto ceilAdjust = [&]() {
		FCMPU(0, FSCRATCH1, v);
		u8 *skip = BcForward(BC_NOT_LT);
		FADD(FSCRATCH1, FSCRATCH1, FSCRATCH2);
		SetBcTarget(skip);
	};
	auto floorAdjust = [&]() {
		FCMPU(0, FSCRATCH1, v);
		u8 *skip = BcForward(BC_NOT_GT);
		FSUB(FSCRATCH1, FSCRATCH1, FSCRATCH2);
		SetBcTarget(skip);
	};

	if (modeReg == INVALID_REG && rn == 1) {
		FCTIWZ(FSCRATCH1, v);
	} else {
		u8 *trunc = nullptr;
		if (modeReg != INVALID_REG) {
			ANDI(SCRATCH1, modeReg, 3);
			CMPI(SCRATCH1, 1);
			trunc = BcForward(BC_EQ);
		}
		FABS(FSCRATCH1, v);
		LFS(FSCRATCH2, REG_CTX, js + 56);
		FCMPU(0, FSCRATCH1, FSCRATCH2);
		u8 *integral = BcForward(BC_NOT_LT);  // also NaN (unordered)
		LFD(FSCRATCH2, REG_CTX, js + 48);
		FADD(FSCRATCH1, v, FSCRATCH2);
		FSUB(FSCRATCH1, FSCRATCH1, FSCRATCH2);
		if (modeReg != INVALID_REG || rn != 0)
			LFS(FSCRATCH2, REG_CTX, js + 60);
		if (modeReg != INVALID_REG) {
			CMPI(SCRATCH1, 2);
			u8 *nearest = BcForward(BC_LT);
			u8 *toFloor = BcForward(BC_GT);
			ceilAdjust();
			u8 *adjusted = BcForward(BC_ALWAYS);
			SetBcTarget(toFloor);
			floorAdjust();
			SetBcTarget(nearest);
			SetBcTarget(adjusted);
		} else if (rn == 2) {
			ceilAdjust();
		} else if (rn == 3) {
			floorAdjust();
		}
		FCTIWZ(FSCRATCH1, FSCRATCH1);
		u8 *done = BcForward(BC_ALWAYS);
		SetBcTarget(integral);
		if (trunc)
			SetBcTarget(trunc);
		FCTIWZ(FSCRATCH1, v);
		SetBcTarget(done);
	}
	SFD(FSCRATCH1, REG_CTX, js);
	LWZ(SCRATCH2, REG_CTX, js + 4);
	FCMPU(0, nanCheck, nanCheck);
	u8 *ordered = BcForward(BC_NOT_UN);
	MOVI2R(SCRATCH2, 0x7fffffff);
	SetBcTarget(ordered);
	regs_.DiscardFPR(dest);
	STW(SCRATCH2, REG_CTX, FPRHome(dest));
}

void PpcIRJitBackend::CompIR_Transfer(IRInst inst) {
	CONDITIONAL_DISABLE(FPU_XFER);

	switch (inst.op) {
	case IROp::FpCondToReg:
		regs_.MapWithExtra(inst, { { 'G', IRREG_FPCOND, 1, MIPSMap::INIT } });
		MR(regs_.R(inst.dest), regs_.R(IRREG_FPCOND));
		regs_.MarkGPRDirty(inst.dest);
		break;

	case IROp::VfpuCtrlToReg:
		// IRMeta "GT": Map takes the VFPU control register too.
		regs_.Map(inst);
		MR(regs_.R(inst.dest), regs_.R(IRREG_VFPU_CTRL_BASE + inst.src1));
		regs_.MarkGPRDirty(inst.dest);
		break;

	case IROp::FpCondFromReg:
		// fpcond = r[src1] (the VFPU frontend used to pass the reg in dest; fixed with the interpreter).
		if (inst.src1 == MIPS_REG_ZERO) {
			regs_.SetGPRImm(IRREG_FPCOND, 0);
		} else {
			regs_.MapWithExtra(inst, { { 'G', IRREG_FPCOND, 1, MIPSMap::NOINIT } });
			MR(regs_.R(IRREG_FPCOND), regs_.R(inst.src1));
			regs_.MarkGPRDirty(IRREG_FPCOND);
		}
		break;

	case IROp::FpCtrlFromReg:
		// fcr31 = r & 0x0181FFFF; fpcond = fcr31 bit 23.
		if (inst.src1 == MIPS_REG_ZERO) {
			regs_.SetGPRImm(IRREG_FCR31, 0);
			regs_.SetGPRImm(IRREG_FPCOND, 0);
			break;
		}
		regs_.MapWithExtra(inst, { { 'G', IRREG_FCR31, 1, MIPSMap::NOINIT }, { 'G', IRREG_FPCOND, 1, MIPSMap::NOINIT } });
		LIS(SCRATCH1, 0x0181);
		ORI(SCRATCH1, SCRATCH1, 0xFFFF);
		AND(regs_.R(IRREG_FCR31), regs_.R(inst.src1), SCRATCH1);
		RLWINM(regs_.R(IRREG_FPCOND), regs_.R(IRREG_FCR31), 9, 31, 31);
		regs_.MarkGPRDirty(IRREG_FCR31);
		regs_.MarkGPRDirty(IRREG_FPCOND);
		break;

	case IROp::FpCtrlToReg:
		// fcr31 bit 23 = fpcond & 1 (written back: the read updates fcr31 too); dest = fcr31.
		regs_.MapWithExtra(inst, { { 'G', IRREG_FCR31, 1, MIPSMap::INIT }, { 'G', IRREG_FPCOND, 1, MIPSMap::INIT } });
		RLWIMI(regs_.R(IRREG_FCR31), regs_.R(IRREG_FPCOND), 23, 8, 8);
		regs_.MarkGPRDirty(IRREG_FCR31);
		if (inst.dest != MIPS_REG_ZERO) {
			MR(regs_.R(inst.dest), regs_.R(IRREG_FCR31));
			regs_.MarkGPRDirty(inst.dest);
		}
		break;

	case IROp::SetCtrlVFPU:
		regs_.SetGPRImm(IRREG_VFPU_CTRL_BASE + inst.dest, inst.constant);
		break;

	case IROp::SetCtrlVFPUReg:
		if (inst.src1 == MIPS_REG_ZERO) {
			regs_.SetGPRImm(IRREG_VFPU_CTRL_BASE + inst.dest, 0);
			break;
		}
		// IRMeta "TG": Map takes the VFPU control register (dest, write-only) too, as for VfpuCtrlToReg.
		regs_.Map(inst);
		MR(regs_.R(IRREG_VFPU_CTRL_BASE + inst.dest), regs_.R(inst.src1));
		regs_.MarkGPRDirty(IRREG_VFPU_CTRL_BASE + inst.dest);
		break;

	case IROp::SetCtrlVFPUFReg:
	{
		// The FPR's bits (memcpy in the interpreter).
		FPRBitsToScratch2(inst.src1);
		PPCReg d = regs_.MapGPR(IRREG_VFPU_CTRL_BASE + inst.dest, MIPSMap::NOINIT);
		MR(d, SCRATCH2);
		regs_.MarkGPRDirty(IRREG_VFPU_CTRL_BASE + inst.dest);
		break;
	}

	case IROp::FMovFromGPR:
	{
		PPCReg s = regs_.MapGPR(inst.src1);
		regs_.DiscardFPR(inst.dest);
		STW(s, REG_CTX, FPRHome(inst.dest));
		break;
	}

	case IROp::FMovToGPR:
		if (regs_.IsFPRHomeValid(inst.src1)) {
			LWZ(regs_.MapGPR(inst.dest, MIPSMap::NOINIT), REG_CTX, FPRHome(inst.src1));
		} else {
			int slot = NextFScratchSlot();
			SFS(regs_.F(inst.src1), REG_CTX, slot);
			LWZ(regs_.MapGPR(inst.dest, MIPSMap::NOINIT), REG_CTX, slot);
		}
		break;

	default:
		CompIR_Generic(inst);
		break;
	}
}

} // namespace MIPSComp

#endif
