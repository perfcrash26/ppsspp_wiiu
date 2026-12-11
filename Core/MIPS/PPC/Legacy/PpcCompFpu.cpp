#include "ppsspp_config.h"
#if PPSSPP_ARCH(POWERPC)

#include <cmath>
#include "Common/Math/math_util.h"
#include "Common/Serialize/Serializer.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSCodeUtils.h"
#include "Core/MIPS/MIPSInt.h"
#include "Core/MIPS/MIPSTables.h"

#include "PpcRegCache.h"
#include "ppcEmitter.h"
#include "PpcJit.h"
#include "PpcFastSqrt.h"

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

// All functions should have CONDITIONAL_DISABLE, so we can narrow things down to a file quickly.
// Currently known non working ones should have DISABLE.

//#define CONDITIONAL_DISABLE { Comp_Generic(op); return; }
#define CONDITIONAL_DISABLE {}
#define DISABLE { Comp_Generic(op); return; }

using namespace PpcGen;
using namespace PpcJitConstants;

namespace MIPSComp
{
	
void Jit::Comp_FPU3op(MIPSOpcode op) {
	CONDITIONAL_DISABLE;

	int ft = _FT;
	int fs = _FS;
	int fd = _FD;
	
	fpr.MapDirtyInIn(fd, fs, ft);
	switch (op & 0x3f) 
	{
	case 0: FADDS(fpr.R(fd), fpr.R(fs), fpr.R(ft)); break; //F(fd) = F(fs) + F(ft); //add
	case 1: FSUBS(fpr.R(fd), fpr.R(fs), fpr.R(ft)); break; //F(fd) = F(fs) - F(ft); //sub
	case 2: { //F(fd) = F(fs) * F(ft); //mul
		FMULS(fpr.R(fd), fpr.R(fs), fpr.R(ft));
		break;
	}
	case 3: FDIVS(fpr.R(fd), fpr.R(fs), fpr.R(ft)); break; //F(fd) = F(fs) / F(ft); //div
	default:
		DISABLE;
		return;
	}
}

void Jit::Comp_FPULS(MIPSOpcode op) {
	CONDITIONAL_DISABLE;

	s32 offset = (s16)(op & 0xFFFF);
	int ft = _FT;
	int rs = _RS;
	// u32 addr = R(rs) + offset;
	// logBlocks = 1;
	bool doCheck = false;

	if (!g_Config.bFastMemory) {
		DISABLE;
	}

	switch(op >> 26)
	{
	case 49: //FI(ft) = Memory::Read_U32(addr); break; //lwc1
		if (FuseFloatLoads(49, rs, offset))
			break;
		fpr.SpillLock(ft);
		fpr.MapReg(ft, MAP_NOINIT | MAP_DIRTY);
		{
			PPCReg ra = BASEREG, rb = SREG;
			if (gpr.IsImm(rs)) {
				u32 addr = (offset + gpr.GetImm(rs)) & Memory::MEMVIEW32_MASK;
				MOVI2R(SREG, addr);
			} else {
				gpr.MapReg(rs);
				MemEA(rs, offset, ra, rb);
			}
			LoadFloatSwap(fpr.R(ft), ra, rb);
		}

		fpr.ReleaseSpillLocksAndDiscardTemps();
		break;

	case 57: //Memory::Write_U32(FI(ft), addr); break; //swc1
		fpr.MapReg(ft);
		{
			PPCReg ra = BASEREG, rb = SREG;
			if (gpr.IsImm(rs)) {
				u32 addr = (offset + gpr.GetImm(rs)) & Memory::MEMVIEW32_MASK;
				MOVI2R(SREG, addr);
			} else {
				gpr.MapReg(rs);
				MemEA(rs, offset, ra, rb);
			}
			SaveFloatSwap(fpr.R(ft), ra, rb);
		}
		break;

	default:
		Comp_Generic(op);
		return;
	}
}

void  Jit::FPUComp(int fs, int ft, PpcGen::FixupBranchType cond, bool unorderer, int bf) {
	PpcGen::FixupBranch ptr;

	// Default result
	MOVI2R(SREG, 1);

	// Compare	
	FCMPU(0, fpr.R(fs), fpr.R(ft));

	if (unorderer) {
		// 3 = UN
		CROR(bf, bf, 3);
	}

	// If result is good jump
	ptr = B_Cond(cond);
	
	MOVI2R(SREG, 0);
	
	SetJumpTarget(ptr);
}

/** https://github.com/gligli/mupen64-360/blob/42bf04f370f00f16be17f3ba9f74b420a7d86422/source/r4300/ppc/MIPS-to-PPC.c#L2916 **/
/**
Condition-Register Field and Floating-Point Condition Code Interpretation
Bit	Name	Description
0	FL	(FRA) < (FRB)
1	FG	(FRA) > (FRB)
2	FE	(FRA) = (FRB)
3	FU	(FRA) ? (FRB) (unordered)
**/
void Jit::Comp_FPUComp(MIPSOpcode op) {
	CONDITIONAL_DISABLE;

	int opc = op & 0xF;
	if (opc >= 8) opc -= 8; // alias
	if (opc == 0) {  // f, sf (signalling false)
		MOVI2R(SREG, 0);
		STW(SREG, CTXREG, offsetof(MIPSState, fpcond));
		return;
	}

	int fs = _FS;
	int ft = _FT;
	fpr.MapInIn(fs, ft);

	switch(opc)
	{
	// FAIL
	case 1:		 // un,  ngle (unordered)		
		DISABLE;	
		break;
	// OK
	case 2:		 //eq,  seq (equal, ordered)
		FPUComp(fs, ft, _BEQ);
		break;
	// FAIL
	case 3:      // ueq, ngl (equal, unordered)
		FPUComp(fs, ft, _BEQ, true, 2);
		break;
	// OK
	case 4:      // olt, lt (less than, ordered)
		FPUComp(fs, ft, _BLT);
		break;
	// FAIL
	case 5:      // ult, nge (less than, unordered)
		FPUComp(fs, ft, _BLT, true, 0);
		break;
	// OK
	case 6:      // ole, le (less equal, ordered)
		FPUComp(fs, ft, _BLE, true, 1);
		break;
	// FAIL
	case 7:      // ule, ngt (less equal, unordered)
		FPUComp(fs, ft, _BLE);
		break;
	default:
		Comp_Generic(op);
		return;
	}
	STW(SREG, CTXREG, offsetof(MIPSState, fpcond));
}


static float JitSqrtf(float x) { return PpcSqrtf(x); }
// round/ceil/floor.w.s exactly as the interpreter does them (NaN/inf first; casts saturate on PPC like there)
static s32 JitFtoiSpecial(float x) { return my_isinf(x) && x < 0.0f ? (s32)-2147483648LL : 2147483647; }
static s32 JitRoundW(float x) { return my_isnanorinf(x) ? JitFtoiSpecial(x) : (int)floorf(x + 0.5f); }
static s32 JitCeilW(float x) { return my_isnanorinf(x) ? JitFtoiSpecial(x) : (int)ceilf(x); }
static s32 JitFloorW(float x) { return my_isnanorinf(x) ? JitFtoiSpecial(x) : (int)floorf(x); }

// scratch for FPU conversions: [0..1] work double, [2] int bits, [4..5] cvt.s.w magic double
// (MIPSState::jitScratch, addressed from CTXREG)
static_assert(offsetof(MIPSState, jitScratch) + sizeof(MIPSState::jitScratch) < 32768, "jitScratch must be in reach of CTXREG");

void Jit::Comp_FPU2op(MIPSOpcode op) {
	CONDITIONAL_DISABLE;

	int fs = _FS;
	int fd = _FD;

	switch (op & 0x3f) 
	{
	case 4: //	F(fd) = sqrtf(F(fs)); //sqrt.s
		// no fsqrts on the Espresso / 750: call sqrtf like the interpreter. Only callee-saved FPRs are allocated, so
		// nothing mapped is clobbered; argument and result in FPR1.
		fpr.MapDirtyIn(fd, fs);
		FMR(FPR1, fpr.R(fs));
		QuickCallFunction((void *)&JitSqrtf);
		FMR(fpr.R(fd), FPR1);
		break;
	case 13: //	FsI(fd) = trunc(F(fs)), NaN -> INT_MAX, overflow saturates; //trunc.w.s
		{
			// fctiwz truncates and saturates like the interpreter, except NaN (0x80000000 here)
			fpr.MapDirtyIn(fd, fs);
			ADDI(R4, CTXREG, offsetof(MIPSState, jitScratch));
			FCTIWZ(FPR8, fpr.R(fs));
			STFIWX(FPR8, R0, R4);
			FCMPU(0, fpr.R(fs), fpr.R(fs));  // only NaN compares unequal to itself
			PpcGen::FixupBranch notNan = B_Cond(_BEQ);
			MOVI2R(R3, 0x7FFFFFFF);
			STW(R3, R4, 0);
			SetJumpTarget(notNan);
			LFS(fpr.R(fd), R4, 0);  // the integer bits, kept in the FPR like mtc1 does
		}
		break;
	case 12: // round.w.s
	case 14: // ceil.w.s
	case 15: // floor.w.s
		{
			fpr.MapDirtyIn(fd, fs);
			FMR(FPR1, fpr.R(fs));
			const int f = op & 0x3f;
			QuickCallFunction(f == 12 ? (void *)&JitRoundW : f == 14 ? (void *)&JitCeilW : (void *)&JitFloorW);
			ADDI(R4, CTXREG, offsetof(MIPSState, jitScratch));
			STW(R3, R4, 8);
			LFS(fpr.R(fd), R4, 8);  // the integer bits, kept in the FPR like mtc1 does
		}
		break;
	case 32: //	F(fd) = (float)FsI(fs); //cvt.s.w
		{
			// no fcfid on the 750: (double)(0x4330000080000000 with the sign-flipped int as low word) - 2^52 - 2^31
			fpr.MapDirtyIn(fd, fs);
			ADDI(R4, CTXREG, offsetof(MIPSState, jitScratch));
			SFS(fpr.R(fs), R4, 8);  // the integer bits of fs
			LWZ(R3, R4, 8);
			XORIS(R3, R3, 0x8000);
			STW(R3, R4, 4);
			LIS(R3, 0x4330);
			STW(R3, R4, 0);
			LFD(FPR8, R4, 0);
			LFD(FPR7, R4, 16);  // magic 0x4330000080000000
			FSUB(fpr.R(fd), FPR8, FPR7);
			FRSP(fpr.R(fd), fpr.R(fd));
		}
		break;
	case 5:	//F(fd)    = fabsf(F(fs));            break; //abs
		fpr.MapDirtyIn(fd, fs);
		FABS(fpr.R(fd), fpr.R(fs));
		break;
	case 6:	//F(fd)	   = F(fs);                   break; //mov
		fpr.MapDirtyIn(fd, fs);
		FMR(fpr.R(fd), fpr.R(fs));
		break;
	case 7:	//F(fd)	   = -F(fs);                  break; //neg
		fpr.MapDirtyIn(fd, fs);
		FNEG(fpr.R(fd), fpr.R(fs));
		break;

		/*
	case 13: //	FsI(fd) = F(fs)>=0 ? (int)floorf(F(fs)) : (int)ceilf(F(fs));	break;	//trunc.w.s
	case 12: //	FsI(fd) = (int)floorf(F(fs)+0.5f);								break;	//round.w.s
	case 14: //	FsI(fd) = (int)ceilf (F(fs));									break;	//ceil.w.s
	case 15: //	FsI(fd) = (int)floorf(F(fs));									break;	//floor.w.s
	case 32: //	F(fd) = (float)FsI(fs);											break;	//cvt.s.w

	case 36:
		//switch (currentMIPS->fcr31 & 3)
		//{
		//case 0: FsI(fd) = (int)round_ieee_754(F(fs)); break;  // RINT_0
		//case 1: FsI(fd) = (int)F(fs); break;  // CAST_1
		//case 2: FsI(fd) = (int)ceilf(F(fs)); break;  // CEIL_2
		//case 3: FsI(fd) = (int)floorf(F(fs)); break;  // FLOOR_3
		//}
		//break; //cvt.w.s
		*/
	default:
	Comp_Generic(op);
		break;
	}
}

/**
Seem to work
**/
void Jit::Comp_mxc1(MIPSOpcode op) {
	CONDITIONAL_DISABLE;

	int fs = _FS;
	MIPSGPReg rt = _RT;

	switch ((op >> 21) & 0x1f)
	{
	case 0: // R(rt) = FI(fs); break; //mfc1
		// Let's just go through RAM for now.
		fpr.FlushR(fs);
		gpr.MapReg(rt, MAP_DIRTY | MAP_NOINIT);
		LWZ(gpr.R(rt), CTXREG, fpr.GetMipsRegOffset(fs));
		return;

	case 2: //cfc1
		if (fs == 31)
		{	
			/* Todo Lazy code ! */
			gpr.MapReg(rt, MAP_DIRTY | MAP_NOINIT);
			PPCReg _rt = gpr.R(rt);

			// SREG = fpcond & 1;
			LWZ(SREG, CTXREG, offsetof(MIPSState, fpcond));
			ANDI(SREG, SREG, 1); // Just in case
			// SREG << 23
			SLWI(SREG, SREG, 23);
			
			// RT = fcr31 & ~(1<<23)
			LWZ(_rt, CTXREG, offsetof(MIPSState, fcr31));
			RLWINM(_rt, _rt, 0, 9, 7);

			// RT = RT | SREG
			OR(_rt, _rt, SREG);
		} else if (fs == 0) {
			gpr.SetImm(rt, MIPSState::FCR0_VALUE);
		} else {
			// Unsupported regs are always 0.
			gpr.SetImm(rt, 0);
		}
		return;

	case 4: //FI(fs) = R(rt);	break; //mtc1
		// Let's just go through RAM for now.
		gpr.FlushR(rt);
		fpr.MapReg(fs, MAP_DIRTY | MAP_NOINIT);
		LFS(fpr.R(fs), CTXREG, gpr.GetMipsRegOffset(rt));
		return;

	case 6: //ctc1
		if (fs == 31)
		{
			gpr.MapReg(rt, 0);

			// Update MIPS state
			// fcr31 = rt & 0x0181FFFF (the writable bits, as in the interpreter)
			MOVI2R(SREG, 0x0181FFFF);
			AND(SREG, gpr.R(rt), SREG);
			STW(SREG, CTXREG, offsetof(MIPSState, fcr31));

			// fpcond = (rt >> 23) & 1;
			SRWI(SREG, gpr.R(rt), 23);
			ANDI(SREG, SREG, 1);
			STW(SREG, CTXREG, offsetof(MIPSState, fpcond));
		}
		return;
	}
}

}
#endif
