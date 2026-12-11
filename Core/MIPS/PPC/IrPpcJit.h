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

// PowerPC (Wii U, Espresso) backend for the IR JIT.

#pragma once

#include <string>
#include "Common/ppcEmitter.h"
#include "Core/MIPS/IR/IRJit.h"
#include "Core/MIPS/IR/IRNativeCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/PPC/IrPpcRegCache.h"

namespace PpcIRJitConstants {
// enterDispatcher's stack frame: back chain, LR save word for callees, scratch, saved r14-r31 and f14-f31.
const int FRAME_SIZE = 256;
const int FRAME_GPR_SAVE = 16;
const int FRAME_FPR_SAVE = 88;
}

namespace MIPSComp {

// An IR FPR's home in MIPSState (f[], then the VFPU registers), addressed from REG_CTX.
inline int FPRHome(IRReg fpr) { return (int)offsetof(MIPSState, f) + 4 * (int)fpr; }

class PpcIRJitBackend : public PpcGen::PPCXCodeBlock, public IRNativeBackend {
public:
	PpcIRJitBackend(JitOptions &jo, IRBlockCache &blocks);
	~PpcIRJitBackend();

	bool DescribeCodePtr(const u8 *ptr, std::string &name) const override;

	void GenerateFixedCode(MIPSState *mipsState) override;
	bool CompileBlock(IRBlockCache *irBlockCache, int block_num) override;
	void ClearAllBlocks() override;
	void InvalidateBlock(IRBlockCache *irBlockCache, int block_num) override;

#if WIIU_DIAG
	// irfuzz (IrPpcFuzz.cpp, diag builds): insts compiled into a function that runs them on the MIPSState and returns.
	const u8 *FuzzCompile(const std::vector<IRInst> &insts);
	void FuzzRelease();
#endif

protected:
	const CodeBlockCommon &CodeBlock() const override {
		return *this;
	}

private:
	void EmitCheckedEntry(int block_num, u32 startPC);
	// bc with a 16-bit displacement on a CR0 condition (BC_* in IrPpcJit.cpp).
	void BranchCond(u32 boBi, const u8 *target);
	// Forward bc: emit with BcForward, patch with SetBcTarget.
	u8 *BcForward(u32 boBi);
	void SetBcTarget(u8 *bc);

	void FlushAll();
	// Pinned GPRs to / from MIPSState::r around C calls that read or write it (IrPpcRegCache "irpin").
	void SaveStaticRegisters() { regs_.EmitSaveStaticRegisters(); }
	void LoadStaticRegisters() { regs_.EmitLoadStaticRegisters(); }
	// SCRATCH1 = (src1 + offset) & the guest mask: the index for an X-form access off REG_MEMBASE.
	void GuestAddress(IRReg base, s32 offset);
	// The same address in a register the caller only reads: REG_MASKEDBASE itself for offset 0 when cached, else
	// SCRATCH1 (GuestAddress).
	PpcGen::PPCReg GuestAddressReg(IRReg base, s32 offset);
	void AddImm(PpcGen::PPCReg dest, PpcGen::PPCReg src, u32 imm);
	// dest = (s32)a < (s32)b (or unsigned), branchless through CA.
	void SetLessThan(PpcGen::PPCReg dest, PpcGen::PPCReg a, PpcGen::PPCReg b, bool isSigned);
	int NextFScratchSlot();
	void FPRBitsToScratch2(IRReg fpr);
	void CopyFPRBits(IRReg dest, IRReg src);
	void CallFloatFunc(IRInst inst, const void *func);
	// fs[dest] = v converted to int, rounded by rn (0 nearest even, 1 toward 0, 2 up, 3 down: the MIPS / PPC RN
	// encoding), or by modeReg's low 2 bits when modeReg != INVALID_REG; a NaN in nanCheck gives 0x7fffffff.
	void FloatToIntHome(IRReg dest, PpcGen::PPCReg v, int rn, PpcGen::PPCReg nanCheck, PpcGen::PPCReg modeReg);

