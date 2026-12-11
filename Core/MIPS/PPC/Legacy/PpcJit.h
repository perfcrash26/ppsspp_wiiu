// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

#include "Common/CommonTypes.h"

// The PowerPC recompiler (Wii U): MIPS blocks compiled to PowerPC in the codegen area (WiiU/MemoryUtilWiiU.cpp).
// Register layout: PpcRegCache.h. Whole op groups fall back to the interpreter through Comp_Generic, per
// instruction, wherever a native version is missing.
#include "Common/Serialize/Serializer.h"

#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Common/Serialize/SerializeFuncs.h"
#include "Core/MIPS/PPC/Legacy/PpcRegCache.h"
#include "Core/MIPS/PPC/Legacy/PpcRegCacheFPU.h"

#include "Core/MIPS/MIPS.h"

#include <ppcEmitter.h>

namespace MIPSComp
{

	struct PpcJitOptions
	{
		PpcJitOptions()
		{
			enableBlocklink = true;
			downcountInRegister = true;
		}

		bool enableBlocklink;
		bool downcountInRegister;
	};

	struct PpcJitState
	{
		int eaten = 0;  // ops compiled by an earlier op (EatInstruction): part of the block's MIPS range
		enum PrefixState
		{
			PREFIX_UNKNOWN     = 0x00,
			PREFIX_KNOWN       = 0x01,
			PREFIX_DIRTY       = 0x10,
			PREFIX_KNOWN_DIRTY = 0x11,
		};

		PpcJitState()
			: prefixSFlag(PREFIX_UNKNOWN),
			prefixTFlag(PREFIX_UNKNOWN),
			prefixDFlag(PREFIX_UNKNOWN) {}

		u32 compilerPC;
		u32 blockStart;
		bool cancel;
		bool inDelaySlot;
		int downcountAmount;
		bool compiling;	// TODO: get rid of this in favor of using analysis results to determine end of block
		JitBlock *curBlock;

		// VFPU prefix magic
		bool startDefaultPrefix;
		u32 prefixS;
		u32 prefixT;
		u32 prefixD;
		PrefixState prefixSFlag;
		PrefixState prefixTFlag;
		PrefixState prefixDFlag;
		void PrefixStart() {
			if (startDefaultPrefix) {
				EatPrefix();
			} else {
				PrefixUnknown();
			}
		}
		void PrefixUnknown() {
			prefixSFlag = PREFIX_UNKNOWN;
			prefixTFlag = PREFIX_UNKNOWN;
			prefixDFlag = PREFIX_UNKNOWN;
		}
		bool MayHavePrefix() const {
			if (HasUnknownPrefix()) {
				return true;
			} else if (prefixS != 0xE4 || prefixT != 0xE4 || prefixD != 0) {
				return true;
			} else if (VfpuWriteMask() != 0) {
				return true;
			}

			return false;
		}
		bool HasUnknownPrefix() const {
			if (!(prefixSFlag & PREFIX_KNOWN) || !(prefixTFlag & PREFIX_KNOWN) || !(prefixDFlag & PREFIX_KNOWN)) {
				return true;
			}
			return false;
		}
		bool HasNoPrefix() const {
			return (prefixDFlag & PREFIX_KNOWN) && (prefixSFlag & PREFIX_KNOWN) && (prefixTFlag & PREFIX_KNOWN) && (prefixS == 0xE4 && prefixT == 0xE4 && prefixD == 0);
		}
		bool HasSPrefix() const {
			return (prefixSFlag & PREFIX_KNOWN) == 0 || prefixS != 0xE4;
		}
		bool HasTPrefix() const {
			return (prefixTFlag & PREFIX_KNOWN) == 0 || prefixT != 0xE4;
		}

