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

#include "Common/MemoryUtil.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/PPC/IrPpcJit.h"

namespace MIPSComp {

using namespace PpcGen;
using namespace PpcIRJitConstants;

// cr0 conditions for PpcIRJitBackend::BranchCond (BO, BI fields).
static constexpr u32 BC_LT = 0x01800000;

// The dispatcher's compile path. A PC the IR interpreter would reject stops here too (the read before it stays in
// the masked PSP window). Returns 0 when a block was compiled.
static u32 PpcIRJitAt() {
	u32 pc = currentMIPS->pc;
	if (!Memory::IsValid4AlignedAddress(pc)) {
		Core_ExecException(pc, pc, ExecExceptionType::JUMP);
		return 1;
	}
	JitAt();
	return 0;
}

// The loop is IRJit::RunLoopUntil's: Advance, stop unless coreState is running, then run blocks while the downcount
// is not negative.
void PpcIRJitBackend::GenerateFixedCode(MIPSState *mipsState) {
	BeginWrite(GetMemoryProtectPageSize() * 2);
	AlignCode16();

	hooks_.enterDispatcher = (IRNativeFuncNoArg)GetCodePointer();
	MFLR(R0);
	STW(R0, R1, 4);
	STWU(R1, R1, -FRAME_SIZE);
	for (int i = 14; i < 32; ++i)
		STW((PPCReg)i, R1, FRAME_GPR_SAVE + 4 * (i - 14));
	for (int i = 14; i < 32; ++i)
		SFD((PPCReg)i, R1, FRAME_FPR_SAVE + 8 * (i - 14));

	MOVI2R(REG_CTX, (u32)(uintptr_t)mipsState);
	MOVI2R(REG_MEMBASE, (u32)(uintptr_t)Memory::base);
	MOVI2R(REG_CODEBASE, (u32)(uintptr_t)GetBasePtr());
	LWZ(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	LoadStaticRegisters();  // pinned GPRs live in registers while in the JIT ("irpin")
	FixupBranch toOuterLoop = B();

	outerLoopPCInR3_ = GetCodePointer();
	STW(R3, REG_CTX, offsetof(MIPSState, pc));
	SetJumpTarget(toOuterLoop);

	// Advance reads and changes the downcount: MIPSState's copy is current only around the call.
	outerLoop_ = GetCodePointer();
	STW(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	// Events (interrupts, HLE callbacks) read and write MIPSState::r.
	SaveStaticRegisters();
	QuickCallFunction((void *)&CoreTiming::Advance);
	LoadStaticRegisters();
	LWZ(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	MOVI2R(R3, (u32)(uintptr_t)&coreState);
	LWZ(R3, R3, 0);
	CMPI(R3, 0);
	FixupBranch badCoreState = BNE();
	FixupBranch toDispatcher = B();

	// Exits with the PC in r3 (ExitToReg, unlinked const exits): store it for the compile path and the outer loop,
	// but dispatch from r3 instead of reloading the word just stored (a load-hit-store on Espresso).
	dispatcherPCInR3_ = GetCodePointer();
	STW(R3, REG_CTX, offsetof(MIPSState, pc));
	CMPI(REG_DOWNCOUNT, 0);
	BranchCond(BC_LT, outerLoop_);
	FixupBranch toDispatchR3 = B();

	SetJumpTarget(toDispatcher);
	hooks_.dispatcher = GetCodePointer();
	CMPI(REG_DOWNCOUNT, 0);
	BranchCond(BC_LT, outerLoop_);

	dispatcherNoCheck_ = GetCodePointer();
	LWZ(R3, REG_CTX, offsetof(MIPSState, pc));
	SetJumpTarget(toDispatchR3);
	RLWINM(R3, R3, 0, __builtin_clz((u32)Memory::MEMVIEW32_MASK), 31);
	hooks_.dispatchFetch = GetCodePointer();
	// Guest memory is little-endian.
	LWBRX(R3, REG_MEMBASE, R3);
	SRWI(R4, R3, 24);
	CMPLI(R4, MIPS_EMUHACK_OPCODE >> 24);
	FixupBranch needsCompile = BNE();
	RLWINM(R3, R3, 0, 8, 31);
	ADD(R3, R3, REG_CODEBASE);
	MTCTR(R3);
	BCTR();

	SetJumpTarget(needsCompile);
	QuickCallFunction((void *)&PpcIRJitAt);
	CMPI(R3, 0);
	FixupBranch compiled = B_Cond(_BEQ);
	B(outerLoop_);
	SetJumpTarget(compiled);
	B(dispatcherNoCheck_);

	SetJumpTarget(badCoreState);
	quitLoop_ = GetCodePointer();
	STW(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	SaveStaticRegisters();  // before the callee-saved registers (the pinned ones among them) are restored
	for (int i = 14; i < 32; ++i)
		LWZ((PPCReg)i, R1, FRAME_GPR_SAVE + 4 * (i - 14));
	for (int i = 14; i < 32; ++i)
		LFD((PPCReg)i, R1, FRAME_FPR_SAVE + 8 * (i - 14));
	ADDI(R1, R1, FRAME_SIZE);
	LWZ(R0, R1, 4);
	MTLR(R0);
	BLR();

	hooks_.crashHandler = GetCodePointer();
	MOVI2R(R3, (u32)(uintptr_t)&coreState);
	LI(R4, CORE_RUNTIME_ERROR);
	STW(R4, R3, 0);
	B(quitLoop_);

	AlignCodePage();
	jitStartOffset_ = (int)GetOffset(GetCodePointer());
	FlushIcache();
	EndWrite();
}

} // namespace MIPSComp

#endif