	// Missing from the shared emitter.
	void ORIS(PpcGen::PPCReg dest, PpcGen::PPCReg src, u16 imm);
	void ANDC(PpcGen::PPCReg dest, PpcGen::PPCReg src, PpcGen::PPCReg mask);

	void WriteConstExit(uint32_t pc);
	void OverwriteExit(int srcOffset, int len, int block_num) override;

	void CompIR_Arith(IRInst inst) override;
	void CompIR_Assign(IRInst inst) override;
	void CompIR_Basic(IRInst inst) override;
	void CompIR_Bits(IRInst inst) override;
	void CompIR_Breakpoint(IRInst inst) override;
	void CompIR_Compare(IRInst inst) override;
	void CompIR_CondAssign(IRInst inst) override;
	void CompIR_CondStore(IRInst inst) override;
	void CompIR_Div(IRInst inst) override;
	void CompIR_Exit(IRInst inst) override;
	void CompIR_ExitIf(IRInst inst) override;
	void CompIR_FArith(IRInst inst) override;
	void CompIR_FAssign(IRInst inst) override;
	void CompIR_FCompare(IRInst inst) override;
	void CompIR_FCondAssign(IRInst inst) override;
	void CompIR_FCvt(IRInst inst) override;
	void CompIR_FLoad(IRInst inst) override;
	void CompIR_FRound(IRInst inst) override;
	void CompIR_FSat(IRInst inst) override;
	void CompIR_FSpecial(IRInst inst) override;
	void CompIR_FStore(IRInst inst) override;
	void CompIR_Generic(IRInst inst) override;
	void CompIR_HiLo(IRInst inst) override;
	void CompIR_Interpret(IRInst inst) override;
	void CompIR_Load(IRInst inst) override;
	void CompIR_LoadShift(IRInst inst) override;
	void CompIR_Logic(IRInst inst) override;
	void CompIR_Mult(IRInst inst) override;
	void CompIR_RoundingMode(IRInst inst) override;
	void CompIR_Shift(IRInst inst) override;
	void CompIR_Store(IRInst inst) override;
	void CompIR_StoreShift(IRInst inst) override;
	void CompIR_System(IRInst inst) override;
	void CompIR_Transfer(IRInst inst) override;
	void CompIR_VecArith(IRInst inst) override;
	void CompIR_VecAssign(IRInst inst) override;
	void CompIR_VecClamp(IRInst inst) override;
	void CompIR_VecHoriz(IRInst inst) override;
	void CompIR_VecLoad(IRInst inst) override;
	void CompIR_VecPack(IRInst inst) override;
	void CompIR_VecStore(IRInst inst) override;
	void CompIR_ValidateAddress(IRInst inst) override;

	JitOptions &jo;
	PpcIRRegCache regs_;
	int fscratchSlot_ = 0;

	const u8 *outerLoop_ = nullptr;
	const u8 *outerLoopPCInR3_ = nullptr;
	const u8 *dispatcherPCInR3_ = nullptr;
	const u8 *dispatcherNoCheck_ = nullptr;
	const u8 *quitLoop_ = nullptr;

	int jitStartOffset_ = 0;
	int compilingBlockNum_ = -1;
	// The IR base register whose (value & mask) REG_MASKEDBASE holds, or -1 (GuestAddress). Valid only across
	// consecutive memory ops of a block; dropped before other ops, after a write to that register and after a call.
	int maskBase_ = -1;
	bool maskCacheOn_ = false;  // the arena has guard pages (read at block start)
	IRBlockCache *fuzzBlocks_ = nullptr;  // irfuzz (diag builds)
	static bool IsMaskCacheOp(IROp op);
	static bool WritesGPRDest(IROp op);
};

class PpcIRJit : public IRNativeJit {
public:
	PpcIRJit(MIPSState *mipsState)
		: IRNativeJit(mipsState), ppcBackend_(jo, blocks_) {
		Init(ppcBackend_);
	}

	void RunLoopUntil(u64 globalticks) override;
	PpcIRJitBackend &Backend() { return ppcBackend_; }

private:
	PpcIRJitBackend ppcBackend_;
};

} // namespace MIPSComp
