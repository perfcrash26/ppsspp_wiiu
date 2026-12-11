#include "ppsspp_config.h"
#if PPSSPP_ARCH(POWERPC)

#include "Common/Math/math_util.h"
#include "Common/Serialize/Serializer.h"
#include "Core/MemMap.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSCodeUtils.h"
#include "Core/MIPS/MIPSInt.h"
#include "Core/MIPS/MIPSIntVFPU.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/MIPSDebugInterface.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include <cmath>

#include "PpcRegCache.h"
#include "ppcEmitter.h"
#include "PpcJit.h"
#include "PpcFastSqrt.h"

// vh2f / vf2h without prefixes (MIPSIntVFPU.cpp's Int_Vh2f / Int_Vf2h with the default prefixes), on the
// registers in MIPSState. The half-float work is integer bit twiddling the JIT would do no better.
static void JitVh2fNoPrefix(int vs, int vd, int sz) {
	u32 s[4];
	float d[4];
	ReadVector(reinterpret_cast<float *>(s), (VectorSize)sz, vs);
	d[0] = ExpandHalf(s[0] & 0xFFFF);
	d[1] = ExpandHalf(s[0] >> 16);
	if ((VectorSize)sz == V_Single) {
		WriteVector(d, V_Pair, vd);
		return;
	}
	d[2] = ExpandHalf(s[1] & 0xFFFF);
	d[3] = ExpandHalf(s[1] >> 16);
	WriteVector(d, V_Quad, vd);
}

static void JitVf2hNoPrefix(int vs, int vd, int sz) {
	float s[4]{};
	u32 d[4];
	ReadVector(s, (VectorSize)sz, vs);
	d[0] = ShrinkToHalf(s[0]) | ((u32)ShrinkToHalf(s[1]) << 16);
	if ((VectorSize)sz == V_Single || (VectorSize)sz == V_Pair) {
		WriteVector(reinterpret_cast<float *>(d), V_Single, vd);
		return;
	}
	d[1] = ShrinkToHalf(s[2]) | ((u32)ShrinkToHalf(s[3]) << 16);
	WriteVector(reinterpret_cast<float *>(d), V_Pair, vd);
}

const bool disablePrefixes = false;

// All functions should have CONDITIONAL_DISABLE, so we can narrow things down to a file quickly.
// Currently known non working ones should have DISABLE.

// #define CONDITIONAL_DISABLE { fpr.ReleaseSpillLocksAndDiscardTemps(); Comp_Generic(op); return; }
#define CONDITIONAL_DISABLE {}
#define DISABLE { fpr.ReleaseSpillLocksAndDiscardTemps(); Comp_Generic(op); return; }

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _RD MIPS_GET_RD(op)
#define _FS MIPS_GET_FS(op)
#define _FT MIPS_GET_FT(op)
#define _FD MIPS_GET_FD(op)
#define _SA MIPS_GET_SA(op)
#define _POS  ((op>> 6) & 0x1F)
#define _SIZE ((op>>11) & 0x1F)
#define _IMM16 (signed short)(op & 0xFFFF)
#define _IMM26 (op & 0x03FFFFFF)

using namespace PpcGen;
using namespace PpcJitConstants;

// #define USE_VMX128

namespace MIPSComp
{
	// Vector regs can overlap in all sorts of swizzled ways.
	// This does allow a single overlap in sregs[i].
	static bool IsOverlapSafeAllowS(int dreg, int di, int sn, u8 sregs[], int tn = 0, u8 tregs[] = NULL)
	{
		for (int i = 0; i < sn; ++i)
		{
			if (sregs[i] == dreg && i != di)
				return false;
		}
		for (int i = 0; i < tn; ++i)
		{
			if (tregs[i] == dreg)
				return false;
		}

		// Hurray, no overlap, we can write directly.
		return true;
	}

	static bool IsOverlapSafe(int dreg, int di, int sn, u8 sregs[], int tn = 0, u8 tregs[] = NULL)
	{
		return IsOverlapSafeAllowS(dreg, di, sn, sregs, tn, tregs) && sregs[di] != dreg;
	}

	void Jit::ApplyPrefixST(u8 *vregs, u32 prefix, VectorSize sz) {
		if (prefix == 0xE4) return;

		int n = GetNumVectorElements(sz);
		u8 origV[4];
		static const float constantArray[8] = {0.f, 1.f, 2.f, 0.5f, 3.f, 1.f/3.f, 0.25f, 1.f/6.f};

		for (int i = 0; i < n; i++)
			origV[i] = vregs[i];

		for (int i = 0; i < n; i++)
		{
			int regnum = (prefix >> (i*2)) & 3;
			int abs    = (prefix >> (8+i)) & 1;
			int negate = (prefix >> (16+i)) & 1;
			int constants = (prefix >> (12+i)) & 1;

			// Unchanged, hurray.
			if (!constants && regnum == i && !abs && !negate)
				continue;

			// This puts the value into a temp reg, so we won't write the modified value back.
			vregs[i] = fpr.GetTempV();
			if (!constants) {
				fpr.MapDirtyInV(vregs[i], origV[regnum]);
				fpr.SpillLockV(vregs[i]);

				// Prefix may say "z, z, z, z" but if this is a pair, we force to x.
				// TODO: But some ops seem to use const 0 instead?
				if (regnum >= n) {
					WARN_LOG(Log::CPU,"JIT: Invalid VFPU swizzle: %08x : %d / %d at PC = %08x (%s)", prefix, regnum, n, js.compilerPC, "(no disasm)");
					regnum = 0;
				}
				
				if (abs) {
					FABS(fpr.V(vregs[i]), fpr.V(origV[regnum]));
					if (negate)
						FNEG(fpr.V(vregs[i]), fpr.V(vregs[i]));
				} else {
					if (negate)
						FNEG(fpr.V(vregs[i]), fpr.V(origV[regnum]));
					else
						FMR(fpr.V(vregs[i]), fpr.V(origV[regnum]));
				}
			} else {
				fpr.MapRegV(vregs[i], MAP_DIRTY | MAP_NOINIT);
				fpr.SpillLockV(vregs[i]);
				MOVI2F(fpr.V(vregs[i]), constantArray[regnum + (abs<<2)], negate);
			}
		}
	}

	void Jit::GetVectorRegsPrefixD(u8 *regs, VectorSize sz, int vectorReg) {
		_assert_(js.prefixDFlag & PpcJitState::PREFIX_KNOWN);

		GetVectorRegs(regs, sz, vectorReg);
		if (js.prefixD == 0)
			return;

		int n = GetNumVectorElements(sz);
		for (int i = 0; i < n; i++) {
			// Hopefully this is rare, we'll just write it into a reg we drop.
			if (js.VfpuWriteMask(i))
				regs[i] = fpr.GetTempV();
		}
	}

	void Jit::ApplyPrefixD(const u8 *vregs, VectorSize sz) {
		_assert_(js.prefixDFlag & PpcJitState::PREFIX_KNOWN);
		if (!js.prefixD) return;

		int n = GetNumVectorElements(sz);
		for (int i = 0; i < n; i++) 	{
			if (js.VfpuWriteMask(i))
				continue;

			// vfpu_clamp: v >= max ? max : (v <= min ? min : v). NaN fails both tests and is kept;
			// -0 <= +0, so [0:1] turns -0 into +0. (fsel-based fmax/fmin got both wrong.)
			int sat = (js.prefixD >> (i * 2)) & 3;
			if (sat == 1 || sat == 3) {
				fpr.MapRegV(vregs[i], MAP_DIRTY);
				PPCReg v = fpr.V(vregs[i]);
				MOVI2F(FPR6, sat == 1 ? 0.0f : -1.0f);
				MOVI2F(FPR7, 1.0f);
				FCMPU(0, v, FPR7);
				PpcGen::FixupBranch gtMax = B_Cond(_BGT);
				PpcGen::FixupBranch eqMax = B_Cond(_BEQ);
				FCMPU(0, v, FPR6);
				PpcGen::FixupBranch ltMin = B_Cond(_BLT);
				PpcGen::FixupBranch eqMin = B_Cond(_BEQ);
				PpcGen::FixupBranch keep = B();
				SetJumpTarget(gtMax);
				SetJumpTarget(eqMax);
				FMR(v, FPR7);
				PpcGen::FixupBranch done = B();
				SetJumpTarget(ltMin);
				SetJumpTarget(eqMin);
				FMR(v, FPR6);
				SetJumpTarget(keep);
				SetJumpTarget(done);
			}
		}
	}

