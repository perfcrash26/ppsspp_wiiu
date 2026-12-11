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


// The IR JIT's PowerPC back end: VFPU vector ops (Vec4 load/store, assign, pack, clamp, arith, horizontal).
#include "ppsspp_config.h"
#if PPSSPP_ARCH(POWERPC)

#include <cstddef>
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


// Vec4: four scalar lanes (IR vectors are 4-aligned, so dest and a vector source overlap fully or not at all).
// Memory goes lane by lane as swapped words (big-endian rule 3), like IRInterpreter's COMMON_BIG_ENDIAN path.
void PpcIRJitBackend::CompIR_VecLoad(IRInst inst) {
	CONDITIONAL_DISABLE(LSU_VFPU);

	switch (inst.op) {
	case IROp::LoadVec4:
		if (!regs_.IsGPRImm(inst.src1))
			regs_.MapGPR(inst.src1);
		{
		const PPCReg addr = GuestAddressReg(inst.src1, (s32)inst.constant);
		for (int i = 0; i < 4; ++i) {
			if (i)
				ADDI(SCRATCH1, i == 1 ? addr : SCRATCH1, 4);
			LWBRX(SCRATCH2, REG_MEMBASE, i ? SCRATCH1 : addr);
			regs_.DiscardFPR(inst.dest + i);
			STW(SCRATCH2, REG_CTX, FPRHome(inst.dest + i));
		}
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_VecStore(IRInst inst) {
	CONDITIONAL_DISABLE(LSU_VFPU);

	switch (inst.op) {
	case IROp::StoreVec4:
		if (!regs_.IsGPRImm(inst.src1))
			regs_.MapGPR(inst.src1);
		GuestAddress(inst.src1, (s32)inst.constant);
		for (int i = 0; i < 4; ++i) {
			if (i)
				ADDI(SCRATCH1, SCRATCH1, 4);
			FPRBitsToScratch2(inst.dest + i);
			STWBRX(SCRATCH2, REG_MEMBASE, SCRATCH1);
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

// A source vector overlapping dest by 1-3 lanes: the interpreter reads all four lanes first, a lane-by-lane copy
// would read a lane it already wrote. Those go to the fallback.

static bool PartialOverlap(IRReg dest, IRReg src) {
	int d = (int)src - (int)dest;
	return d != 0 && d > -4 && d < 4;
}

void PpcIRJitBackend::CompIR_VecAssign(IRInst inst) {
	CONDITIONAL_DISABLE(VFPU_VEC);

	switch (inst.op) {
	case IROp::Vec4Mov:
		if (PartialOverlap(inst.dest, inst.src1)) {
			CompIR_Generic(inst);
			break;
		}
		if (inst.dest != inst.src1) {
			for (int i = 0; i < 4; ++i)
				CopyFPRBits(inst.dest + i, inst.src1 + i);
		}
		break;

	case IROp::Vec4Init:
	{
		// memcpy from IRInterpreter's vec4InitValues: bits.
		static const u32 values[7][4] = {
			{ 0, 0, 0, 0 },
			{ 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000 },
			{ 0xBF800000, 0xBF800000, 0xBF800000, 0xBF800000 },
			{ 0x3F800000, 0, 0, 0 },
			{ 0, 0x3F800000, 0, 0 },
			{ 0, 0, 0x3F800000, 0 },
			{ 0, 0, 0, 0x3F800000 },
		};
		if (inst.src1 >= 7) {
			CompIR_Generic(inst);
			break;
		}
		u32 loaded = 1;  // none
		for (int i = 0; i < 4; ++i) {
			const u32 v = values[inst.src1][i];
			if (v != loaded) {
				LIS(SCRATCH2, (u16)(v >> 16));
				loaded = v;
			}
			regs_.DiscardFPR(inst.dest + i);
			STW(SCRATCH2, REG_CTX, FPRHome(inst.dest + i));
		}
		break;
	}

	case IROp::Vec4Shuffle:
	{
		// The interpreter copies through float temp[4] like Vec4Blend: lfs (the mapping) -> stfs per lane, all source
		// lanes read before any dest lane is written (dest may be the source).
		if (PartialOverlap(inst.dest, inst.src1)) {
			CompIR_Generic(inst);
			break;
		}
		int used = 0;
		for (int i = 0; i < 4; ++i)
			used |= 1 << ((inst.src2 >> (i * 2)) & 3);
		PPCReg v[4]{};
		for (int j = 0; j < 4; ++j) {
			if (used & (1 << j))
				regs_.SpillLockFPR(inst.src1 + j);
		}
		for (int j = 0; j < 4; ++j) {
			if (used & (1 << j))
				v[j] = regs_.MapFPR(inst.src1 + j);
		}
		for (int i = 0; i < 4; ++i)
			SFS(v[(inst.src2 >> (i * 2)) & 3], REG_CTX, FPRHome(inst.dest + i));
		for (int j = 0; j < 4; ++j) {
			if (used & (1 << j))
				regs_.ReleaseSpillLockFPR(inst.src1 + j);
		}
		for (int i = 0; i < 4; ++i)
			regs_.DiscardFPR(inst.dest + i);
		break;
	}

	case IROp::Vec4Blend:
	{
		// The interpreter copies through float temp[4]: every lane, kept ones too, goes lfs -> stfs (Cemu's lfs quiets
		// signalling NaNs, so raw-bit copies changed GTA's Cemu hash). Same here: each lane stored with stfs from its
		// register, or from an lfs of its home.
		if (PartialOverlap(inst.dest, inst.src1) || PartialOverlap(inst.dest, inst.src2)) {
			CompIR_Generic(inst);
			break;
		}
		for (int i = 0; i < 4; ++i) {
			const IRReg s = ((inst.constant >> i) & 1 ? inst.src2 : inst.src1) + i;
			const IRReg d = inst.dest + i;
			PPCReg v = FSCRATCH1;
			if (regs_.IsFPRMapped(s))
				v = regs_.F(s);
			else
				LFS(FSCRATCH1, REG_CTX, FPRHome(s));
			if (d != s)
				regs_.DiscardFPR(d);
			SFS(v, REG_CTX, FPRHome(d));
		}
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_VecPack(IRInst inst) {
	CONDITIONAL_DISABLE(VFPU_VEC);

	switch (inst.op) {
	case IROp::Vec2Unpack16To32:
		// dest[0] = src << 16, dest[1] = src & 0xFFFF0000 (bits, through the homes like LoadVec4).
		FPRBitsToScratch2(inst.src1);
		RLWINM(SCRATCH1, SCRATCH2, 16, 0, 15);
		RLWINM(SCRATCH2, SCRATCH2, 0, 0, 15);
		regs_.DiscardFPR(inst.dest);
		STW(SCRATCH1, REG_CTX, FPRHome(inst.dest));
		regs_.DiscardFPR(inst.dest + 1);
		STW(SCRATCH2, REG_CTX, FPRHome(inst.dest + 1));
		break;

	case IROp::Vec2Unpack16To31:
		// dest[0] = (src << 16) >> 1, dest[1] = (src & 0xFFFF0000) >> 1.
		FPRBitsToScratch2(inst.src1);
		RLWINM(SCRATCH1, SCRATCH2, 15, 1, 16);
		RLWINM(SCRATCH2, SCRATCH2, 31, 1, 16);
		regs_.DiscardFPR(inst.dest);
		STW(SCRATCH1, REG_CTX, FPRHome(inst.dest));
		regs_.DiscardFPR(inst.dest + 1);
		STW(SCRATCH2, REG_CTX, FPRHome(inst.dest + 1));
		break;

	case IROp::Vec4Unpack8To32:
		// dest[i] = byte i of src (from the low end) in the top byte. The generic C re-reads fi[src1] per lane, so
		// when src is a dest lane the later lanes see the value just written there.
		FPRBitsToScratch2(inst.src1);
		for (int i = 0; i < 4; ++i) {
			RLWINM(SCRATCH1, SCRATCH2, 24 - 8 * i, 0, 7);
			regs_.DiscardFPR(inst.dest + i);
			STW(SCRATCH1, REG_CTX, FPRHome(inst.dest + i));
			if (inst.dest + i == inst.src1)
				MR(SCRATCH2, SCRATCH1);
		}
		break;

	case IROp::Vec2Pack32To16:
	case IROp::Vec2Pack31To16:
	{
		// 32To16: (s0 >> 16) | (s1 & 0xFFFF0000); 31To16: ((s0 >> 15) & 0xFFFF) | ((s1 << 1) & 0xFFFF0000).
		const bool is31 = inst.op == IROp::Vec2Pack31To16;
		FPRBitsToScratch2(inst.src1);
		RLWINM(SCRATCH1, SCRATCH2, is31 ? 17 : 16, 16, 31);
		FPRBitsToScratch2(inst.src1 + 1);
		RLWIMI(SCRATCH1, SCRATCH2, is31 ? 1 : 0, 0, 15);
		regs_.DiscardFPR(inst.dest);
		STW(SCRATCH1, REG_CTX, FPRHome(inst.dest));
		break;
	}

	case IROp::Vec4Pack32To8:
	case IROp::Vec4Pack31To8:
	{
		// The PPC interpreter's generic C: byte i of dest = (s[i] >> 24) (32To8) or (s[i] >> 23) & 0xFF (31To8).
		const int extra = inst.op == IROp::Vec4Pack31To8 ? 1 : 0;
		for (int i = 0; i < 4; ++i) {
			FPRBitsToScratch2(inst.src1 + i);
			const int sh = (8 + 8 * i + extra) & 31;
			const int mb = 24 - 8 * i, me = 31 - 8 * i;
			if (i == 0)
				RLWINM(SCRATCH1, SCRATCH2, sh, mb, me);
			else
				RLWIMI(SCRATCH1, SCRATCH2, sh, mb, me);
		}
		regs_.DiscardFPR(inst.dest);
		STW(SCRATCH1, REG_CTX, FPRHome(inst.dest));
		break;
	}

	case IROp::Vec4DuplicateUpperBitsAndShift1:
	{
		// v |= v >> 8; v |= v >> 16; dest = v >> 1, lane by lane (a partial overlap falls back: the C goes via temps).
		if (inst.dest != inst.src1 && inst.dest < inst.src1 + 4 && inst.src1 < inst.dest + 4) {
			CompIR_Generic(inst);
			break;
		}
		for (int i = 0; i < 4; ++i) {
			FPRBitsToScratch2(inst.src1 + i);
			RLWINM(SCRATCH1, SCRATCH2, 24, 8, 31);
			OR(SCRATCH2, SCRATCH2, SCRATCH1);
			RLWINM(SCRATCH1, SCRATCH2, 16, 16, 31);
			OR(SCRATCH2, SCRATCH2, SCRATCH1);
			RLWINM(SCRATCH2, SCRATCH2, 31, 1, 31);
			regs_.DiscardFPR(inst.dest + i);
			STW(SCRATCH2, REG_CTX, FPRHome(inst.dest + i));
		}
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_VecClamp(IRInst inst) {
	CONDITIONAL_DISABLE(VFPU_VEC);

	switch (inst.op) {
	case IROp::Vec2ClampToZero:
	case IROp::Vec4ClampToZero:
	{
		// fi[dest + i] = (int)s >= 0 ? s : 0, lane by lane on the bits (a partial overlap falls back).
		const int n = inst.op == IROp::Vec4ClampToZero ? 4 : 2;
		if (inst.dest != inst.src1 && inst.dest < inst.src1 + n && inst.src1 < inst.dest + n) {
			CompIR_Generic(inst);
			break;
		}
		for (int i = 0; i < n; ++i) {
			FPRBitsToScratch2(inst.src1 + i);
			SRAWI(SCRATCH1, SCRATCH2, 31);
			ANDC(SCRATCH2, SCRATCH2, SCRATCH1);
			regs_.DiscardFPR(inst.dest + i);
			STW(SCRATCH2, REG_CTX, FPRHome(inst.dest + i));
		}
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_VecArith(IRInst inst) {
	CONDITIONAL_DISABLE(VFPU_VEC);

	switch (inst.op) {
	case IROp::Vec4Add:
		regs_.Map(inst);
		for (int i = 0; i < 4; ++i)
			FADDS(regs_.F(inst.dest + i), regs_.F(inst.src1 + i), regs_.F(inst.src2 + i));
		break;

	case IROp::Vec4Sub:
		regs_.Map(inst);
		for (int i = 0; i < 4; ++i)
			FSUBS(regs_.F(inst.dest + i), regs_.F(inst.src1 + i), regs_.F(inst.src2 + i));
		break;

	case IROp::Vec4Mul:
		regs_.Map(inst);
		for (int i = 0; i < 4; ++i)
			FMULS(regs_.F(inst.dest + i), regs_.F(inst.src1 + i), regs_.F(inst.src2 + i));
		break;

	case IROp::Vec4Div:
		// The interpreter's generic loop (no SSE / NEON here): four single divides.
		regs_.Map(inst);
		for (int i = 0; i < 4; ++i)
			FDIVS(regs_.F(inst.dest + i), regs_.F(inst.src1 + i), regs_.F(inst.src2 + i));
		break;

	case IROp::Vec4Scale:
		// The scalar in one of dest's lanes: Map treats dest as write-only and would not load it.
		if (inst.src2 >= inst.dest && inst.src2 < inst.dest + 4) {
			CompIR_Generic(inst);
			break;
		}
		regs_.Map(inst);
		for (int pass = 0; pass < 2; ++pass) {
			for (int i = 0; i < 4; ++i) {
				if ((inst.src2 == inst.dest + i) == (pass == 1))
					FMULS(regs_.F(inst.dest + i), regs_.F(inst.src1 + i), regs_.F(inst.src2));
			}
		}
		break;

	case IROp::Vec4Neg:
		regs_.Map(inst);
		for (int i = 0; i < 4; ++i)
			FNEG(regs_.F(inst.dest + i), regs_.F(inst.src1 + i));
		break;

	case IROp::Vec4Abs:
		regs_.Map(inst);
		for (int i = 0; i < 4; ++i)
			FABS(regs_.F(inst.dest + i), regs_.F(inst.src1 + i));
		break;

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_VecHoriz(IRInst inst) {
	CONDITIONAL_DISABLE(VFPU_VEC);

	switch (inst.op) {
	case IROp::Vec4Dot:
	{
		// dest in a source vector: Map treats dest as write-only and would not load that lane.
		if ((inst.dest >= inst.src1 && inst.dest < inst.src1 + 4) || (inst.dest >= inst.src2 && inst.dest < inst.src2 + 4)) {
			CompIR_Generic(inst);
			break;
		}
		regs_.Map(inst);
		// The order and fusion GCC gives IRInterpreter's a0*b0 + a1*b1 + a2*b2 + a3*b3 on the Wii U build:
		// fmuls a1*b1, then fmadds a0*b0, a2*b2, a3*b3 onto it. Keep it in step with that or the hashes split.
		auto a = [&](int i) { return regs_.F(inst.src1 + i); };
		auto b = [&](int i) { return regs_.F(inst.src2 + i); };
		FMULS(FSCRATCH1, a(1), b(1));
		FMADDS(FSCRATCH1, a(0), b(0), FSCRATCH1);
		FMADDS(FSCRATCH1, a(2), b(2), FSCRATCH1);
		FMADDS(FSCRATCH1, a(3), b(3), FSCRATCH1);
		FMR(regs_.F(inst.dest), FSCRATCH1);
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}
} // namespace MIPSComp

#endif
