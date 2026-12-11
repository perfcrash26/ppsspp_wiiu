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

#include <algorithm>
#include <cstddef>

#include "Common/Log.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/PPC/IrPpcRegCache.h"
#include "Core/MIPS/JitCommon/JitState.h"

using namespace PpcGen;
using namespace PpcIRJitConstants;

static_assert(offsetof(MIPSState, r) == 0, "IR reg offsets are r * 4");

PpcIRRegCache::PpcIRRegCache(MIPSComp::JitOptions *jo)
	: IRNativeRegCacheBase(jo) {
	config_.totalNativeRegs = NUM_PPCGPR + NUM_PPCFPR;
	config_.mapUseVRegs = false;
	config_.mapFPUSIMD = false;
}

// Sampled share of the JIT's MIPS GPR context traffic by register, most first (the old JIT's jitpin set).
static const IRReg kPinMips[8] = { MIPS_REG_A0, MIPS_REG_A1, MIPS_REG_A2, MIPS_REG_SP, MIPS_REG_S0, MIPS_REG_RA,
                                   MIPS_REG_A3, MIPS_REG_S1 };
static const PPCReg kPinPpc[8] = { R31, R30, R29, R28, R27, R26, R25, R24 };

void PpcIRRegCache::Init(PPCXEmitter *emitter) {
	emit_ = emitter;
	pinCount_ = 8;
	for (int i = 0; i < pinCount_; i++) {
		statics_[i] = {};
		statics_[i].mr = kPinMips[i];
		statics_[i].nr = (IRNativeReg)kPinPpc[i];
		statics_[i].loc = MIPSLoc::REG;
	}
	// Callee-saved first. Not R0-R5 (zero base / scratch), R1, R2, R13, R14 (ctx), R15 (downcount), R16 (code),
	// R17 (memory), R12 (REG_MASKEDBASE), nor the pinned registers.
	static const int order[] = { R18, R19, R20, R21, R22, R23, R24, R25, R26, R27, R28, R29, R30, R31,
	                             R6, R7, R8, R9, R10, R11 };
	gprOrderCount_ = 0;
	for (int r : order) {
		bool pinned = false;
		for (int i = 0; i < pinCount_; i++)
			pinned = pinned || kPinPpc[i] == (PPCReg)r;
		if (!pinned)
			gprOrder_[gprOrderCount_++] = r;
	}
}

const IRNativeRegCacheBase::StaticAllocation *PpcIRRegCache::GetStaticAllocations(int &count) const {
	count = pinCount_;
	return statics_;
}

void PpcIRRegCache::EmitSaveStaticRegisters() {
	for (int i = 0; i < pinCount_; i++)
		emit_->STW(kPinPpc[i], REG_CTX, GetMipsRegOffset(kPinMips[i]));
}

void PpcIRRegCache::EmitLoadStaticRegisters() {
	for (int i = 0; i < pinCount_; i++)
		emit_->LWZ(kPinPpc[i], REG_CTX, GetMipsRegOffset(kPinMips[i]));
}

const int *PpcIRRegCache::GetAllocationOrder(MIPSLoc type, MIPSMap flags, int &count, int &base) const {
	if (type == MIPSLoc::REG) {
		// Built in Init (pinned registers left out).
		base = 0;
		count = gprOrderCount_;
		return gprOrder_;
	} else if (type == MIPSLoc::FREG) {
		// FPR n is native reg 32 + n. f0/f1 are scratch.
		static const int allocationOrder[] = {
			14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
			2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
		};
		base = -NUM_PPCGPR;
		count = ARRAY_SIZE(allocationOrder);
		return allocationOrder;
	}
	_assert_msg_(false, "Allocation order not implemented");
	count = 0;
	return nullptr;
}