	// A run of float loads (lv.s = 50 or lwc1 = 49) off the same base register is compiled together: the host address
	// once, every byte-swapped integer load and its scratch store, then every float reload, each from its own slot.
	// One shared slot made each load wait for the previous store to land (load-hit-store); God of War's hottest JIT
	// blocks were runs of 12-24 such loads. The later ops of the run are eaten (EatInstruction: pc and cycles as if
	// compiled one by one).
	int Jit::FuseFloatLoads(int opc, int rs, s32 imm0) {
		if (js.inDelaySlot || gpr.IsImm(rs) || rs == 0)
			return 0;
		struct Load { s32 off; int reg; } ld[8];
		int n = 0;
		for (; n < 8; n++) {
			const MIPSOpcode nx = Memory::Read_Instruction(js.compilerPC + 4 * n, true);
			if ((int)(nx >> 26) != opc || (int)((nx >> 21) & 31) != rs)
				break;
			const s32 im = opc == 49 ? (s32)(s16)(nx & 0xFFFF) : (s32)(s16)(nx & 0xFFFC);
			const s32 off = im - imm0;
			if (off < -32768 || off > 32767)
				break;
			ld[n].off = off;
			ld[n].reg = opc == 49 ? (int)((nx >> 16) & 31) : 32 + (int)(((nx >> 16) & 0x1f) | ((nx & 3) << 5));
		}
		if (n < 2)
			return 0;
		for (int i = 0; i < n; i++) {
			fpr.MapReg(ld[i].reg, MAP_DIRTY | MAP_NOINIT);
			fpr.SpillLock(ld[i].reg);
		}
		gpr.MapReg(rs);
		const PPCReg hb = HostBase(rs, js.compilerPC + 4 * n);
		if (hb != INVALID_REG) {
			ADDI(SREG, hb, imm0);
		} else {
			SetRegToEffectiveAddress(SREG, rs, imm0);
			ADD(SREG, SREG, BASEREG);
		}
		const int at = offsetof(MIPSState, jitFScratch);
		for (int i = 0; i < n; i++) {
			MOVI2R(R9, ld[i].off);
			LWBRX(R6, SREG, R9);
			STW(R6, CTXREG, at + 4 * i);
		}
		for (int i = 0; i < n; i++)
			LFS(fpr.R(ld[i].reg), CTXREG, at + 4 * i);
		fpr.ReleaseSpillLocksAndDiscardTemps();
		for (int i = 1; i < n; i++)
			EatInstruction(Memory::Read_Instruction(js.compilerPC + 4, true));
		return n;
	}

	void Jit::Comp_SV(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		s32 imm = (signed short)(op&0xFFFC);
		int vt = ((op >> 16) & 0x1f) | ((op & 3) << 5);
		int rs = _RS;

		if (!g_Config.bFastMemory) {
			DISABLE;
		}

		bool doCheck = false;
		switch (op >> 26)
		{
		case 50: //lv.s  // VI(vt) = Memory::Read_U32(addr);
			if (FuseFloatLoads(50, rs, imm))
				break;
			{
				// CC might be set by slow path below, so load regs first.
				fpr.MapRegV(vt, MAP_DIRTY | MAP_NOINIT);
				PPCReg ra = BASEREG, rb = SREG;
				if (gpr.IsImm(rs)) {
					u32 addr = (imm + gpr.GetImm(rs)) & Memory::MEMVIEW32_MASK;
					MOVI2R(SREG, addr);
				} else {
					gpr.MapReg(rs);
					MemEA(rs, imm, ra, rb);
				}

				LoadFloatSwap(fpr.V(vt), ra, rb);
			}
			break;

		case 58: //sv.s   // Memory::Write_U32(VI(vt), addr);
			{
				// CC might be set by slow path below, so load regs first.
				fpr.MapRegV(vt);
				PPCReg ra = BASEREG, rb = SREG;
				if (gpr.IsImm(rs)) {
					u32 addr = (imm + gpr.GetImm(rs)) & Memory::MEMVIEW32_MASK;
					MOVI2R(SREG, addr);
				} else {
					gpr.MapReg(rs);
					MemEA(rs, imm, ra, rb);
				}
				SaveFloatSwap(fpr.V(vt), ra, rb);
			}
			break;


		default:
			DISABLE;
		}
	}