		void EatPrefix() {
			if ((prefixSFlag & PREFIX_KNOWN) == 0 || prefixS != 0xE4) {
				prefixSFlag = PREFIX_KNOWN_DIRTY;
				prefixS = 0xE4;
			}
			if ((prefixTFlag & PREFIX_KNOWN) == 0 || prefixT != 0xE4) {
				prefixTFlag = PREFIX_KNOWN_DIRTY;
				prefixT = 0xE4;
			}
			if ((prefixDFlag & PREFIX_KNOWN) == 0 || prefixD != 0x0 || VfpuWriteMask() != 0) {
				prefixDFlag = PREFIX_KNOWN_DIRTY;
				prefixD = 0x0;
			}
		}
		u8 VfpuWriteMask() const {
			_assert_(prefixDFlag & PREFIX_KNOWN);
			return (prefixD >> 8) & 0xF;
		}
		bool VfpuWriteMask(int i) const {
			_assert_(prefixDFlag & PREFIX_KNOWN);
			return (prefixD >> (8 + i)) & 1;
		}
	};

	class Jit: public PpcGen::PPCXCodeBlock, public JitInterface, public MIPSFrontendInterface {
	protected:	
		JitBlockCache blocks;
	public:
		Jit(MIPSState *mips);
		// The same "Jit" section as every other CPU core (v2: the start prefix flag and the rounding flag), so save
		// states move between cores and builds. A v1 section without a payload is what this JIT wrote before; it
		// still loads (MIPSComp::DoDummyJitState and IRFrontend::DoState read it the same way on the Wii U).
		void DoState(PointerWrap &p) {
			auto s = p.Section("Jit", 1, 2);
			if (s < 2)
				return;
			Do(p, js.startDefaultPrefix);
			bool hasSetRounding = true;  // this JIT applies the rounding mode itself
			Do(p, hasSetRounding);
		}
		static void DoDummyState(PointerWrap &p) { DoDummyJitState(p); }

		// Compiled ops should ignore delay slots
		// the compiler will take care of them by itself
		// OR NOT
		void Comp_Generic(MIPSOpcode op);

		void EatInstruction(MIPSOpcode op);
		void Comp_RunBlock(MIPSOpcode op);
		void Comp_ReplacementFunc(MIPSOpcode op);

		// TODO: Eat VFPU prefixes here.
		void EatPrefix() { js.EatPrefix(); }

		// Ops
		void Comp_ITypeMem(MIPSOpcode op);
		void Comp_Cache(MIPSOpcode op);
		void Comp_StoreSync(MIPSOpcode op);

		void Comp_RelBranch(MIPSOpcode op);
		void Comp_RelBranchRI(MIPSOpcode op);
		void Comp_FPUBranch(MIPSOpcode op);
		void Comp_FPULS(MIPSOpcode op);
		void Comp_FPUComp(MIPSOpcode op);
		void Comp_Jump(MIPSOpcode op);
		void Comp_JumpReg(MIPSOpcode op);
		void Comp_Syscall(MIPSOpcode op);
		void Comp_Break(MIPSOpcode op);

		void Comp_IType(MIPSOpcode op);
		void Comp_RType2(MIPSOpcode op);
		void Comp_RType3(MIPSOpcode op);
		void Comp_ShiftType(MIPSOpcode op);
		void Comp_Allegrex(MIPSOpcode op);
		void Comp_Allegrex2(MIPSOpcode op);
		void Comp_VBranch(MIPSOpcode op);
		void Comp_MulDivType(MIPSOpcode op);
		void Comp_Special3(MIPSOpcode op);

		void Comp_FPU3op(MIPSOpcode op);
		void Comp_FPU2op(MIPSOpcode op);
		void Comp_mxc1(MIPSOpcode op);

		void Comp_DoNothing(MIPSOpcode op);

