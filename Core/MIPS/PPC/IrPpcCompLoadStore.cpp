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

#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/PPC/IrPpcJit.h"

// Guest loads/stores like Memory::ReadUnchecked/WriteUnchecked: (addr & MEMVIEW32_MASK) off REG_MEMBASE, no checks.
// Guest memory is little-endian: byte-reversed halfwords/words, bytes as they are (big-endian rule 1).

#define CONDITIONAL_DISABLE(flag) if (jo.Disabled(JitDisable::flag)) { CompIR_Generic(inst); return; }
#define INVALIDOP { _assert_msg_(false, "Invalid IR inst %d", (int)inst.op); CompIR_Generic(inst); return; }

namespace MIPSComp {

using namespace PpcGen;
using namespace PpcIRJitConstants;

void PpcIRJitBackend::CompIR_Load(IRInst inst) {
	CONDITIONAL_DISABLE(LSU);

	switch (inst.op) {
	case IROp::Load8:
	case IROp::Load8Ext:
	case IROp::Load16:
	case IROp::Load16Ext:
	case IROp::Load32:
	{
		// An imm base needs no register.
		if (regs_.IsGPRImm(inst.src1) && inst.src1 != inst.dest)
			regs_.MapGPR(inst.dest, MIPSMap::NOINIT);
		else
			regs_.Map(inst);
		const PPCReg addr = GuestAddressReg(inst.src1, (s32)inst.constant);
		PPCReg d = regs_.R(inst.dest);
		switch (inst.op) {
		case IROp::Load8:
			LBZX(d, REG_MEMBASE, addr);
			break;
		case IROp::Load8Ext:
			LBZX(d, REG_MEMBASE, addr);
			EXTSB(d, d);
			break;
		case IROp::Load16:
			LHBRX(d, REG_MEMBASE, addr);
			break;
		case IROp::Load16Ext:
			LHBRX(d, REG_MEMBASE, addr);
			EXTSH(d, d);
			break;
		default:
			LWBRX(d, REG_MEMBASE, addr);
			break;
		}
		break;
	}

	case IROp::Load32Linked:
		// The interpreter: dest = the word unless dest is $zero; llBit = 1.
		if (inst.dest != MIPS_REG_ZERO) {
			if (regs_.IsGPRImm(inst.src1) && inst.src1 != inst.dest)
				regs_.MapGPR(inst.dest, MIPSMap::NOINIT);
			else
				regs_.Map(inst);
			GuestAddress(inst.src1, (s32)inst.constant);
			LWBRX(regs_.R(inst.dest), REG_MEMBASE, SCRATCH1);
			regs_.MarkGPRDirty(inst.dest);
		}
		regs_.SetGPRImm(IRREG_LLBIT, 1);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Store(IRInst inst) {
	CONDITIONAL_DISABLE(LSU);

	switch (inst.op) {
	case IROp::Store8:
	case IROp::Store16:
	case IROp::Store32:
	{
		if (regs_.IsGPRImm(inst.src1) && inst.src1 != inst.src3)
			regs_.MapGPR(inst.src3);
		else
			regs_.Map(inst);
		const PPCReg addr = GuestAddressReg(inst.src1, (s32)inst.constant);
		PPCReg v = regs_.R(inst.src3);
		if (inst.op == IROp::Store8)
			STBX(v, REG_MEMBASE, addr);
		else if (inst.op == IROp::Store16)
			STHBRX(v, REG_MEMBASE, addr);
		else
			STWBRX(v, REG_MEMBASE, addr);
		break;
	}

	default:
		INVALIDOP;
		break;
	}
}

// lwl/lwr/swl/swr as IRInterpreter.cpp: the aligned word (addr & ~3) and shifts by (addr & 3) * 8, never a
// misaligned access. Scratch: R0, SCRATCH1-3 (R0 only where rA = 0 doesn't mean literal zero).
void PpcIRJitBackend::CompIR_LoadShift(IRInst inst) {
	CONDITIONAL_DISABLE(LSU);

	switch (inst.op) {
	case IROp::Load32Left:
	case IROp::Load32Right:
	{
		if (inst.dest == MIPS_REG_ZERO)
			break;  // no side effect
		regs_.Map(inst);  // IRFLAG_SRC3DST: dest is read too
		GuestAddress(inst.src1, (s32)inst.constant);
		RLWINM(SCRATCH2, SCRATCH1, 3, 27, 28);  // shift = (addr & 3) * 8
		RLWINM(SCRATCH1, SCRATCH1, 0, 0, 29);   // addr & ~3
		LWBRX(SCRATCH3, REG_MEMBASE, SCRATCH1);  // mem
		PPCReg d = regs_.R(inst.dest);
		if (inst.op == IROp::Load32Left) {
			// (dest & (0x00ffffff >> shift)) | (mem << (24 - shift))
			LIS(SCRATCH1, 0x00FF);
			ORI(SCRATCH1, SCRATCH1, 0xFFFF);
			SRW(SCRATCH1, SCRATCH1, SCRATCH2);
			AND(SCRATCH1, d, SCRATCH1);
			SUBFIC(SCRATCH2, SCRATCH2, 24);
			SLW(SCRATCH3, SCRATCH3, SCRATCH2);
			OR(d, SCRATCH1, SCRATCH3);
		} else {
			// (dest & (0xffffff00 << (24 - shift))) | (mem >> shift)
			SRW(SCRATCH3, SCRATCH3, SCRATCH2);
			SUBFIC(SCRATCH2, SCRATCH2, 24);
			LI(SCRATCH1, 0xFF00);  // 0xFFFFFF00
			SLW(SCRATCH1, SCRATCH1, SCRATCH2);
			AND(SCRATCH1, d, SCRATCH1);
			OR(d, SCRATCH1, SCRATCH3);
		}
		regs_.MarkGPRDirty(inst.dest);
		break;
	}

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_StoreShift(IRInst inst) {
	CONDITIONAL_DISABLE(LSU);

	switch (inst.op) {
	case IROp::Store32Left:
	case IROp::Store32Right:
	{
		if (inst.src3 == MIPS_REG_ZERO) {
			CompIR_Generic(inst);  // rare: no register for the value
			break;
		}
		regs_.Map(inst);
		GuestAddress(inst.src1, (s32)inst.constant);
		RLWINM(SCRATCH2, SCRATCH1, 3, 27, 28);  // shift
		RLWINM(SCRATCH1, SCRATCH1, 0, 0, 29);   // addr & ~3
		LWBRX(SCRATCH3, REG_MEMBASE, SCRATCH1);  // mem
		PPCReg v = regs_.R(inst.src3);
		if (inst.op == IROp::Store32Left) {
			// (v >> (24 - shift)) | (mem & (0xffffff00 << shift))
			LI(R0, 0xFF00);
			SLW(R0, R0, SCRATCH2);
			AND(SCRATCH3, SCRATCH3, R0);
			SUBFIC(SCRATCH2, SCRATCH2, 24);
			SRW(R0, v, SCRATCH2);
			OR(SCRATCH3, SCRATCH3, R0);
		} else {
			// (v << shift) | (mem & (0x00ffffff >> (24 - shift))): that mask keeps mem's low `shift` bits,
			// mem - ((mem >> shift) << shift)
			SRW(R0, SCRATCH3, SCRATCH2);
			SLW(R0, R0, SCRATCH2);
			SUBF(SCRATCH3, R0, SCRATCH3);
			SLW(R0, v, SCRATCH2);
			OR(SCRATCH3, SCRATCH3, R0);
		}
		STWBRX(SCRATCH3, REG_MEMBASE, SCRATCH1);
		break;
	}

	default:
		INVALIDOP;
		break;
	}
}

// sc as the interpreter: store and dest = 1 when llBit is set, else dest = 0 (dest and the value are one register).
void PpcIRJitBackend::CompIR_CondStore(IRInst inst) {
	CONDITIONAL_DISABLE(LSU);

	if (inst.op != IROp::Store32Conditional || inst.src3 == MIPS_REG_ZERO) {
		CompIR_Generic(inst);
		return;
	}
	regs_.MapWithExtra(inst, { { 'G', IRREG_LLBIT, 1, MIPSMap::INIT } });
	GuestAddress(inst.src1, (s32)inst.constant);
	PPCReg v = regs_.R(inst.src3);
	CMPI(regs_.R(IRREG_LLBIT), 0);
	FixupBranch fail = B_Cond(_BEQ);
	STWBRX(v, REG_MEMBASE, SCRATCH1);
	LI(v, 1);
	FixupBranch done = B();
	SetJumpTarget(fail);
	LI(v, 0);
	SetJumpTarget(done);
	regs_.MarkGPRDirty(inst.src3);
}

} // namespace MIPSComp

#endif