	void Jit::Comp_SVQ(MIPSOpcode op) {
		// Comp_Generic(op);
		CONDITIONAL_DISABLE;

		int imm = (signed short)(op&0xFFFC);
		int vt = (((op >> 16) & 0x1f)) | ((op&1) << 5);
		int rs = _RS;

		if (!g_Config.bFastMemory) {
			DISABLE;
		}

		bool doCheck = false;
		switch (op >> 26)
		{
		case 54: //lv.q
			{
				u8 vregs[4];
				GetVectorRegs(vregs, V_Quad, vt);
				fpr.MapRegsAndSpillLockV(vregs, V_Quad, MAP_DIRTY | MAP_NOINIT);

				if (gpr.IsImm(rs)) {
					u32 addr = (imm + gpr.GetImm(rs)) & Memory::MEMVIEW32_MASK;
					MOVI2R(SREG, addr + (u32)Memory::base);
				} else {
					gpr.MapReg(rs);
					const PPCReg hb = HostBase(rs, 0);
					if (hb != INVALID_REG) {
						ADDI(SREG, hb, imm);
					} else {
						SetRegToEffectiveAddress(SREG, rs, imm);
						ADD(SREG, SREG, BASEREG);
					}
				}

				// four slots, the reloads after all four stores (no load-hit-store chain)
				const int at = offsetof(MIPSState, jitFScratch);
				for (int i = 0; i < 4; i++) {
					MOVI2R(R9, i * 4);
					LWBRX(R6, SREG, R9);
					STW(R6, CTXREG, at + 4 * i);
				}
				for (int i = 0; i < 4; i++)
					LFS(fpr.V(vregs[i]), CTXREG, at + 4 * i);
			}
			break;

		case 62: //sv.q
			{
				// CC might be set by slow path below, so load regs first.
				u8 vregs[4];
				GetVectorRegs(vregs, V_Quad, vt);
				fpr.MapRegsAndSpillLockV(vregs, V_Quad, 0);

				if (gpr.IsImm(rs)) {
					u32 addr = (imm + gpr.GetImm(rs)) & Memory::MEMVIEW32_MASK;
					MOVI2R(SREG, addr + (u32)Memory::base);
				} else {
					gpr.MapReg(rs);
					const PPCReg hb = HostBase(rs, 0);
					if (hb != INVALID_REG) {
						ADDI(SREG, hb, imm);
					} else {
						SetRegToEffectiveAddress(SREG, rs, imm);
						ADD(SREG, SREG, BASEREG);
					}
				}

				for (int i = 0; i < 4; i++) {			
					MOVI2R(R9, i * 4);
					SaveFloatSwap(fpr.V(vregs[i]), SREG, R9);
				}
			}
			break;

		default:
			DISABLE;
			break;
		}
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_VPFX(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		int data = op & 0xFFFFF;
		int regnum = (op >> 24) & 3;
		switch (regnum) {
		case 0:  // S
			js.prefixS = data;
			js.prefixSFlag = PpcJitState::PREFIX_KNOWN_DIRTY;
			break;
		case 1:  // T
			js.prefixT = data;
			js.prefixTFlag = PpcJitState::PREFIX_KNOWN_DIRTY;
			break;
		case 2:  // D
			js.prefixD = data;
			js.prefixDFlag = PpcJitState::PREFIX_KNOWN_DIRTY;
			break;
		default:
			ERROR_LOG(Log::CPU,"VPFX - bad regnum %i : data=%08x", regnum, data);
			break;
		}
	}

	void Jit::Comp_VVectorInit(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		// WARNING: No prefix support!
		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		switch ((op >> 16) & 0xF)
		{
		case 6: // v=zeros; break;  //vzero
			MOVI2F(FPR5, 0.0f);
			break;
		case 7: // v=ones; break;   //vone
			MOVI2F(FPR5, 1.0f);
			break;
		default:
			DISABLE;
			break;
		}

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);

		u8 dregs[4];
		GetVectorRegsPrefixD(dregs, sz, _VD);
		fpr.MapRegsAndSpillLockV(dregs, sz, MAP_NOINIT | MAP_DIRTY);

		for (int i = 0; i < n; ++i)
			FMR(fpr.V(dregs[i]), FPR5);

		ApplyPrefixD(dregs, sz);

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_VMatrixInit(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		MatrixSize sz = GetMtxSize(op);
		int n = GetMatrixSide(sz);

		u8 dregs[16];
		GetMatrixRegs(dregs, sz, _VD);

		switch ((op >> 16) & 0xF) {
		case 3: // vmidt
			MOVI2F(FPR6, 0.0f);
			MOVI2F(FPR7, 1.0f);
			for (int a = 0; a < n; a++) {
				for (int b = 0; b < n; b++) {
					fpr.MapRegV(dregs[a * 4 + b], MAP_DIRTY | MAP_NOINIT);
					FMR(fpr.V(dregs[a * 4 + b]), a == b ? FPR7 : FPR6);
				}
			}
			break;
		case 6: // vmzero
			MOVI2F(FPR6, 0.0f);
			for (int a = 0; a < n; a++) {
				for (int b = 0; b < n; b++) {
					fpr.MapRegV(dregs[a * 4 + b], MAP_DIRTY | MAP_NOINIT);
					FMR(fpr.V(dregs[a * 4 + b]), FPR6);
				}
			}
			break;
		case 7: // vmone
			MOVI2F(FPR7, 1.0f);
			for (int a = 0; a < n; a++) {
				for (int b = 0; b < n; b++) {
					fpr.MapRegV(dregs[a * 4 + b], MAP_DIRTY | MAP_NOINIT);
					FMR(fpr.V(dregs[a * 4 + b]), FPR7);
				}
			}
			break;
		}

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_VDot(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		int vd = _VD;
		int vs = _VS;
		int vt = _VT;
		VectorSize sz = GetVecSize(op);

		// TODO: Force read one of them into regs? probably not.
		u8 sregs[4], tregs[4], dregs[1];
		GetVectorRegsPrefixS(sregs, sz, vs);
		GetVectorRegsPrefixT(tregs, sz, vt);
		GetVectorRegsPrefixD(dregs, V_Single, vd);

		// TODO: applyprefixST here somehow (shuffle, etc...)
		fpr.MapRegsAndSpillLockV(sregs, sz, 0);
		fpr.MapRegsAndSpillLockV(tregs, sz, 0);
		FMULS(FPR6, fpr.V(sregs[0]), fpr.V(tregs[0]));

		int n = GetNumVectorElements(sz);
		for (int i = 1; i < n; i++) {
			// sum += s[i]*t[i];
			FMADDS(FPR6, fpr.V(sregs[i]), fpr.V(tregs[i]), FPR6);
		}
		fpr.ReleaseSpillLocksAndDiscardTemps();

		fpr.MapRegV(dregs[0], MAP_NOINIT | MAP_DIRTY);

		// TODO: applyprefixD here somehow (write mask etc..)
		FMR(fpr.V(dregs[0]), FPR6);
		ApplyPrefixD(dregs, V_Single);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_VecDo3(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		
		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		int vd = _VD;
		int vs = _VS;
		int vt = _VT;

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);

		u8 sregs[4], tregs[4], dregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixT(tregs, sz, _VT);
		GetVectorRegsPrefixD(dregs, sz, _VD);

		MIPSReg tempregs[4];
		for (int i = 0; i < n; i++) {
			if (!IsOverlapSafe(dregs[i], i, n, sregs, n, tregs)) {
				tempregs[i] = fpr.GetTempV();
			} else {
				tempregs[i] = dregs[i];
			}
		}

		for (int i = 0; i < n; i++) {
			fpr.MapDirtyInInV(tempregs[i], sregs[i], tregs[i]);
			switch (op >> 26) {
			case 24: //VFPU0
				switch ((op >> 23)&7) {
				case 0: // d[i] = s[i] + t[i]; break; //vadd
					FADDS(fpr.V(tempregs[i]), fpr.V(sregs[i]), fpr.V(tregs[i]));
					break;
				case 1: // d[i] = s[i] - t[i]; break; //vsub
					FSUBS(fpr.V(tempregs[i]), fpr.V(sregs[i]), fpr.V(tregs[i]));
					break;
				case 7: // d[i] = s[i] / t[i]; break; //vdiv
					FDIVS(fpr.V(tempregs[i]), fpr.V(sregs[i]), fpr.V(tregs[i]));
					break;
				default:
					DISABLE;
				}
				break;
			case 25: //VFPU1
				switch ((op >> 23) & 7) {
				case 0: // d[i] = s[i] * t[i]; break; //vmul
					FMULS(fpr.V(tempregs[i]), fpr.V(sregs[i]), fpr.V(tregs[i]));
					break;
				default:
					DISABLE;
				}
				break;
			case 27: //VFPU3				
				// DISABLE
		
				switch ((op >> 23) & 7)	{
				case 2:  // vmin
					FMIN(fpr.V(tempregs[i]), fpr.V(sregs[i]), fpr.V(tregs[i]));
					break;
				case 3:  // vmax
					FMAX(fpr.V(tempregs[i]), fpr.V(sregs[i]), fpr.V(tregs[i]));
					break;
				case 6:  // vsge: s >= t ? 1 : 0, NaN -> 0
				case 7:  // vslt: s < t ? 1 : 0, NaN -> 0
				{
					// FSEL on s - t got inf - inf (NaN) wrong: compare instead, unordered sets neither LT nor GT/EQ
					MOVI2F(FPR6, 1.0f);
					MOVI2F(FPR7, 0.0f);
					FCMPU(0, fpr.V(sregs[i]), fpr.V(tregs[i]));
					if (((op >> 23) & 7) == 6)
						CROR(2, 1, 2);  // EQ |= GT
					else
						CROR(2, 0, 0);  // EQ = LT
					FMR(fpr.V(tempregs[i]), FPR7);
					PpcGen::FixupBranch no = B_Cond(_BNE);
					FMR(fpr.V(tempregs[i]), FPR6);
					SetJumpTarget(no);
					break;
				}
				default:
					DISABLE;
				}
				break;

			default:
				DISABLE;
			}
		}

		for (int i = 0; i < n; i++) {
			if (dregs[i] != tempregs[i]) {
				fpr.MapDirtyInV(dregs[i], tempregs[i]);
				FMR(fpr.V(dregs[i]), fpr.V(tempregs[i]));
			}
		}
		ApplyPrefixD(dregs, sz);
		
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// The interpreter's formulas (Int_VV2Op, USE_VFPU_SQRT false), for the JIT to call.
	static float JitVrsq(float x) { return 1.0f / PpcSqrtf(x); }
	static float JitVsqrt(float x) { return fabsf(PpcSqrtf(x)); }
	static float JitVnsin(float x) { return -vfpu_sin(x); }

	typedef float (*VV2OpFunc)(float);
	static VV2OpFunc VV2OpHelper(int optype) {
		switch (optype) {
		case 17: return &JitVrsq;
		case 18: return &vfpu_sin;
		case 19: return &vfpu_cos;
		case 20: return &vfpu_exp2;
		case 21: return &vfpu_log2;
		case 22: return &JitVsqrt;
		case 23: return &vfpu_asin;
		case 26: return &JitVnsin;
		case 28: return &vfpu_rexp2;
		default: return nullptr;
		}
	}

	void Jit::Comp_VV2Op(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		// Pre-processing: Eliminate silly no-op VMOVs, common in Wipeout Pure
		if (((op >> 16) & 0x1f) == 0 && _VS == _VD && js.HasNoPrefix()) {
			return;
		}
		// vsat1 applies only the D prefix's write mask (Int_VV2Op): leave a D prefix to the interpreter
		if (((op >> 16) & 0x1f) == 5 && js.prefixD != 0) {
			DISABLE;
		}

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);
		if (((op >> 16) & 0x1f) == 5) {
			MOVI2F(FPR7, 1.0f);
			FNEG(FPR8, FPR7);
		}

		u8 sregs[4], dregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixD(dregs, sz, _VD);

		MIPSReg tempregs[4];
		for (int i = 0; i < n; ++i) {
			if (!IsOverlapSafe(dregs[i], i, n, sregs)) {
				tempregs[i] = fpr.GetTempV();
			} else {
				tempregs[i] = dregs[i];
			}
		}

		// Warning: sregs[i] and tempxregs[i] may be the same reg.
		// Helps for vmov, hurts for vrcp, etc.
		for (int i = 0; i < n; ++i) {
			switch ((op >> 16) & 0x1f) {
			case 0: // d[i] = s[i]; break; //vmov
				// Probably for swizzle.
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				FMR(fpr.V(tempregs[i]), fpr.V(sregs[i]));
				break;
			case 1: // d[i] = fabsf(s[i]); break; //vabs
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				FABS(fpr.V(tempregs[i]), fpr.V(sregs[i]));
				break;
			case 2: // d[i] = -s[i]; break; //vneg
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				FNEG(fpr.V(tempregs[i]), fpr.V(sregs[i]));
				break;

			/*  These are probably just as broken as the prefix.
			case 4: // if (s[i] < 0) d[i] = 0; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} break;    // vsat0
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				MOVI2F(S0, 0.5f, R0);
				VABS(S1, fpr.V(sregs[i]));                          // S1 = fabs(x)
				VSUB(fpr.V(tempregs[i]), fpr.V(sregs[i]), S0);     // S2 = fabs(x-0.5f) {VABD}
				VABS(fpr.V(tempregs[i]), fpr.V(tempregs[i]));
				VSUB(fpr.V(tempregs[i]), S1, fpr.V(tempregs[i])); // v[i] = S1 - S2 + 0.5f
				VADD(fpr.V(tempregs[i]), fpr.V(tempregs[i]), S0);
				break;
			case 5: // if (s[i] < -1.0f) d[i] = -1.0f; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} break;  // vsat1
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				MOVI2F(S0, 1.0f, R0);
				VABS(S1, fpr.V(sregs[i]));                          // S1 = fabs(x)
				VSUB(fpr.V(tempregs[i]), fpr.V(sregs[i]), S0);     // S2 = fabs(x-1.0f) {VABD}
				VABS(fpr.V(tempregs[i]), fpr.V(tempregs[i]));
				VSUB(fpr.V(tempregs[i]), S1, fpr.V(tempregs[i])); // v[i] = S1 - S2
				break;
				*/

			case 5: // vsat1: s < -1 ? -1 : s > 1 ? 1 : s, NaN unchanged (fsel takes its last operand for NaN)
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				FSUBS(FPR6, fpr.V(sregs[i]), FPR7);          // s - 1
				FSEL(FPR9, FPR6, FPR7, fpr.V(sregs[i]));     // s >= 1 ? 1 : s
				FSUBS(FPR6, FPR8, fpr.V(sregs[i]));          // -1 - s
				FSEL(fpr.V(tempregs[i]), FPR6, FPR8, FPR9);  // s <= -1 ? -1 : that
				break;
			case 16: // d[i] = 1.0f / s[i]; break; //vrcp
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				MOVI2F(FPR6, 1.0f);
				FDIVS(fpr.V(tempregs[i]), FPR6, fpr.V(sregs[i]));
				break;
			// No fsqrt on the 750, and vsin & co are LUT emulations of the PSP: call the interpreter's own C helpers
			// (identical results). The register cache only allocates callee-saved registers (FPR14-31, R20-31), so a
			// call clobbers nothing mapped; the argument and result go through FPR1.
			case 17: // vrsq
			case 18: // vsin
			case 19: // vcos
			case 20: // vexp2
			case 21: // vlog2
			case 22: // vsqrt
			case 23: // vasin
			case 26: // vnsin
			case 28: // vrexp2
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				FMR(FPR1, fpr.V(sregs[i]));
				QuickCallFunction((void *)VV2OpHelper((op >> 16) & 0x1f));
				FMR(fpr.V(tempregs[i]), FPR1);
				break;
			case 24: // d[i] = -1.0f / s[i]; break; // vnrcp
				fpr.MapDirtyInV(tempregs[i], sregs[i]);
				MOVI2F(FPR6, -1.0f);
				FDIVS(fpr.V(tempregs[i]), FPR6, fpr.V(sregs[i]));
				break;
			default:
				DISABLE;
				break;
			}
		}

		for (int i = 0; i < n; ++i) {
			if (dregs[i] != tempregs[i]) {
				fpr.MapDirtyInV(dregs[i], tempregs[i]);
				FMR(fpr.V(dregs[i]), fpr.V(tempregs[i]));
			}
		}

		ApplyPrefixD(dregs, sz);

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_Mftv(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		int imm = op & 0xFF;
		MIPSGPReg rt = _RT;
		switch ((op >> 21) & 0x1f)
		{
		case 3: //mfv / mfvc
			// rt = 0, imm = 255 appears to be used as a CPU interlock by some games.
			if (rt != 0) {
				if (imm < 128) {  //R(rt) = VI(imm);
					fpr.FlushV(imm);
					gpr.MapReg(rt, MAP_NOINIT | MAP_DIRTY);
					LWZ(gpr.R(rt), CTXREG, fpr.GetMipsRegOffsetV(imm));
				} else if (imm < 128 + VFPU_CTRL_MAX) { //mfvc: R(rt) = vfpuCtrl[imm - 128]
					// Known prefixes may only be in js: store them first. CC lives in memory (vcmp writes it there).
					FlushPrefixV();
					gpr.MapReg(rt, MAP_NOINIT | MAP_DIRTY);
					LWZ(gpr.R(rt), CTXREG, offsetof(MIPSState, vfpuCtrl) + 4 * (imm - 128));
				} else {
					//ERROR - maybe need to make this value too an "interlock" value?
					ERROR_LOG(Log::CPU,"mfv - invalid register %i", imm);
				}
			}
			break;

		case 7: // mtv
			if (imm < 128) {
				gpr.FlushR(rt);
				fpr.MapRegV(imm, MAP_DIRTY | MAP_NOINIT);
				LFS(fpr.V(imm), CTXREG, gpr.GetMipsRegOffset(rt));
			} else if (imm < 128 + VFPU_CTRL_MAX) { //mtvc //currentMIPS->vfpuCtrl[imm - 128] = R(rt);
				gpr.MapReg(rt);
				STW(gpr.R(rt), CTXREG, offsetof(MIPSState, vfpuCtrl) + 4 * (imm - 128));
				//gpr.BindToRegister(rt, true, false);
				//MOV(32, M(&mips_->vfpuCtrl[imm - 128]), gpr.R(rt));

				// TODO: Optimization if rt is Imm?
				// Set these BEFORE disable!
				if (imm - 128 == VFPU_CTRL_SPREFIX) {
					js.prefixSFlag = PpcJitState::PREFIX_UNKNOWN;
				} else if (imm - 128 == VFPU_CTRL_TPREFIX) {
					js.prefixTFlag = PpcJitState::PREFIX_UNKNOWN;
				} else if (imm - 128 == VFPU_CTRL_DPREFIX) {
					js.prefixDFlag = PpcJitState::PREFIX_UNKNOWN;
				}
			} else {
				//ERROR
				_dbg_assert_msg_(0,"mtv - invalid register");
			}
			break;

		default:
			DISABLE;
		}

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_Vmfvc(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		int vs = _VS;
		int imm = op & 0xFF;
		if (imm >= 128 && imm < 128 + VFPU_CTRL_MAX) {
			fpr.MapRegV(vs);
			ADDI(SREG, CTXREG, offsetof(MIPSState, vfpuCtrl[0]) + (imm - 128) * 4);
			LFS(fpr.V(vs), SREG, 0);
			fpr.ReleaseSpillLocksAndDiscardTemps();
		}
	}

	void Jit::Comp_Vmtvc(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		int vs = _VS;
		int imm = op & 0xFF;
		if (imm >= 128 && imm < 128 + VFPU_CTRL_MAX) {
			fpr.MapRegV(vs);
			ADDI(SREG, CTXREG, offsetof(MIPSState, vfpuCtrl[0]) + (imm - 128) * 4);
			SFS(fpr.V(vs), SREG, 0);
			fpr.ReleaseSpillLocksAndDiscardTemps();

			if (imm - 128 == VFPU_CTRL_SPREFIX) {
				js.prefixSFlag = PpcJitState::PREFIX_UNKNOWN;
			} else if (imm - 128 == VFPU_CTRL_TPREFIX) {
				js.prefixTFlag = PpcJitState::PREFIX_UNKNOWN;
			} else if (imm - 128 == VFPU_CTRL_DPREFIX) {
				js.prefixDFlag = PpcJitState::PREFIX_UNKNOWN;
			}
		}
	}

	void Jit::Comp_Vmmov(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		// TODO: This probably ignores prefixes?
		//if (js.MayHavePrefix()) {
		//	DISABLE;
		//}

		if (_VS == _VD) {
			// A lot of these in Wipeout... Just drop the instruction entirely.
			return;	
		}

		MatrixSize sz = GetMtxSize(op);
		int n = GetMatrixSide(sz);

		u8 sregs[16], dregs[16];
		GetMatrixRegs(sregs, sz, _VS);
		GetMatrixRegs(dregs, sz, _VD);

		// Rough overlap check.
		bool overlap = false;
		if (GetMtx(_VS) == GetMtx(_VD)) {
			// Potential overlap (guaranteed for 3x3 or more).
			overlap = true;
		}

		if (overlap) {
			// Not so common, fallback.
			DISABLE;
		} else {
			for (int a = 0; a < n; a++) {
				for (int b = 0; b < n; b++) {
					fpr.MapDirtyInV(dregs[a * 4 + b], sregs[a * 4 + b]);
					FMR(fpr.V(dregs[a * 4 + b]), fpr.V(sregs[a * 4 + b]));
				}
			}
			fpr.ReleaseSpillLocksAndDiscardTemps();
		}
	}

	void Jit::Comp_VScl(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);

		u8 sregs[4], dregs[4], treg;
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegs(&treg, V_Single, _VT);
		GetVectorRegsPrefixD(dregs, sz, _VD);

		// Move to S0 early, so we don't have to worry about overlap with scale.
		fpr.LoadToRegV(FPR6, treg);

		// For prefixes to work, we just have to ensure that none of the output registers spill
		// and that there's no overlap.
		MIPSReg tempregs[4];
		for (int i = 0; i < n; ++i) {
			if (!IsOverlapSafe(dregs[i], i, n, sregs)) {
				// Need to use temp regs
				tempregs[i] = fpr.GetTempV();
			} else {
				tempregs[i] = dregs[i];
			}
		}

		// The meat of the function!
		for (int i = 0; i < n; i++) {
			fpr.MapDirtyInV(tempregs[i], sregs[i]);
			FMULS(fpr.V(tempregs[i]), fpr.V(sregs[i]), FPR6);
		}

		for (int i = 0; i < n; i++) {
			// All must be mapped for prefixes to work.
			if (dregs[i] != tempregs[i]) {
				fpr.MapDirtyInV(dregs[i], tempregs[i]);
				FMR(fpr.V(dregs[i]), fpr.V(tempregs[i]));
			}
		}

		ApplyPrefixD(dregs, sz);

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_Vmmul(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		// TODO: This probably ignores prefixes?
		if (js.MayHavePrefix() || disablePrefixes) {
			DISABLE;
		}

		MatrixSize sz = GetMtxSize(op);
		int n = GetMatrixSide(sz);

		u8 sregs[16], tregs[16], dregs[16];
		GetMatrixRegs(sregs, sz, _VS);
		GetMatrixRegs(tregs, sz, _VT);
		GetMatrixRegs(dregs, sz, _VD);

		// Rough overlap check.
		bool overlap = false;
		if (GetMtx(_VS) == GetMtx(_VD) || GetMtx(_VT) == GetMtx(_VD)) {
			// Potential overlap (guaranteed for 3x3 or more).
			overlap = true;
		}

		if (overlap) {
			DISABLE;
		} else {
			for (int a = 0; a < n; a++) {
				for (int b = 0; b < n; b++) {
					fpr.MapInInV(sregs[b * 4], tregs[a * 4]);
					FMULS(FPR6, fpr.V(sregs[b * 4]), fpr.V(tregs[a * 4]));
					for (int c = 1; c < n; c++) {
						fpr.MapInInV(sregs[b * 4 + c], tregs[a * 4 + c]);
						FMADDS(FPR6, fpr.V(sregs[b * 4 + c]), fpr.V(tregs[a * 4 + c]), FPR6);
					}
					fpr.MapRegV(dregs[a * 4 + b], MAP_DIRTY | MAP_NOINIT);
					FMR(fpr.V(dregs[a * 4 + b]), FPR6);
				}
			}
			fpr.ReleaseSpillLocksAndDiscardTemps();
		}
	}

	void Jit::Comp_Vmscl(MIPSOpcode op) {
		DISABLE;
	}

	void Jit::Comp_Vtfm(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		// TODO: This probably ignores prefixes?  Or maybe uses D?
		if (js.MayHavePrefix() || disablePrefixes) {
			DISABLE;
		}

		VectorSize sz = GetVecSize(op);
		MatrixSize msz = GetMtxSize(op);
		int n = GetNumVectorElements(sz);
		int ins = (op >> 23) & 7;

		bool homogenous = false;
		if (n == ins) {
			n++;
			sz = (VectorSize)((int)(sz) + 1);
			msz = (MatrixSize)((int)(msz) + 1);
			homogenous = true;
		}
		// Otherwise, n should already be ins + 1.
		else if (n != ins + 1) {
			DISABLE;
		}

		u8 sregs[16], dregs[4], tregs[4];
		GetMatrixRegs(sregs, msz, _VS);
		GetVectorRegs(tregs, sz, _VT);
		GetVectorRegs(dregs, sz, _VD);

		// D overlapping neither S nor T: the last multiply-add of each lane writes D directly (no temp + two fmr per
		// lane, and no temps crowding the 18 FPRs).
		bool overlap = false;
		for (int i = 0; i < n; i++)
			for (int k = 0; k < n; k++)
				overlap |= dregs[i] == tregs[k] || dregs[i] == sregs[k * 4 + 0] || dregs[i] == sregs[k * 4 + 1] ||
					dregs[i] == sregs[k * 4 + 2] || dregs[i] == sregs[k * 4 + 3];
		if (!overlap) {
			for (int i = 0; i < n; i++) {
				fpr.MapRegV(dregs[i], MAP_NOINIT | MAP_DIRTY);
				fpr.SpillLockV(dregs[i]);
				fpr.MapInInV(sregs[i * 4], tregs[0]);
				FMULS(FPR6, fpr.V(sregs[i * 4]), fpr.V(tregs[0]));
				for (int k = 1; k < n; k++) {
					PPCReg out = k == n - 1 ? fpr.V(dregs[i]) : FPR6;
					if (!homogenous || k != n - 1) {
						fpr.MapInInV(sregs[i * 4 + k], tregs[k]);
						FMADDS(out, fpr.V(sregs[i * 4 + k]), fpr.V(tregs[k]), FPR6);
					} else {
						fpr.MapRegV(sregs[i * 4 + k]);
						FADDS(out, FPR6, fpr.V(sregs[i * 4 + k]));
					}
				}
			}
			fpr.ReleaseSpillLocksAndDiscardTemps();
			return;
		}

		int tempregs[4];
		for (int i = 0; i < n; i++) {
			fpr.MapInInV(sregs[i * 4], tregs[0]);
			FMULS(FPR6, fpr.V(sregs[i * 4]), fpr.V(tregs[0]));
			for (int k = 1; k < n; k++) {
				if (!homogenous || k != n - 1) {
					fpr.MapInInV(sregs[i * 4 + k], tregs[k]);
					FMADDS(FPR6, fpr.V(sregs[i * 4 + k]), fpr.V(tregs[k]), FPR6);
				} else {
					fpr.MapRegV(sregs[i * 4 + k]);
					FADDS(FPR6, FPR6, fpr.V(sregs[i * 4 + k]));
				}
			}

			int temp = fpr.GetTempV();
			fpr.MapRegV(temp, MAP_NOINIT | MAP_DIRTY);
			fpr.SpillLockV(temp);
			FMR(fpr.V(temp), FPR6);
			tempregs[i] = temp;
		}
		for (int i = 0; i < n; i++) {
			u8 temp = tempregs[i];
			fpr.MapRegV(dregs[i], MAP_NOINIT | MAP_DIRTY);
			FMR(fpr.V(dregs[i]), fpr.V(temp));
		}

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// vhdp: vdot with the last S element forced to 1 (Int_VHdp rewrites the S prefix that way): without an S prefix
	// that is s[0..n-2] . t[0..n-2] + t[n-1].
	void Jit::Comp_VHdp(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (js.HasUnknownPrefix() || js.HasSPrefix() || disablePrefixes)
			DISABLE;

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);
		u8 sregs[4], tregs[4], dregs[1];
		GetVectorRegs(sregs, sz, _VS);
		GetVectorRegsPrefixT(tregs, sz, _VT);
		GetVectorRegsPrefixD(dregs, V_Single, _VD);

		fpr.MapRegsAndSpillLockV(sregs, sz, 0);
		fpr.MapRegsAndSpillLockV(tregs, sz, 0);
		FMR(FPR8, fpr.V(tregs[n - 1]));
		for (int i = 0; i < n - 1; i++)
			FMADDS(FPR8, fpr.V(sregs[i]), fpr.V(tregs[i]), FPR8);
		fpr.MapRegV(dregs[0], MAP_NOINIT | MAP_DIRTY);
		FMR(fpr.V(dregs[0]), FPR8);
		ApplyPrefixD(dregs, V_Single);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_VCrs(MIPSOpcode op) {
		DISABLE;
	}

	void Jit::Comp_VDet(MIPSOpcode op) {
		DISABLE;
	}

	void Jit::Comp_Vi2x(MIPSOpcode op) {
		DISABLE;
	}


	// vs2i / vus2i (Int_Vx2i): each 32-bit source element becomes two, from its low and high halfwords. The bits go
	// through memory (LFS/STFS keep them, as mtv does). vuc2i/vc2i still go to the interpreter.
	void Jit::Comp_Vx2i(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (js.HasUnknownPrefix() || disablePrefixes)
			DISABLE;
		const int type = (op >> 16) & 3;
		if (type < 2)
			DISABLE;

		VectorSize sz = GetVecSize(op);
		if (sz == V_Quad || sz == V_Triple)
			sz = V_Pair;
		VectorSize oz = sz == V_Pair ? V_Quad : V_Pair;
		const int n = GetNumVectorElements(sz);

		u8 sregs[4], dregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixD(dregs, oz, _VD);

		// read all the sources first (the destination may overlap them)
		ADDI(R4, CTXREG, offsetof(MIPSState, jitScratch) + 32);
		for (int i = 0; i < n; i++) {
			fpr.MapRegV(sregs[i], 0);
			SFS(fpr.V(sregs[i]), R4, 4 * i);
		}
		for (int i = n - 1; i >= 0; i--) {
			LWZ(R3, R4, 4 * i);
			if (type == 3) {
				// vs2i: (v & 0xFFFF) << 16, v & 0xFFFF0000
				RLWINM(R6, R3, 16, 0, 15);
				RLWINM(R7, R3, 0, 0, 15);
			} else {
				// vus2i: (v & 0xFFFF) << 15, (v & 0xFFFF0000) >> 1
				RLWINM(R6, R3, 15, 1, 16);
				RLWINM(R7, R3, 31, 1, 16);
			}
			STW(R6, R4, 8 * i);
			STW(R7, R4, 8 * i + 4);
		}
		for (int i = 0; i < 2 * n; i++) {
			fpr.MapRegV(dregs[i], MAP_DIRTY | MAP_NOINIT);
			LFS(fpr.V(dregs[i]), R4, 4 * i);
		}

		ApplyPrefixD(dregs, oz);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// scratch: MIPSState::jitScratch ([0..1] work double, [2] int bits, [4..5] the magic double, see cvt.s.w)

	void Jit::Comp_Vf2i(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (js.HasUnknownPrefix() || disablePrefixes)
			DISABLE;
		// vf2iz only: (double)s * 2^imm truncated, saturating to 0x7fffffff / 0x80000000 like fctiwz, NaN ->
		// 0x7fffffff. The D prefix applies its mask but not saturation (the results are ints): no sat bits here.
		if (((op >> 21) & 0x1f) != 17 || (js.prefixD & 0xFF) != 0)
			DISABLE;

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);
		int imm = (op >> 16) & 0x1f;

		u8 sregs[4], dregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixD(dregs, sz, _VD);

		MIPSReg tempregs[4];
		for (int i = 0; i < n; ++i) {
			if (!IsOverlapSafe(dregs[i], i, n, sregs)) {
				tempregs[i] = fpr.GetTempV();
			} else {
				tempregs[i] = dregs[i];
			}
		}

		if (imm != 0)
			MOVI2F(FPR5, (float)(1UL << imm), false);
		ADDI(R4, CTXREG, offsetof(MIPSState, jitScratch));
		for (int i = 0; i < n; i++) {
			fpr.MapDirtyInV(tempregs[i], sregs[i]);
			PPCReg s = fpr.V(sregs[i]);
			if (imm != 0) {
				FMUL(FPR8, s, FPR5);  // double precision, exact
				FCTIWZ(FPR8, FPR8);
			} else {
				FCTIWZ(FPR8, s);
			}
			STFIWX(FPR8, R0, R4);
			FCMPU(0, s, s);  // only NaN compares unequal to itself
			PpcGen::FixupBranch notNan = B_Cond(_BEQ);
			MOVI2R(R3, 0x7FFFFFFF);
			STW(R3, R4, 0);
			SetJumpTarget(notNan);
			LFS(fpr.V(tempregs[i]), R4, 0);  // the integer bits
		}

		for (int i = 0; i < n; ++i) {
			if (dregs[i] != tempregs[i]) {
				fpr.MapDirtyInV(dregs[i], tempregs[i]);
				FMR(fpr.V(dregs[i]), fpr.V(tempregs[i]));
			}
		}
		ApplyPrefixD(dregs, sz);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_Vi2f(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		if (js.HasUnknownPrefix() || disablePrefixes)
			DISABLE;

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);

		int imm = (op >> 16) & 0x1f;
		const float mult = 1.0f / (float)(1UL << imm);

		u8 sregs[4], dregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixD(dregs, sz, _VD);

		MIPSReg tempregs[4];
		for (int i = 0; i < n; ++i) {
			if (!IsOverlapSafe(dregs[i], i, n, sregs)) {
				tempregs[i] = fpr.GetTempV();
			} else {
				tempregs[i] = dregs[i];
			}
		}

		if (mult != 1.0f)
			MOVI2F(FPR5, mult, false);

#if PPSSPP_ARCH(32BIT)
		// no fcfid on the 750: (double)(0x43300000 : int ^ 0x80000000) - 0x4330000080000000 is the int exactly; then
		// round to single and scale by the power of two, like Int_Vi2f's (float)s[i] * mult
		ADDI(R4, CTXREG, offsetof(MIPSState, jitScratch));
		LFD(FPR7, R4, 16);
		LIS(R3, 0x4330);
		STW(R3, R4, 0);
		for (int i = 0; i < n; i++) {
			// the integer bits: straight from the context struct when it is current (no store + reload stall)
			const bool inMem = sregs[i] < 128 && fpr.IsMemCurrentV(sregs[i]);
			if (inMem)
				LWZ(R3, CTXREG, fpr.GetMipsRegOffsetV(sregs[i]));
			fpr.MapDirtyInV(tempregs[i], sregs[i]);
			if (!inMem) {
				SFS(fpr.V(sregs[i]), R4, 8);
				LWZ(R3, R4, 8);
			}
			XORIS(R3, R3, 0x8000);
			STW(R3, R4, 4);
			LFD(FPR8, R4, 0);
			FSUB(fpr.V(tempregs[i]), FPR8, FPR7);
			FRSP(fpr.V(tempregs[i]), fpr.V(tempregs[i]));
			if (mult != 1.0f)
				FMULS(fpr.V(tempregs[i]), fpr.V(tempregs[i]), FPR5);
		}
#elif PPSSPP_ARCH(64BIT)
		u64 tmp = 0;
		MOVI2R(SREG, (u32)&tmp);
		for (int i = 0; i < n; i++) {
			// Crappy code !!
			fpr.MapDirtyInV(tempregs[i], sregs[i]);

			// float => mem
			SFS(fpr.V(sregs[i]), SREG, 0);

			// int <= mem
			LWZ(R6, SREG, 0);
			//RLDICL(R6, R6, 0, 23);
			EXTSW(R6, R6);

			// int => mem
			STD(R6, SREG, 0);

			// float <= mem
			LFD(fpr.V(tempregs[i]), SREG, 0);

			FCFID(fpr.V(tempregs[i]), fpr.V(tempregs[i]));
			FRSP(fpr.V(tempregs[i]), fpr.V(tempregs[i]));

			if (mult != 1.0f)
				FMULS(fpr.V(tempregs[i]), fpr.V(tempregs[i]), FPR5);
		}
#else
		// TODO:
		Crash();
#endif

		//Break();

		for (int i = 0; i < n; ++i) {
			if (dregs[i] != tempregs[i]) {
				fpr.MapDirtyInV(dregs[i], tempregs[i]);
				FMR(fpr.V(dregs[i]), fpr.V(tempregs[i]));
			}
		}

		ApplyPrefixD(dregs, sz);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// vh2f / vf2h: half floats are integer bit work, done by the C helpers at the top of this file on the
	// registers in MIPSState: the sources are flushed there and the destinations dropped from the cache. GTA ran them
	// ~17k/s through the generic fallback (flush everything, interpreter call, prefixes).
	void Jit::CompVfpuHalfHelper(MIPSOpcode op, bool toFloat) {
		if (js.HasUnknownPrefix() || disablePrefixes || !js.HasNoPrefix()) {
			Comp_Generic(op);
			return;
		}
		const VectorSize sz = GetVecSize(op);
		VectorSize outsz;
		if (toFloat)
			outsz = sz == V_Single ? V_Pair : V_Quad;
		else
			outsz = (sz == V_Single || sz == V_Pair) ? V_Single : V_Pair;
		u8 sregs[4], dregs[4];
		GetVectorRegs(sregs, sz, _VS);
		GetVectorRegs(dregs, outsz, _VD);
		for (int i = 0; i < GetNumVectorElements(sz); i++)
			fpr.FlushV(sregs[i]);
		for (int i = 0; i < GetNumVectorElements(outsz); i++)
			fpr.DiscardV(dregs[i]);  // after the flushes: a destination that is also a source is in memory by now
		MOVI2R(R3, _VS);
		MOVI2R(R4, _VD);
		MOVI2R(R5, (int)sz);
		QuickCallFunction(toFloat ? (void *)&JitVh2fNoPrefix : (void *)&JitVf2hNoPrefix);
	}

	void Jit::Comp_Vh2f(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		CompVfpuHalfHelper(op, true);
	}

	void Jit::Comp_Vcst(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		int conNum = (op >> 16) & 0x1f;
		int vd = _VD;

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);

		u8 dregs[4];
		GetVectorRegsPrefixD(dregs, sz, _VD);
		fpr.MapRegsAndSpillLockV(dregs, sz, MAP_NOINIT | MAP_DIRTY);

		MOVI2R(SREG, (u32)(void *)&cst_constants[conNum]);
		LFS(FPR6, SREG, 0);
		for (int i = 0; i < n; ++i)
			FMR(fpr.V(dregs[i]), FPR6);

		ApplyPrefixD(dregs, sz);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// vfad / vavg as the IR does it: the sum starting from +0 (so -0 inputs give +0), times 1/n for vavg.
	void Jit::Comp_Vhoriz(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		// Int_Vfad/Int_Vavg are dot products with T-prefix constants: no T prefix here
		if (js.HasUnknownPrefix() || js.HasTPrefix() || disablePrefixes)
			DISABLE;
		static const float vavg_table[4] = { 1.0f, 1.0f / 2.0f, 1.0f / 3.0f, 1.0f / 4.0f };

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);
		if (((op >> 16) & 31) == 7 && n == 1)
			DISABLE;  // vavg.s: the interpreter's constants are 0 there
		u8 sregs[4], dregs[1];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixD(dregs, V_Single, _VD);

		fpr.MapRegsAndSpillLockV(sregs, sz, 0);
		MOVI2F(FPR8, 0.0f);
		for (int i = 0; i < n; i++)
			FADDS(FPR8, FPR8, fpr.V(sregs[i]));
		if (((op >> 16) & 31) == 7) {  // vavg
			MOVI2F(FPR6, vavg_table[n - 1]);
			FMULS(FPR8, FPR8, FPR6);
		}
		fpr.MapRegV(dregs[0], MAP_NOINIT | MAP_DIRTY);
		FMR(fpr.V(dregs[0]), FPR8);
		ApplyPrefixD(dregs, V_Single);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_VRot(MIPSOpcode op) {
		DISABLE;
	}

	void Jit::Comp_VIdt(MIPSOpcode op) {
		CONDITIONAL_DISABLE

		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		int vd = _VD;
		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);
		MOVI2F(FPR6, 0.0f);
		MOVI2F(FPR7, 1.0f);
		u8 dregs[4];
		GetVectorRegsPrefixD(dregs, sz, _VD);
		fpr.MapRegsAndSpillLockV(dregs, sz, MAP_NOINIT | MAP_DIRTY);
		switch (sz)
		{
		case V_Pair:
			FMR(fpr.V(dregs[0]), (vd&1)==0 ? FPR7 : FPR6);
			FMR(fpr.V(dregs[1]), (vd&1)==1 ? FPR7 : FPR6);
			break;								   
		case V_Quad:							   
			FMR(fpr.V(dregs[0]), (vd&3)==0 ? FPR7 : FPR6);
			FMR(fpr.V(dregs[1]), (vd&3)==1 ? FPR7 : FPR6);
			FMR(fpr.V(dregs[2]), (vd&3)==2 ? FPR7 : FPR6);
			FMR(fpr.V(dregs[3]), (vd&3)==3 ? FPR7 : FPR6);
			break;
		default:
			_dbg_assert_msg_(0,"Trying to interpret instruction that can't be interpreted");
			break;
		}
		
		ApplyPrefixD(dregs, sz);

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// vcmp: per element, an FCMPU into cr0, the wanted cr0 bit moved to bit i of R8; then the any (bit 4) and
	// all (bit 5) aggregates, merged into vfpuCtrl[CC] under the affected mask (as Int_Vcmp). The NaN/Inf tests
	// (EN, EI, ES, NN, NI, NS) go to the interpreter. R8-R10 are scratch (MOVI2F clobbers R6/R7).
	void Jit::Comp_Vcmp(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (js.HasUnknownPrefix() || disablePrefixes)
			DISABLE;

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);
		VCondition cond = (VCondition)(op & 0xF);
		switch (cond) {
		case VC_EN: case VC_EI: case VC_ES: case VC_NN: case VC_NI: case VC_NS:
			DISABLE;
		default:
			break;
		}

		u8 sregs[4], tregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixT(tregs, sz, _VT);

		const bool vsZero = cond == VC_EZ || cond == VC_NZ;
		if (vsZero)
			MOVI2F(FPR6, 0.0f);

		const int mask = (1 << n) - 1;
		const int affected = mask | (1 << 4) | (1 << 5);
		MOVI2R(R8, cond == VC_TR ? mask : 0);
		if (cond != VC_FL && cond != VC_TR) {
			for (int i = 0; i < n; ++i) {
				int crbit = 2;  // cr0: 0 LT, 1 GT, 2 EQ, 3 unordered
				bool invert = false;
				if (vsZero) {
					fpr.MapRegV(sregs[i], 0);
					FCMPU(0, fpr.V(sregs[i]), FPR6);
					invert = cond == VC_NZ;  // NaN != 0 is true, like the interpreter
				} else {
					fpr.MapInInV(sregs[i], tregs[i]);
					FCMPU(0, fpr.V(sregs[i]), fpr.V(tregs[i]));
					switch (cond) {
					case VC_EQ: crbit = 2; break;
					case VC_LT: crbit = 0; break;
					case VC_GT: crbit = 1; break;
					case VC_LE: CROR(2, 0, 2); crbit = 2; break;
					case VC_GE: CROR(2, 1, 2); crbit = 2; break;
					case VC_NE: crbit = 2; invert = true; break;  // unordered: EQ clear, so NE true
					default: break;
					}
				}
				MFCR(R9);
				RLWINM(R9, R9, crbit + 1, 31, 31);
				if (invert)
					XORI(R9, R9, 1);
				RLWIMI(R8, R9, i, 31 - i, 31 - i);
			}
		}
		if (cond != VC_FL) {
			if (n == 1) {
				// any == all == bit 0
				RLWIMI(R8, R8, 4, 27, 27);
				RLWIMI(R8, R8, 5, 26, 26);
			} else if (cond == VC_TR) {
				ORI(R8, R8, 0x30);
			} else {
				ANDI(R9, R8, mask);
				PpcGen::FixupBranch none = B_Cond(_BEQ);
				ORI(R8, R8, 1 << 4);
				SetJumpTarget(none);
				CMPLI(R9, mask);
				PpcGen::FixupBranch notAll = B_Cond(_BNE);
				ORI(R8, R8, 1 << 5);
				SetJumpTarget(notAll);
			}
		}
		LWZ(R9, CTXREG, offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_CC]));
		MOVI2R(R10, ~affected);
		AND(R9, R9, R10);
		OR(R9, R9, R8);
		STW(R9, CTXREG, offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_CC]));

		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// vcmov: copy s to d where the CC bit (imm3 < 6: one bit for all, 6: bit i per element) equals !tf.
	void Jit::Comp_Vcmov(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		// D is read as T (the T prefix applies to it): only without a T prefix here
		if (js.HasUnknownPrefix() || js.HasTPrefix() || disablePrefixes)
			DISABLE;

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);
		u8 sregs[4], dregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixD(dregs, sz, _VD);
		int tf = (op >> 19) & 1;
		int imm3 = (op >> 16) & 7;
		if (imm3 == 7)
			DISABLE;
		for (int i = 0; i < n; ++i) {
			if (!IsOverlapSafeAllowS(dregs[i], i, n, sregs))
				DISABLE;
		}

		fpr.MapRegsAndSpillLockV(dregs, sz, MAP_DIRTY);
		fpr.MapRegsAndSpillLockV(sregs, sz, 0);
		LWZ(R9, CTXREG, offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_CC]));
		if (imm3 < 6) {
			ANDI(R10, R9, 1 << imm3);
			// copy when the bit is set (tf 0) / clear (tf 1)
			PpcGen::FixupBranch skip = B_Cond(tf ? _BNE : _BEQ);
			for (int i = 0; i < n; i++)
				FMR(fpr.V(dregs[i]), fpr.V(sregs[i]));
			SetJumpTarget(skip);
		} else {
			for (int i = 0; i < n; i++) {
				ANDI(R10, R9, 1 << i);
				PpcGen::FixupBranch skip = B_Cond(tf ? _BNE : _BEQ);
				FMR(fpr.V(dregs[i]), fpr.V(sregs[i]));
				SetJumpTarget(skip);
			}
		}

