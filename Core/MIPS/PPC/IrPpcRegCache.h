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

#pragma once

#include "Common/ppcEmitter.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/IR/IRRegCache.h"

namespace PpcIRJitConstants {
// Same fixed registers as the PPC JIT (PpcRegCache.h), the downcount in R15 like its DCNTREG. MIPSState::downcount
// is current only around C calls (stored before, reloaded after: Advance, the fallback, leaving the JIT).
const PpcGen::PPCReg REG_CTX = PpcGen::R14;
const PpcGen::PPCReg REG_DOWNCOUNT = PpcGen::R15;
const PpcGen::PPCReg REG_CODEBASE = PpcGen::R16;
const PpcGen::PPCReg REG_MEMBASE = PpcGen::R17;

// Never allocated. R0 also holds immediates the cache stores while flushing, so it's not a scratch for ops.
const PpcGen::PPCReg SCRATCH1 = PpcGen::R3;
const PpcGen::PPCReg SCRATCH2 = PpcGen::R4;
const PpcGen::PPCReg SCRATCH3 = PpcGen::R5;
const PpcGen::PPCReg FSCRATCH1 = PpcGen::FPR0;
const PpcGen::PPCReg FSCRATCH2 = PpcGen::FPR1;
// Not allocated either: (base & MEMVIEW32_MASK) of the last guest access's base register, reused by the following
// accesses with the same base (GuestAddress; valid across consecutive memory ops only).
const PpcGen::PPCReg REG_MASKEDBASE = PpcGen::R12;
}

// Native reg numbers: GPRs 0-31, FPRs 32-63. Volatile registers are in the pools too: every C call from a block
// (the fallback, the exits) comes after FlushAll.
class PpcIRRegCache : public IRNativeRegCacheBase {
public:
	PpcIRRegCache(MIPSComp::JitOptions *jo);

	void Init(PpcGen::PPCXEmitter *emitter);

	PpcGen::PPCReg MapGPR(IRReg reg, MIPSMap mapFlags = MIPSMap::INIT);
	PpcGen::PPCReg MapFPR(IRReg reg, MIPSMap mapFlags = MIPSMap::INIT);

	PpcGen::PPCReg R(IRReg reg);
	PpcGen::PPCReg F(IRReg reg);

	// The FPR's MIPSState word holds its current value (not mapped, or mapped but clean).
	bool IsFPRHomeValid(IRReg fpr);
	// Forget an FPR's native copy (its MIPSState word is about to be written directly).
	void DiscardFPR(IRReg fpr);

	// Pinned GPRs ("irpin N", default 8, read once at JIT creation, 0-8): the hottest MIPS GPRs live in R31 down to R24 across
	// blocks, links and the dispatcher (the shared cache's static allocations, as the ARM64 backend's). MIPSState::r
	// is current for them only around C calls that read or write it and outside the JIT: save before, load after.
	int PinnedCount() const { return pinCount_; }
	void EmitSaveStaticRegisters();
	void EmitLoadStaticRegisters();

protected:
	const int *GetAllocationOrder(MIPSLoc type, MIPSMap flags, int &count, int &base) const override;
	const StaticAllocation *GetStaticAllocations(int &count) const override;

	void LoadNativeReg(IRNativeReg nreg, IRReg first, int lanes) override;
	void StoreNativeReg(IRNativeReg nreg, IRReg first, int lanes) override;
	void SetNativeRegValue(IRNativeReg nreg, uint32_t imm) override;
	void StoreRegValue(IRReg mreg, uint32_t imm) override;

private:
	PpcGen::PPCXEmitter *emit_ = nullptr;
	int pinCount_ = 0;
	StaticAllocation statics_[8];
	int gprOrder_[32];
	int gprOrderCount_ = 0;

	enum {
		NUM_PPCGPR = 32,
		NUM_PPCFPR = 32,
	};
};
