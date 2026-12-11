#include "ppsspp_config.h"
#if PPSSPP_ARCH(POWERPC)

#include "Common/Serialize/Serializer.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSCodeUtils.h"
#include "Core/MIPS/MIPSInt.h"
#include "Core/MIPS/MIPSTables.h"

#include "Core/MIPS/MIPSAnalyst.h"

#include "PpcRegCache.h"
#include "ppcEmitter.h"
#include "PpcJit.h"


#define _RS   ((op>>21) & 0x1F)
#define _RT   ((op>>16) & 0x1F)
#define _RD   ((op>>11) & 0x1F)
#define _FS   ((op>>11) & 0x1F)
#define _FT   ((op>>16) & 0x1F)
#define _FD   ((op>>6 ) & 0x1F)
#define _POS  ((op>>6 ) & 0x1F)
#define _SIZE ((op>>11) & 0x1F)

// All functions should have CONDITIONAL_DISABLE, so we can narrow things down to a file quickly.
// Currently known non working ones should have DISABLE.

//#define CONDITIONAL_DISABLE { Comp_Generic(op); return; }
#define CONDITIONAL_DISABLE {}
#define DISABLE { Comp_Generic(op); return; }

using namespace PpcGen;
using namespace PpcJitConstants;

namespace MIPSComp
{

void Jit::SetRegToEffectiveAddress(PpcGen::PPCReg r, int rs, s16 offset) {
	// &= Memory::MEMVIEW32_MASK (a run of low ones: keep bits mb..31)
	const int mb = __builtin_clz((u32)Memory::MEMVIEW32_MASK);
	if (offset) {
		ADDI(SREG, gpr.R(rs), offset);
		RLWINM(SREG, SREG, 0, mb, 31);
	} else {
		RLWINM(SREG, gpr.R(rs), 0, mb, 31);
	}
		
}
static bool IsBaseRegMemOp(u32 opc) {
	switch (opc) {
	case 32: case 33: case 34: case 35: case 36: case 37: case 38:  // lb lh lwl lw lbu lhu lwr
	case 40: case 41: case 42: case 43: case 46:                    // sb sh swl sw swr
	case 49: case 57: case 50: case 58: case 54: case 62:           // lwc1 swc1 lv.s sv.s lv.q sv.q
		return true;
	default:
		return false;
	}
}

PPCReg Jit::HostBase(int rs, u32 lookFrom) {
	if (rs == 0 || gpr.IsImm(rs))
		return INVALID_REG;
	addrClock_++;
	for (int i = 0; i < 2; i++) {
		if (addrMips_[i] == rs) {
			addrAge_[i] = addrClock_;
			return i ? R12 : R11;
		}
	}
	if (js.inDelaySlot)
		return INVALID_REG;  // the block ends after it
	// worth it only if a later access in this block uses the same base before it changes
	bool reuse = false;
	u32 pc = lookFrom ? lookFrom : js.compilerPC + 4;
	for (int n = 0; n < 12; n++, pc += 4) {
		const MIPSOpcode o = Memory::Read_Instruction(pc, true);
		if (IsBaseRegMemOp(o >> 26) && (int)((o >> 21) & 31) == rs) {
			reuse = true;
			break;
		}
		if ((int)MIPSAnalyst::GetOutGPReg(o) == rs)
			break;
		if (MIPSGetInfo(o) & (IS_CONDBRANCH | IS_JUMP)) {
			const MIPSOpcode d = Memory::Read_Instruction(pc + 4, true);  // the delay slot
			reuse = IsBaseRegMemOp(d >> 26) && (int)((d >> 21) & 31) == rs;
			break;
		}
	}
	if (!reuse)
		return INVALID_REG;
	const int i = addrMips_[0] < 0 ? 0 : addrMips_[1] < 0 ? 1 : (addrAge_[0] <= addrAge_[1] ? 0 : 1);
	const PPCReg h = i ? R12 : R11;
	RLWINM(h, gpr.R(rs), 0, __builtin_clz((u32)Memory::MEMVIEW32_MASK), 31);
	ADD(h, h, BASEREG);
	addrMips_[i] = rs;
	addrAge_[i] = addrClock_;
	return h;
}

void Jit::MemEA(int rs, s32 offset, PPCReg &ra, PPCReg &rb, u32 lookFrom) {
	const PPCReg h = HostBase(rs, lookFrom);
	if (h != INVALID_REG) {
		if (offset == 0) {
			ra = R0;  // X-form: RA = 0 reads as zero
			rb = h;
		} else {
			MOVI2R(SREG, offset);
			ra = h;
			rb = SREG;
		}
		return;
	}
	SetRegToEffectiveAddress(SREG, rs, (s16)offset);
	ra = BASEREG;
	rb = SREG;
}

void Jit::AddrCacheAfterOp(MIPSOpcode op) {
	const u64 d = gpr.TakeDirtied();
	const int out = (int)MIPSAnalyst::GetOutGPReg(op);
	for (int i = 0; i < 2; i++) {
		const int m = addrMips_[i];
		if (m >= 0 && (((d >> m) & 1) || m == out))
			addrMips_[i] = -1;
	}
}

void Jit::Comp_ITypeMem(MIPSOpcode op) {
	CONDITIONAL_DISABLE;

		int offset = (signed short)(op&0xFFFF);
		bool load = false;
		int rt = _RT;
		int rs = _RS;
		int o = op>>26;
		if (((op >> 29) & 1) == 0 && rt == 0) {
			// Don't load anything into $zr
			return;
		}

		if (!g_Config.bFastMemory) {
			DISABLE;
		}

		u32 iaddr = gpr.IsImm(rs) ? offset + gpr.GetImm(rs) : 0xFFFFFFFF;
		bool doCheck = false;
		PPCReg ra = BASEREG, rb = SREG;

		switch (o)
		{
		case 32: //lb
		case 33: //lh
		case 35: //lw
		case 36: //lbu
		case 37: //lhu
			load = true;
		case 40: //sb
		case 41: //sh
		case 43: //sw

			if (gpr.IsImm(rs) && Memory::IsValidAddress(iaddr)) {
				// We can compute the full address at compile time. Kickass.
				u32 addr = iaddr & Memory::MEMVIEW32_MASK;
				// Must be OK even if rs == rt since we have the value from imm already.
				gpr.MapReg(rt, load ? MAP_NOINIT | MAP_DIRTY : 0);
				MOVI2R(SREG, addr);
			} else {
				_dbg_assert_msg_(!gpr.IsImm(rs), "Invalid immediate address?  CPU bug?");
				load ? gpr.MapDirtyIn(rt, rs) : gpr.MapInIn(rt, rs);
				
				MemEA(rs, offset, ra, rb);
			}
			switch (o)
			{
			// Load
			case 32:  //lb
				LBZX(gpr.R(rt), ra, rb); 
				EXTSB(gpr.R(rt), gpr.R(rt));
				break;
			case 33:  //lh
				LHBRX(gpr.R(rt), ra, rb); 
				EXTSH(gpr.R(rt), gpr.R(rt));
				break;
			case 35: //lw
				LWBRX(gpr.R(rt), ra, rb); 
				break;
			case 36: //lbu
				LBZX (gpr.R(rt), ra, rb); 
				break;
			case 37: //lhu
				LHBRX (gpr.R(rt), ra, rb); 
				break;
			// Store
			case 40:  //sb
				STBX (gpr.R(rt), ra, rb); 
				break;
			case 41: //sh
				STHBRX(gpr.R(rt), ra, rb); 		
				break;
			case 43: //sw
				STWBRX(gpr.R(rt), ra, rb); 
				break;
			}
			break;
		case 34: //lwl
		case 38: //lwr
			load = true;
		case 42: //swl
		case 46: //swr
			if (!js.inDelaySlot) {
				// Optimisation: Combine to single unaligned load/store
				bool isLeft = (o == 34 || o == 42);
				MIPSOpcode nextOp = Memory::Read_Instruction(js.compilerPC + 4);
				// Find a matching shift in opposite direction with opposite offset.
				if (nextOp == (isLeft ? (op.encoding + (4<<26) - 3)
				                      : (op.encoding - (4<<26) + 3)))
				{
					EatInstruction(nextOp);
					nextOp = MIPSOpcode(((load ? 35 : 43) << 26) | ((isLeft ? nextOp : op) & 0x03FFFFFF)); //lw, sw
					Comp_ITypeMem(nextOp);
					return;
				}
			}

			{
				// Unpaired: the aligned word and variable shifts, as Int_ lwl/lwr/swl/swr. R6-R10 are scratch here.
				if (load)
					gpr.MapDirtyIn(rt, rs, false);  // rt keeps the bytes that aren't loaded
				else
					gpr.MapInIn(rt, rs);
				SetRegToEffectiveAddress(SREG, rs, offset);
				RLWINM(R6, SREG, 3, 27, 28);   // shift = (addr & 3) * 8
				RLWINM(SREG, SREG, 0, 0, 29);  // addr & ~3
				LWBRX(R7, BASEREG, SREG);      // mem
				SUBFIC(R8, R6, 24);            // 24 - shift
				PPCReg rtr = gpr.R(rt);
				switch (o) {
				case 34:  // lwl: (rt & (0x00ffffff >> shift)) | (mem << (24 - shift))
					MOVI2R(R9, 0x00ffffff);
					SRW(R9, R9, R6);
					AND(rtr, rtr, R9);
					SLW(R7, R7, R8);
					OR(rtr, rtr, R7);
					break;
				case 38:  // lwr: (rt & (0xffffff00 << (24 - shift))) | (mem >> shift)
					MOVI2R(R9, 0xffffff00);
					SLW(R9, R9, R8);
					AND(rtr, rtr, R9);
					SRW(R7, R7, R6);
					OR(rtr, rtr, R7);
					break;
				case 42:  // swl: (rt >> (24 - shift)) | (mem & (0xffffff00 << shift))
					MOVI2R(R9, 0xffffff00);
					SLW(R9, R9, R6);
					AND(R7, R7, R9);
					SRW(R10, rtr, R8);
					OR(R7, R7, R10);
					STWBRX(R7, BASEREG, SREG);
					break;
				case 46:  // swr: (rt << shift) | (mem & (0x00ffffff >> (24 - shift)))
					MOVI2R(R9, 0x00ffffff);
					SRW(R9, R9, R8);
					AND(R7, R7, R9);
					SLW(R10, rtr, R6);
					OR(R7, R7, R10);
					STWBRX(R7, BASEREG, SREG);
					break;
				}
			}
			break;
		default:
			Comp_Generic(op);
			return ;
		}
	}

