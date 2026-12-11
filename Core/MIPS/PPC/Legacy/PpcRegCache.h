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


/**
PPC reg cache based on arm version
**/

#pragma once

#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "ppcEmitter.h"

using namespace PpcGen;

// R2 to R8: mapped MIPS regs
// R9 = code pointers
// R10 = MIPS context
// R11 = base pointer


// R18 to R31: mapped MIPS regs
// R14 = MIPS context
// R15 = downcount register
// R16 = code pointer
// R17 = base pointer

#if 1
#define CTXREG  (R14)
#define DCNTREG (R15)
#define CODEREG (R16)
#define BASEREG (R17)
#else
#define CTXREG  (R6)
#define DCNTREG (R7)
#define CODEREG (R8)
#define BASEREG (R9)
#endif


// Safe to use this as scratch regs ?
#define SREG    (R5)
#define FLAGREG (R18)

namespace PpcJitConstants {

// Special MIPS registers: 
enum {
	MIPSREG_HI = 32,
	MIPSREG_LO = 33,
	TOTAL_MAPPABLE_MIPSREGS = 34,
};

enum RegMIPSLoc {
	ML_IMM,
	ML_PPCREG,
	ML_MEM,
};

#undef MAP_DIRTY
#undef MAP_NOINIT
// Initing is the default so the flag is reversed.
enum {
	MAP_DIRTY = 1,
	MAP_NOINIT = 2 | MAP_DIRTY,
};

}

typedef int MIPSReg;

struct RegPPC {
	int mipsReg;  // if -1, no mipsreg attached.
	bool isDirty;  // Should the register be written back?
};


struct RegMIPS {
	// Where is this MIPS register?
	PpcJitConstants::RegMIPSLoc loc;
	// Data (only one of these is used, depending on loc. Could make a union).
	u32 imm;
	PPCReg reg;  // reg index
	bool spillLock;  // if true, this register cannot be spilled.
	// If loc == ML_MEM, it's back in its location in the CPU context struct.
};

namespace MIPSComp {
	struct PpcJitOptions;
}

class PpcRegCache
{
public:
	PpcRegCache(MIPSState *mips, MIPSComp::PpcJitOptions *options);
	~PpcRegCache() {}

	void Init(PPCXEmitter *emitter);
	void Start(MIPSAnalyst::AnalysisResults &stats);

	// Protect the arm register containing a MIPS register from spilling, to ensure that
	// it's being kept allocated.
	void SpillLock(MIPSReg reg, MIPSReg reg2 = -1, MIPSReg reg3 = -1, MIPSReg reg4 = -1);
	void ReleaseSpillLock(MIPSReg reg);
	void ReleaseSpillLocks();

	void SetImm(MIPSReg reg, u32 immVal);
	bool IsImm(MIPSReg reg) const;
	u32 GetImm(MIPSReg reg) const;

	// Returns an ARM register containing the requested MIPS register.
	PPCReg MapReg(MIPSReg reg, int mapFlags = 0);
	void MapInIn(MIPSReg rd, MIPSReg rs);
	void MapDirtyIn(MIPSReg rd, MIPSReg rs, bool avoidLoad = true);
	void MapDirtyInIn(MIPSReg rd, MIPSReg rs, MIPSReg rt, bool avoidLoad = true);
	void MapDirtyDirtyInIn(MIPSReg rd1, MIPSReg rd2, MIPSReg rs, MIPSReg rt, bool avoidLoad = true);
	void FlushPpcReg(PPCReg r);
	void FlushR(MIPSReg r);
	void FlushBeforeCall();
	void FlushAll();

	// The hottest MIPS GPRs live in fixed PPC registers (taken from the end of R20-R31) across blocks, linked
	// exits and the dispatcher; MIPSState::r[] is current for them only around C calls (StorePinned before,
	// LoadPinned after) and outside the JIT. SetPinned only before any JIT code exists (the Jit constructor).
	void SetPinned(int count);
	int PinnedCount() const { return pinCount_; }
	bool IsPinned(MIPSReg r) const { return r >= 0 && r < NUM_MIPSREG_PUB && pinOf_[r] != INVALID_REG; }
	void StorePinned();  // block code: current values to MIPSState (immediates materialized first)
	void LoadPinned();   // block code: after a C call that may have changed MIPSState
	void EmitPinnedStores(PPCXEmitter *e) const;  // fixed code: raw stores / loads
	void EmitPinnedLoads(PPCXEmitter *e) const;
	// MIPS GPRs written (MAP_DIRTY / SetImm) since the last call: the JIT drops host addresses cached for them
	u64 TakeDirtied() { u64 d = dirtied_; dirtied_ = 0; return d; }

	PPCReg R(int preg); // Returns a cached register

	void SetEmitter(PPCXEmitter *emitter) { emit_ = emitter; }

	// For better log output only.
	void SetCompilerPC(u32 compilerPC) { compilerPC_ = compilerPC; }

	int GetMipsRegOffset(MIPSReg r);

private:
	const PPCReg *GetMIPSAllocationOrder(int &count) const;
	void MaterializePinned(MIPSReg r);
	enum { NUM_MIPSREG_PUB = PpcJitConstants::TOTAL_MAPPABLE_MIPSREGS };
	int pinCount_ = 0;
	PPCReg pinOf_[NUM_MIPSREG_PUB];
	PPCReg dynOrder_[12];
	int dynCount_ = 12;
	u64 dirtied_ = 0;

	MIPSState *mips_;
	MIPSComp::PpcJitOptions *options_;
	PPCXEmitter *emit_;
	u32 compilerPC_;

	enum {
		NUM_PPCREG = 32,
		NUM_MIPSREG = PpcJitConstants::TOTAL_MAPPABLE_MIPSREGS,
	};

	RegPPC ar[NUM_MIPSREG];
	RegMIPS mr[NUM_MIPSREG];
};
