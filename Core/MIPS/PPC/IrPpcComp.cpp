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

#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/PPC/IrPpcJit.h"

// Exits, basics and the ops still on the fallback (CompIR_Generic: IRInterpret, one op at a time, after FlushAll).

#define CONDITIONAL_DISABLE(flag) if (jo.Disabled(JitDisable::flag)) { CompIR_Generic(inst); return; }
#define INVALIDOP { _assert_msg_(false, "Invalid IR inst %d", (int)inst.op); CompIR_Generic(inst); return; }

namespace MIPSComp {

using namespace PpcGen;
using namespace PpcIRJitConstants;

void PpcIRJitBackend::CompIR_Basic(IRInst inst) {
	switch (inst.op) {
	case IROp::SetConst:
		regs_.SetGPRImm(inst.dest, inst.constant);
		break;

	case IROp::SetConstF:
		if (jo.Disabled(JitDisable::FPU)) {
			CompIR_Generic(inst);
			break;
		}
		regs_.DiscardFPR(inst.dest);
		MOVI2R(SCRATCH1, inst.constant);
		STW(SCRATCH1, REG_CTX, (int)offsetof(MIPSState, f) + 4 * inst.dest);
		break;

	case IROp::Downcount:
		if ((s32)inst.constant >= 0 && (s32)inst.constant <= 32768) {
			ADDI(REG_DOWNCOUNT, REG_DOWNCOUNT, (short)-(s32)inst.constant);
		} else {
			MOVI2R(R4, inst.constant);
			SUBF(REG_DOWNCOUNT, R4, REG_DOWNCOUNT);
		}
		break;

	case IROp::SetPC:
		STW(regs_.MapGPR(inst.src1), REG_CTX, offsetof(MIPSState, pc));
		break;

	case IROp::SetPCConst:
		MOVI2R(R3, inst.constant);
		STW(R3, REG_CTX, offsetof(MIPSState, pc));
		break;

	case IROp::Nop:
		break;

	default:
		CompIR_Generic(inst);
		break;
	}
}

void PpcIRJitBackend::CompIR_Assign(IRInst inst) {
	CONDITIONAL_DISABLE(ALU);

	switch (inst.op) {
	case IROp::Mov:
		if (inst.dest != inst.src1) {
			regs_.Map(inst);
			MR(regs_.R(inst.dest), regs_.R(inst.src1));
		}
		break;

	case IROp::Ext8to32:
		regs_.Map(inst);
		EXTSB(regs_.R(inst.dest), regs_.R(inst.src1));
		break;

	case IROp::Ext16to32:
		regs_.Map(inst);
		EXTSH(regs_.R(inst.dest), regs_.R(inst.src1));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Exit(IRInst inst) {
	PPCReg exitReg;
	switch (inst.op) {
	case IROp::ExitToConst:
		FlushAll();
		WriteConstExit(inst.constant);
		break;

	case IROp::ExitToReg:
		// FlushAll only stores: the mapped value survives it.
		exitReg = regs_.MapGPR(inst.src1);
		FlushAll();
		MR(R3, exitReg);
		B(dispatcherPCInR3_);
		break;

	case IROp::ExitToPC:
		FlushAll();
		// IRInterpret returns mips->pc, which is already there.
		B(hooks_.dispatcher);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_ExitIf(IRInst inst) {
	FixupBranch skip;
	switch (inst.op) {
	case IROp::ExitToConstIfEq:
	case IROp::ExitToConstIfNeq:
		if (regs_.IsGPRImm(inst.src2) && (s32)regs_.GetGPRImm(inst.src2) == (s16)regs_.GetGPRImm(inst.src2)) {
			PPCReg lhs = regs_.MapGPR(inst.src1);
			CMPI(lhs, (u16)regs_.GetGPRImm(inst.src2));
		} else {
			regs_.Map(inst);
			CMP(regs_.R(inst.src1), regs_.R(inst.src2));
		}
		// Stores only: cr0 survives.
		FlushAll();
		skip = B_Cond(inst.op == IROp::ExitToConstIfEq ? _BNE : _BEQ);
		WriteConstExit(inst.constant);
		SetJumpTarget(skip);
		break;

	case IROp::ExitToConstIfGtZ:
	case IROp::ExitToConstIfGeZ:
	case IROp::ExitToConstIfLtZ:
	case IROp::ExitToConstIfLeZ:
		regs_.Map(inst);
		CMPI(regs_.R(inst.src1), 0);
		FlushAll();
		switch (inst.op) {
		case IROp::ExitToConstIfGtZ: skip = B_Cond(_BLE); break;
		case IROp::ExitToConstIfGeZ: skip = B_Cond(_BLT); break;
		case IROp::ExitToConstIfLtZ: skip = B_Cond(_BGE); break;
		default: skip = B_Cond(_BGT); break;
		}
		WriteConstExit(inst.constant);
		SetJumpTarget(skip);
		break;

	case IROp::ExitToConstIfFpTrue:
	case IROp::ExitToConstIfFpFalse:
		// Not produced by the frontend; the fallback exits through its return value.
		CompIR_Generic(inst);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_RoundingMode(IRInst inst) {
	switch (inst.op) {
	case IROp::ApplyRoundingMode:
	case IROp::RestoreRoundingMode:
		// IRApplyRounding / IRRestoreRounding (IRInterpreter.cpp): FCR31's rounding mode and flush-to-zero into FPSCR
		// RN / NI, and back. Only in blocks after the game set an unusual mode (IRFrontend: js.hasSetRounding).
		CompIR_Generic(inst);
		break;
	case IROp::UpdateRoundingMode:
		// does nothing anywhere (IRInterpreter.cpp)
		break;

	default:
		CompIR_Generic(inst);
		break;
	}
}

// IRInterpret's Syscall: CallSyscall, then ForceCheck when the syscall left the core not running. CallSyscall takes
// a MIPSOpcode by value (by reference on PPC32): called through this.
static void SyscallWord(u32 encoding) {
	CallSyscall(MIPSOpcode(encoding));
	if (coreState != CORE_RUNNING_CPU)
		CoreTiming::ForceCheck();
}

static void ForceCheckIfStopped() {
	if (coreState != CORE_RUNNING_CPU)
		CoreTiming::ForceCheck();
}

void PpcIRJitBackend::CompIR_System(IRInst inst) {
	switch (inst.op) {
	case IROp::Syscall:
	{
		FlushAll();
		// Syscalls read and change the downcount: MIPSState's copy is current around the call.
		STW(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
		const MIPSOpcode op(inst.constant);
		// The quick form (as upstream's ARM64 backend) skips only CallSyscall's debug-stats timing and its
		// unlinked-function branch (GetQuickSyscallFunc returns null then).
		void *quick = GetQuickSyscallFunc(op);
		SaveStaticRegisters();  // HLE functions read their arguments from and write results to MIPSState::r
		if (quick) {
			MOVI2R(R3, (u32)(uintptr_t)GetSyscallFuncPointer(op));
			QuickCallFunction(quick);
			QuickCallFunction((void *)&ForceCheckIfStopped);
		} else {
			MOVI2R(R3, inst.constant);
			QuickCallFunction((void *)&SyscallWord);
		}
		LoadStaticRegisters();
		LWZ(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
		// IRInterpret returns 0 for Syscall: the block goes on (the frontend's ExitToPC follows).
		break;
	}

	case IROp::CallReplacement:
	{
		FlushAll();
		STW(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
		SaveStaticRegisters();  // replacement functions use MIPSState::r directly
		QuickCallFunction((void *)GetReplacementFunc(inst.constant)->replaceFunc);
		// R3 (the cycles) survives: the loads go to the pinned registers only
		LoadStaticRegisters();
		// IRInterpret: dest = cycles < 0 ? -1 : 0; downcount -= |cycles| (after the call, which may change it).
		SRAWI(R4, R3, 31);
		XOR(R5, R3, R4);
		SUBF(R5, R4, R5);
		LWZ(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
		SUBF(REG_DOWNCOUNT, R5, REG_DOWNCOUNT);
		{
			PPCReg d = regs_.MapGPR(inst.dest, MIPSMap::NOINIT);
			MR(d, R4);
			regs_.MarkGPRDirty(inst.dest);
		}
		break;
	}

	default:
		CompIR_Generic(inst);
		break;
	}
}

// Not compiled yet: the per-op fallback.
void PpcIRJitBackend::CompIR_Breakpoint(IRInst inst) { CompIR_Generic(inst); }
void PpcIRJitBackend::CompIR_ValidateAddress(IRInst inst) { CompIR_Generic(inst); }

} // namespace MIPSComp

#endif