	void Jit::Comp_Cache(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		// See Int_Cache: the data cache operations do nothing here; instruction cache ones (block invalidation)
		// still go to the interpreter. As the ARM64 JIT.
		int func = (op >> 16) & 0x1F;
		switch (func) {
		case 24: case 25: case 27: case 30:
			break;
		default:
			DISABLE;
		}
	}

	// ll/sc as Int_StoreSync: ll loads and sets llBit, sc stores (and sets rt to 1) only while llBit is set.
	void Jit::Comp_StoreSync(MIPSOpcode op) {
		CONDITIONAL_DISABLE;
		if (!g_Config.bFastMemory)
			DISABLE;
		int offset = (signed short)(op & 0xFFFF);
		int rt = _RT;
		int rs = _RS;
		switch (op >> 26) {
		case 48:  // ll
			if (rt != 0) {
				gpr.MapDirtyIn(rt, rs);
				SetRegToEffectiveAddress(SREG, rs, offset);
				LWBRX(gpr.R(rt), BASEREG, SREG);
			}
			MOVI2R(R6, 1);
			STW(R6, CTXREG, offsetof(MIPSState, llBit));
			break;
		case 56:  // sc
		{
			gpr.MapInIn(rt, rs);
			LWZ(R6, CTXREG, offsetof(MIPSState, llBit));
			CMPLI(R6, 0);
			PpcGen::FixupBranch noStore = B_Cond(_BEQ);
			SetRegToEffectiveAddress(SREG, rs, offset);
			STWBRX(gpr.R(rt), BASEREG, SREG);
			SetJumpTarget(noStore);
			if (rt != 0) {
				// rt = llBit ? 1 : 0 (R6 is 0 or 1 as stored by ll)
				gpr.MapReg(rt, MAP_DIRTY | MAP_NOINIT);
				MR(gpr.R(rt), R6);
			}
			break;
		}
		default:
			DISABLE;
		}
	}
}
#endif