void PpcIRRegCache::LoadNativeReg(IRNativeReg nreg, IRReg first, int lanes) {
	_assert_(lanes == 1);
	_dbg_assert_(first != MIPS_REG_ZERO);
	if (nreg < NUM_PPCGPR) {
		emit_->LWZ((PPCReg)nreg, REG_CTX, GetMipsRegOffset(first));
	} else {
		emit_->LFS((PPCReg)(nreg - NUM_PPCGPR), REG_CTX, GetMipsRegOffset(first));
	}
}

void PpcIRRegCache::StoreNativeReg(IRNativeReg nreg, IRReg first, int lanes) {
	_assert_(lanes == 1);
	_dbg_assert_(first != MIPS_REG_ZERO);
	if (nreg < NUM_PPCGPR) {
		emit_->STW((PPCReg)nreg, REG_CTX, GetMipsRegOffset(first));
	} else {
		emit_->SFS((PPCReg)(nreg - NUM_PPCGPR), REG_CTX, GetMipsRegOffset(first));
	}
}

void PpcIRRegCache::SetNativeRegValue(IRNativeReg nreg, uint32_t imm) {
	_assert_(nreg > 0 && nreg < NUM_PPCGPR);
	emit_->MOVI2R((PPCReg)nreg, imm);
}

void PpcIRRegCache::StoreRegValue(IRReg mreg, uint32_t imm) {
	_assert_(IsValidGPRNoZero(mreg));
	PPCReg storeReg = INVALID_REG;
	for (int i = 0; i < TOTAL_MAPPABLE_IRREGS; ++i) {
		if (mr[i].loc == MIPSLoc::REG_IMM && mr[i].imm == imm) {
			storeReg = (PPCReg)mr[i].nReg;
			break;
		}
	}
	if (storeReg == INVALID_REG) {
		// R0, not a scratch: flushes happen between an op's mapping and its code.
		emit_->MOVI2R(R0, imm);
		storeReg = R0;
	}
	emit_->STW(storeReg, REG_CTX, GetMipsRegOffset(mreg));
}

PPCReg PpcIRRegCache::MapGPR(IRReg mipsReg, MIPSMap mapFlags) {
	_dbg_assert_(IsValidGPR(mipsReg));
	return (PPCReg)MapNativeReg(MIPSLoc::REG, mipsReg, 1, mapFlags);
}

PPCReg PpcIRRegCache::MapFPR(IRReg mipsReg, MIPSMap mapFlags) {
	_dbg_assert_(IsValidFPR(mipsReg));
	IRNativeReg nreg = MapNativeReg(MIPSLoc::FREG, mipsReg + 32, 1, mapFlags);
	_assert_(nreg >= NUM_PPCGPR);
	return (PPCReg)(nreg - NUM_PPCGPR);
}

PPCReg PpcIRRegCache::R(IRReg mipsReg) {
	_dbg_assert_(IsValidGPR(mipsReg));
	_assert_msg_(mr[mipsReg].loc == MIPSLoc::REG || mr[mipsReg].loc == MIPSLoc::REG_IMM, "IR reg %d not in a PPC reg", mipsReg);
	return (PPCReg)mr[mipsReg].nReg;
}

PPCReg PpcIRRegCache::F(IRReg mipsReg) {
	_dbg_assert_(IsValidFPR(mipsReg));
	_assert_msg_(mr[mipsReg + 32].loc == MIPSLoc::FREG, "IR fpr %d not in a PPC fpr", mipsReg);
	return (PPCReg)(mr[mipsReg + 32].nReg - NUM_PPCGPR);
}

bool PpcIRRegCache::IsFPRHomeValid(IRReg fpr) {
	_dbg_assert_(IsValidFPR(fpr));
	const RegStatusMIPS &m = mr[fpr + 32];
	if (m.loc == MIPSLoc::MEM)
		return true;
	return m.loc == MIPSLoc::FREG && m.lane == -1 && !nr[m.nReg].isDirty;
}

void PpcIRRegCache::DiscardFPR(IRReg fpr) {
	_dbg_assert_(IsValidFPR(fpr));
	DiscardReg(fpr + 32);
}

#endif