		void Comp_SV(MIPSOpcode op);
		void Comp_SVQ(MIPSOpcode op);
		void Comp_VPFX(MIPSOpcode op);
		void Comp_VVectorInit(MIPSOpcode op);	
		void Comp_VMatrixInit(MIPSOpcode op);
		void Comp_VDot(MIPSOpcode op);
		void Comp_VecDo3(MIPSOpcode op);
		void Comp_VV2Op(MIPSOpcode op);
		void Comp_Mftv(MIPSOpcode op);
		void Comp_Vmfvc(MIPSOpcode op);
		void Comp_Vmtvc(MIPSOpcode op);
		void Comp_Vmmov(MIPSOpcode op);
		void Comp_VScl(MIPSOpcode op);
		void Comp_Vmmul(MIPSOpcode op);
		void Comp_Vmscl(MIPSOpcode op);
		void Comp_Vtfm(MIPSOpcode op);
		void Comp_VHdp(MIPSOpcode op);
		void Comp_VCrs(MIPSOpcode op);
		void Comp_VDet(MIPSOpcode op);
		void Comp_Vi2x(MIPSOpcode op);
		void Comp_Vx2i(MIPSOpcode op);
		void Comp_Vf2i(MIPSOpcode op);
		void Comp_Vi2f(MIPSOpcode op);
		void Comp_Vh2f(MIPSOpcode op);
		void CompVfpuHalfHelper(MIPSOpcode op, bool toFloat);  // vh2f, and vf2h from Comp_Generic
		void Comp_Vcst(MIPSOpcode op);
		void Comp_Vhoriz(MIPSOpcode op);	
		void Comp_VRot(MIPSOpcode op);
		void Comp_VIdt(MIPSOpcode op);
		void Comp_Vcmp(MIPSOpcode op);
		void Comp_Vcmov(MIPSOpcode op);
		void Comp_Viim(MIPSOpcode op);
		void Comp_Vfim(MIPSOpcode op);
		void Comp_VCrossQuat(MIPSOpcode op);
		void Comp_Vsgn(MIPSOpcode op);
		void Comp_Vocp(MIPSOpcode op);
		void Comp_ColorConv(MIPSOpcode op);
		void Comp_Vbfy(MIPSOpcode op);

		int Replace_fabsf();

		// Utility compilation functions
		void BranchFPFlag(MIPSOpcode op, PpcGen::FixupBranchType cc, bool likely);
		void BranchVFPUFlag(MIPSOpcode op, PpcGen::FixupBranchType cc, bool likely);
		void BranchRSZeroComp(MIPSOpcode op, PpcGen::FixupBranchType cc, bool andLink, bool likely);
		void BranchRSRTComp(MIPSOpcode op, PpcGen::FixupBranchType cc, bool likely);

		void SetRegToEffectiveAddress(PpcGen::PPCReg r, int rs, s16 offset);
		// Guest address of rs + offset as an X-form pair (ra, rb) for lwbrx & co. With a host base cached for
		// rs (R11/R12 = Memory::base + (rs & MEMVIEW32_MASK), kept while rs is unchanged in the block): (host, li'd
		// offset in SREG) or (0, host); otherwise (BASEREG, masked address in SREG) as before. rs mapped, not imm.
		void MemEA(int rs, s32 offset, PpcGen::PPCReg &ra, PpcGen::PPCReg &rb, u32 lookFrom = 0);
		PpcGen::PPCReg HostBase(int rs, u32 lookFrom);  // cached host base for rs, or INVALID_REG if not worth it
		void AddrCacheReset() { addrMips_[0] = addrMips_[1] = -1; }
		void AddrCacheAfterOp(MIPSOpcode op);  // drop entries whose MIPS register the op (or anything since) wrote
		void QuickCallFunction(void *func) { AddrCacheReset(); PPCXCodeBlock::QuickCallFunction(func); }
		
		// Utilities to reduce duplicated code
		void CompImmLogic(int rs, int rt, u32 uimm, void (PPCXEmitter::*arith)(PPCReg Rd, PPCReg Ra, unsigned short imm), u32 (*eval)(u32 a, u32 b));
		void CompType3(int rd, int rs, int rt, void (PPCXEmitter::*arithOp2)(PPCReg Rd, PPCReg Ra, PPCReg Rb), u32 (*eval)(u32 a, u32 b), bool isSub = false);
		void FPUComp(int fs, int ft, PpcGen::FixupBranchType cond, bool unorderer = false, int bf = 0);
		