		ApplyPrefixD(dregs, sz);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_Viim(MIPSOpcode op) {
		DISABLE;

		u8 dreg;
		GetVectorRegs(&dreg, V_Single, _VT);

		s32 imm = (s32)(s16)(u16)(op & 0xFFFF);
		fpr.MapRegV(dreg, MAP_DIRTY | MAP_NOINIT);
		MOVI2F(fpr.V(dreg), (float)imm);

		ApplyPrefixD(&dreg, V_Single);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	void Jit::Comp_Vfim(MIPSOpcode op) {
		CONDITIONAL_DISABLE;

		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		u8 dreg;
		GetVectorRegs(&dreg, V_Single, _VT);

		FP16 half;
		half.u = op & 0xFFFF;
		FP32 fval = half_to_float_fast5(half);
		fpr.MapRegV(dreg, MAP_DIRTY | MAP_NOINIT);
		MOVI2F(fpr.V(dreg), fval.f);

		ApplyPrefixD(&dreg, V_Single);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}

	// vcrsp.t / vqmul.q with Int_CrossQuat's formulas (USE_VFPU_DOT off), evaluated left to right with a rounding
	// after every product and sum (no fused multiply-add), into FPR9-12 first since d may overlap s/t. Only without
	// S/T prefixes: the interpreter rewrites the T prefix for the last element.
	void Jit::Comp_VCrossQuat(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (js.HasUnknownPrefix() || js.HasSPrefix() || js.HasTPrefix() || disablePrefixes)
			DISABLE;

		VectorSize sz = GetVecSize(op);
		if (sz != V_Triple && sz != V_Quad)
			DISABLE;
		int n = GetNumVectorElements(sz);

		u8 sregs[4], tregs[4], dregs[4];
		GetVectorRegs(sregs, sz, _VS);
		GetVectorRegs(tregs, sz, _VT);
		GetVectorRegsPrefixD(dregs, sz, _VD);

		fpr.MapRegsAndSpillLockV(sregs, sz, 0);
		fpr.MapRegsAndSpillLockV(tregs, sz, 0);

		// out = sign0*s[a0]*t[b0] + sign1*s[a1]*t[b1] + ..., terms in order
		struct Term { int s, t; bool neg; };
		auto sum = [&](PPCReg out, const Term *terms, int count) {
			for (int k = 0; k < count; k++) {
				PPCReg prod = k == 0 ? out : FPR0;
				FMULS(prod, fpr.V(sregs[terms[k].s]), fpr.V(tregs[terms[k].t]));
				if (k == 0) {
					if (terms[k].neg)
						FNEG(out, out);
				} else if (terms[k].neg) {
					FSUBS(out, out, FPR0);
				} else {
					FADDS(out, out, FPR0);
				}
			}
		};
		static const PPCReg outs[4] = { FPR9, FPR10, FPR11, FPR12 };
		if (sz == V_Triple) {
			static const Term x[] = { { 1, 2, false }, { 2, 1, true } };  // s1*t2 - s2*t1
			static const Term y[] = { { 2, 0, false }, { 0, 2, true } };  // s2*t0 - s0*t2
			static const Term z[] = { { 0, 1, false }, { 1, 0, true } };  // s0*t1 - s1*t0 (rewritten T prefix)
			sum(outs[0], x, 2);
			sum(outs[1], y, 2);
			sum(outs[2], z, 2);
		} else {
			static const Term x[] = { { 0, 3, false }, { 1, 2, false }, { 2, 1, true }, { 3, 0, false } };
			static const Term y[] = { { 0, 2, true }, { 1, 3, false }, { 2, 0, false }, { 3, 1, false } };
			static const Term z[] = { { 0, 1, false }, { 1, 0, true }, { 2, 3, false }, { 3, 2, false } };
			// d[3] with the rewritten T prefix (-t0, -t1, -t2, t3)
			static const Term w[] = { { 0, 0, true }, { 1, 1, true }, { 2, 2, true }, { 3, 3, false } };
			sum(outs[0], x, 4);
			sum(outs[1], y, 4);
			sum(outs[2], z, 4);
			sum(outs[3], w, 4);
		}

		for (int i = 0; i < n; i++) {
			fpr.MapRegV(dregs[i], MAP_DIRTY | MAP_NOINIT);
			FMR(fpr.V(dregs[i]), outs[i]);
		}
		ApplyPrefixD(dregs, sz);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}
	void Jit::Comp_Vsgn(MIPSOpcode op) {
		DISABLE;
	}
	void Jit::Comp_Vocp(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (js.HasUnknownPrefix() || disablePrefixes) {
			DISABLE;
		}

		VectorSize sz = GetVecSize(op);
		int n = GetNumVectorElements(sz);

		// d = 1 - s, as the ARM64 JIT does it: the S prefix forces negate, the T prefix forces the constant 1
		// (negate still applies; abs picks another constant). Prefixes are eaten afterwards, so overwrite them.
		js.prefixS |= 0x000F0000;
		js.prefixT = (js.prefixT & ~0x000000FF) | 0x00000055 | 0x0000F000;

		u8 sregs[4], tregs[4], dregs[4];
		GetVectorRegsPrefixS(sregs, sz, _VS);
		GetVectorRegsPrefixT(tregs, sz, _VS);
		GetVectorRegsPrefixD(dregs, sz, _VD);

		MIPSReg tempregs[4];
		for (int i = 0; i < n; ++i) {
			if (!IsOverlapSafe(dregs[i], i, n, sregs)) {
				tempregs[i] = fpr.GetTempV();
			} else {
				tempregs[i] = dregs[i];
			}
		}

		for (int i = 0; i < n; ++i) {
			fpr.MapDirtyInInV(tempregs[i], sregs[i], tregs[i]);
			FADDS(fpr.V(tempregs[i]), fpr.V(tregs[i]), fpr.V(sregs[i]));
		}
		for (int i = 0; i < n; ++i) {
			if (dregs[i] != tempregs[i]) {
				fpr.MapDirtyInV(dregs[i], tempregs[i]);
				FMR(fpr.V(dregs[i]), fpr.V(tempregs[i]));
			}
		}

		ApplyPrefixD(dregs, sz);
		fpr.ReleaseSpillLocksAndDiscardTemps();
	}
	void Jit::Comp_ColorConv(MIPSOpcode op) {
		DISABLE;
	}
	void Jit::Comp_Vbfy(MIPSOpcode op) {
		DISABLE;
	}
}

#endif