		void ApplyPrefixST(u8 *vregs, u32 prefix, VectorSize sz);
		void ApplyPrefixD(const u8 *vregs, VectorSize sz);
		void GetVectorRegsPrefixS(u8 *regs, VectorSize sz, int vectorReg) {
			_assert_(js.prefixSFlag & PpcJitState::PREFIX_KNOWN);
			GetVectorRegs(regs, sz, vectorReg);
			ApplyPrefixST(regs, js.prefixS, sz);
		}
		void GetVectorRegsPrefixT(u8 *regs, VectorSize sz, int vectorReg) {
			_assert_(js.prefixTFlag & PpcJitState::PREFIX_KNOWN);
			GetVectorRegs(regs, sz, vectorReg);
			ApplyPrefixST(regs, js.prefixT, sz);
		}
		void GetVectorRegsPrefixD(u8 *regs, VectorSize sz, int vectorReg);
		
		// flush regs
		void FlushAll();
		void FlushPrefixV();

		void WriteDownCount(int offset = 0);
		void MovFromPC(PpcGen::PPCReg r);
		void MovToPC(PpcGen::PPCReg r);

		void SaveDowncount(PpcGen::PPCReg r);
		void RestoreDowncount(PpcGen::PPCReg r);

		void WriteExit(u32 destination, int exit_num);
		void WriteExitDestInR(PPCReg Reg);
		void WriteSyscallExit();

		void ClearCache();
		void InvalidateCache();
		void InvalidateCacheAt(u32 em_address, int length = 4);
		void UpdateFCR31() override {}

		const u8 *GetDispatcher() const override { return dispatcher; }

		void LinkBlock(u8 *exitPoint, const u8 *checkedEntry) override;
		const u8 *LinkTarget(const u8 *checkedEntry);
		// float <-> byte-reversed PSP memory through MIPSState::jitScratch[6] (CTXREG-relative; hides the emitter's
		// versions, which built the address of a static with lis/ori on every access)
		void LoadFloatSwap(PPCReg FRt, PPCReg Base, PPCReg offset);
		int FuseFloatLoads(int opc, int rs, s32 imm0);  // the run's length (>= 2) if batched, else 0
		void SaveFloatSwap(PPCReg FRt, PPCReg Base, PPCReg offset);
		void MOVI2F(PPCReg dest, float imm, bool negate = false);  // pool in MIPSState::jitConst
		void UnlinkBlock(u8 *checkedEntry, u32 originalAddress) override;

		void RunLoopUntil(u64 globalticks);
		void GenerateFixedCode();
		void Prologue();  // saves r14-r31, LR and f14-f31 (in a static buffer)
		void Epilogue();

		void DumpJit();

		void CompileDelaySlot(int flags);
		void Compile(u32 em_address);	// Compiles a block at current MIPS PC
		const u8 *DoJit(u32 em_address, JitBlock *b);

		bool DescribeCodePtr(const u8 *ptr, std::string &name);

		const u8 *GetCrashHandler() const override { return crashHandler; }
		bool CodeInRange(const u8 *ptr) const override { return IsInSpace(ptr); }
		const u8 *GetCodeBase() const override { return GetBasePtr(); }

		PpcJitOptions jo;
		PpcJitState js;

		PpcRegCache gpr;
		PpcRegCacheFPU fpr;

		MIPSState *mips_;

		JitBlockCache *GetBlockCache() { return &blocks; }
		JitBlockCacheDebugInterface *GetBlockCacheDebugInterface() override { return &blocks; }

		MIPSOpcode GetOriginalOp(MIPSOpcode op) override;

		std::vector<u32> SaveAndClearEmuHackOps() override { return blocks.SaveAndClearEmuHackOps(); }
		void RestoreSavedEmuHackOps(std::vector<u32> saved) override { blocks.RestoreSavedEmuHackOps(saved); }

	private:
		// Code pointers
		const u8 *enterCode;

		const u8 *outerLoop;
		const u8 *outerLoopPCInR0;
		const u8 *dispatcherCheckCoreState;
		const u8 *dispatcherPCInR0;
		const u8 *dispatcher;
		const u8 *dispatcherNoCheck;

		const u8 *breakpointBailout;
		const u8 *crashHandler;

		int addrMips_[2] = { -1, -1 };  // MIPS register whose host base R11 / R12 hold
		int addrAge_[2] = { 0, 0 };
		int addrClock_ = 0;

	};
	
}	// namespace MIPSComp

