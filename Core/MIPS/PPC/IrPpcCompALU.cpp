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

#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/PPC/IrPpcJit.h"

// Integer ALU. Semantics: IRInterpreter.cpp. HI and LO are two words and two registers (big-endian rule 5).

#define CONDITIONAL_DISABLE(flag) if (jo.Disabled(JitDisable::flag)) { CompIR_Generic(inst); return; }
#define INVALIDOP { _assert_msg_(false, "Invalid IR inst %d", (int)inst.op); CompIR_Generic(inst); return; }

namespace MIPSComp {

using namespace PpcGen;
using namespace PpcIRJitConstants;

// A run of ones (possibly wrapping) as rlwinm's mb..me.
static bool MaskToRlwinm(u32 mask, int &mb, int &me) {
	if (mask == 0 || mask == 0xFFFFFFFF)
		return false;
	if (((mask + (mask & (0 - mask))) & mask) == 0) {
		mb = __builtin_clz(mask);
		me = 31 - __builtin_ctz(mask);
		return true;
	}
	u32 inv = ~mask;
	if (((inv + (inv & (0 - inv))) & inv) == 0) {
		mb = 32 - __builtin_ctz(inv);
		me = __builtin_clz(inv) - 1;
		return true;
	}
	return false;
}

void PpcIRJitBackend::CompIR_Arith(IRInst inst) {
	CONDITIONAL_DISABLE(ALU);

	switch (inst.op) {
	case IROp::Add:
		regs_.Map(inst);
		ADD(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		break;

	case IROp::Sub:
		regs_.Map(inst);
		SUB(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		break;

	case IROp::AddConst:
	case IROp::SubConst:
	{
		u32 imm = inst.op == IROp::AddConst ? inst.constant : (u32)(0 - inst.constant);
		regs_.Map(inst);
		if (imm == 0) {
			if (inst.dest != inst.src1)
				MR(regs_.R(inst.dest), regs_.R(inst.src1));
		} else {
			AddImm(regs_.R(inst.dest), regs_.R(inst.src1), imm);
		}
		break;
	}

	case IROp::Neg:
		regs_.Map(inst);
		NEG(regs_.R(inst.dest), regs_.R(inst.src1));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Logic(IRInst inst) {
	CONDITIONAL_DISABLE(ALU);

	switch (inst.op) {
	case IROp::And:
	case IROp::Or:
		if (inst.src1 == inst.src2) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MR(regs_.R(inst.dest), regs_.R(inst.src1));
			}
		} else {
			regs_.Map(inst);
			if (inst.op == IROp::And)
				AND(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
			else
				OR(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		}
		break;

	case IROp::Xor:
		if (inst.src1 == inst.src2) {
			regs_.SetGPRImm(inst.dest, 0);
		} else {
			regs_.Map(inst);
			XOR(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		}
		break;

	case IROp::AndConst:
	{
		u32 c = inst.constant;
		int mb, me;
		if (c == 0) {
			regs_.SetGPRImm(inst.dest, 0);
			break;
		}
		regs_.Map(inst);
		PPCReg d = regs_.R(inst.dest), s = regs_.R(inst.src1);
		if (c == 0xFFFFFFFF) {
			if (d != s)
				MR(d, s);
		} else if (MaskToRlwinm(c, mb, me)) {
			RLWINM(d, s, 0, mb, me);
		} else if ((c & 0xFFFF0000) == 0) {
			ANDI(d, s, (u16)c);
		} else if ((c & 0xFFFF) == 0) {
			ANDIS(d, s, (u16)(c >> 16));
		} else {
			MOVI2R(SCRATCH1, c);
			AND(d, s, SCRATCH1);
		}
		break;
	}

	case IROp::OrConst:
	case IROp::XorConst:
	{
		u32 c = inst.constant;
		regs_.Map(inst);
		PPCReg d = regs_.R(inst.dest), s = regs_.R(inst.src1);
		u16 lo = (u16)(c & 0xFFFF), hi = (u16)(c >> 16);
		if (c == 0 && d != s)
			MR(d, s);
		if (inst.op == IROp::OrConst) {
			if (hi != 0) {
				ORIS(d, s, hi);
				s = d;
			}
			if (lo != 0)
				ORI(d, s, lo);
		} else {
			if (hi != 0) {
				XORIS(d, s, hi);
				s = d;
			}
			if (lo != 0)
				XORI(d, s, lo);
		}
		break;
	}

	case IROp::Not:
		regs_.Map(inst);
		NOR(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src1));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Bits(IRInst inst) {
	CONDITIONAL_DISABLE(ALU_BIT);

	switch (inst.op) {
	case IROp::BSwap32:
	{
		regs_.Map(inst);
		PPCReg d = regs_.R(inst.dest), s = regs_.R(inst.src1);
		PPCReg t = d == s ? SCRATCH1 : d;
		// [a b c d] -> [b c d a] -> [d c d a] -> [d c b a]
		RLWINM(t, s, 8, 0, 31);
		RLWIMI(t, s, 24, 0, 7);
		RLWIMI(t, s, 24, 16, 23);
		if (t != d)
			MR(d, t);
		break;
	}

	case IROp::BSwap16:
	{
		regs_.Map(inst);
		PPCReg d = regs_.R(inst.dest), s = regs_.R(inst.src1);
		PPCReg t = d == s ? SCRATCH1 : d;
		// [a b c d] -> [d a b c] -> [b a d c]
		RLWINM(t, s, 24, 0, 31);
		RLWIMI(t, s, 8, 0, 7);
		RLWIMI(t, s, 8, 16, 23);
		if (t != d)
			MR(d, t);
		break;
	}

	case IROp::ReverseBits:
	{
		regs_.Map(inst);
		PPCReg d = regs_.R(inst.dest), s = regs_.R(inst.src1);
		RLWINM(SCRATCH1, s, 8, 0, 31);
		RLWIMI(SCRATCH1, s, 24, 0, 7);
		RLWIMI(SCRATCH1, s, 24, 16, 23);
		static const struct { int shift; u32 mask; } steps[] = { { 4, 0x0F0F0F0F }, { 2, 0x33333333 }, { 1, 0x55555555 } };
		for (const auto &st : steps) {
			// x = ((x >> k) & m) | ((x & m) << k)
			MOVI2R(SCRATCH2, st.mask);
			SRWI(SCRATCH3, SCRATCH1, st.shift);
			AND(SCRATCH3, SCRATCH3, SCRATCH2);
			AND(SCRATCH1, SCRATCH1, SCRATCH2);
			SLWI(SCRATCH1, SCRATCH1, st.shift);
			OR(SCRATCH1, SCRATCH1, SCRATCH3);
		}
		MR(d, SCRATCH1);
		break;
	}

	case IROp::Clz:
		regs_.Map(inst);
		CNTLZW(regs_.R(inst.dest), regs_.R(inst.src1));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Shift(IRInst inst) {
	CONDITIONAL_DISABLE(ALU);

	switch (inst.op) {
	case IROp::Shl:
	case IROp::Shr:
	case IROp::Sar:
		regs_.Map(inst);
		// The IR masks the amount to 5 bits; slw/srw/sraw use 6.
		ANDI(SCRATCH1, regs_.R(inst.src2), 31);
		if (inst.op == IROp::Shl)
			SLW(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
		else if (inst.op == IROp::Shr)
			SRW(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
		else
			SRAW(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
		break;

	case IROp::Ror:
		regs_.Map(inst);
		// Rotate right by n = rotate left by -n (rlwnm uses the low 5 bits).
		NEG(SCRATCH1, regs_.R(inst.src2));
		RLWNM(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1, 0, 31);
		break;

	case IROp::ShlImm:
	case IROp::ShrImm:
		if (inst.src2 >= 32) {
			regs_.SetGPRImm(inst.dest, 0);
		} else if (inst.src2 == 0) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MR(regs_.R(inst.dest), regs_.R(inst.src1));
			}
		} else {
			regs_.Map(inst);
			if (inst.op == IROp::ShlImm)
				SLWI(regs_.R(inst.dest), regs_.R(inst.src1), inst.src2);
			else
				SRWI(regs_.R(inst.dest), regs_.R(inst.src1), inst.src2);
		}
		break;

	case IROp::SarImm:
		if (inst.src2 == 0) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MR(regs_.R(inst.dest), regs_.R(inst.src1));
			}
		} else {
			regs_.Map(inst);
			SRAWI(regs_.R(inst.dest), regs_.R(inst.src1), inst.src2 >= 32 ? 31 : inst.src2);
		}
		break;

	case IROp::RorImm:
		if ((inst.src2 & 31) == 0) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MR(regs_.R(inst.dest), regs_.R(inst.src1));
			}
		} else {
			regs_.Map(inst);
			RLWINM(regs_.R(inst.dest), regs_.R(inst.src1), 32 - (inst.src2 & 31), 0, 31);
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Compare(IRInst inst) {
	CONDITIONAL_DISABLE(ALU);

	switch (inst.op) {
	case IROp::Slt:
	case IROp::SltU:
		regs_.Map(inst);
		SetLessThan(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2), inst.op == IROp::Slt);
		break;

	case IROp::SltConst:
		regs_.Map(inst);
		if (inst.constant == 0) {
			// The sign bit.
			SRWI(regs_.R(inst.dest), regs_.R(inst.src1), 31);
		} else {
			MOVI2R(SCRATCH2, inst.constant);
			SetLessThan(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH2, true);
		}
		break;

	case IROp::SltUConst:
		if (inst.constant == 0) {
			regs_.SetGPRImm(inst.dest, 0);
		} else {
			regs_.Map(inst);
			MOVI2R(SCRATCH2, inst.constant);
			SetLessThan(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH2, false);
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_CondAssign(IRInst inst) {
	CONDITIONAL_DISABLE(ALU);

	FixupBranch skip;
	switch (inst.op) {
	case IROp::MovZ:
	case IROp::MovNZ:
		if (inst.dest == inst.src2)
			return;
		regs_.Map(inst);
		CMPI(regs_.R(inst.src1), 0);
		skip = B_Cond(inst.op == IROp::MovZ ? _BNE : _BEQ);
		MR(regs_.R(inst.dest), regs_.R(inst.src2));
		SetJumpTarget(skip);
		break;

	case IROp::Max:
	case IROp::Min:
		if (inst.src1 == inst.src2) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MR(regs_.R(inst.dest), regs_.R(inst.src1));
			}
			break;
		}
		{
			regs_.Map(inst);
			PPCReg d = regs_.R(inst.dest), a = regs_.R(inst.src1), b = regs_.R(inst.src2);
			// Max: a > b ? a : b. Min: a < b ? a : b.
			bool isMax = inst.op == IROp::Max;
			CMP(a, b);
			if (d == a) {
				skip = B_Cond(isMax ? _BGT : _BLT);
				MR(d, b);
			} else {
				if (d != b)
					MR(d, b);
				skip = B_Cond(isMax ? _BLE : _BGE);
				MR(d, a);
			}
			SetJumpTarget(skip);
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_HiLo(IRInst inst) {
	CONDITIONAL_DISABLE(MULDIV);

	switch (inst.op) {
	case IROp::MtLo:
	case IROp::MtHi:
	{
		IRReg hl = inst.op == IROp::MtLo ? IRREG_LO : IRREG_HI;
		regs_.MapWithExtra(inst, { { 'G', hl, 1, MIPSMap::NOINIT } });
		MR(regs_.R(hl), regs_.R(inst.src1));
		break;
	}

	case IROp::MfLo:
	case IROp::MfHi:
	{
		IRReg hl = inst.op == IROp::MfLo ? IRREG_LO : IRREG_HI;
		regs_.MapWithExtra(inst, { { 'G', hl, 1, MIPSMap::INIT } });
		MR(regs_.R(inst.dest), regs_.R(hl));
		break;
	}

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Div(IRInst inst) {
	CONDITIONAL_DISABLE(MULDIV);

	// IRInterpreter's C: divw/divwu + mullw/subf for the remainder, its branches for 0 and INT_MIN / -1 (undefined
	// for divw).
	if (inst.src1 == IRREG_LO || inst.src1 == IRREG_HI || inst.src2 == IRREG_LO || inst.src2 == IRREG_HI) {
		CompIR_Generic(inst);
		return;
	}
	regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 1, MIPSMap::NOINIT }, { 'G', IRREG_HI, 1, MIPSMap::NOINIT } });
	PPCReg n = regs_.R(inst.src1), d = regs_.R(inst.src2);
	PPCReg lo = regs_.R(IRREG_LO), hi = regs_.R(IRREG_HI);

	switch (inst.op) {
	case IROp::Div:
	{
		CMPI(d, 0);
		FixupBranch byZero = B_Cond(_BEQ);
		CMPI(d, 0xFFFF);  // -1
		FixupBranch normal1 = B_Cond(_BNE);
		LIS(SCRATCH1, 0x8000);
		CMP(n, SCRATCH1);
		FixupBranch normal2 = B_Cond(_BNE);
		LIS(lo, 0x8000);
		LI(hi, 0xFFFF);  // -1
		FixupBranch done1 = B();
		SetJumpTarget(normal1);
		SetJumpTarget(normal2);
		DIVW(SCRATCH1, n, d);
		MULLW(SCRATCH2, SCRATCH1, d);
		SUBF(hi, SCRATCH2, n);  // n - q * d
		MR(lo, SCRATCH1);
		FixupBranch done2 = B();
		SetJumpTarget(byZero);
		// lo = n < 0 ? 1 : -1 = -(2 * (n >> 31) + 1), hi = n.
		SRAWI(SCRATCH1, n, 31);
		ADD(SCRATCH1, SCRATCH1, SCRATCH1);
		ADDI(SCRATCH1, SCRATCH1, 1);
		NEG(lo, SCRATCH1);
		MR(hi, n);
		SetJumpTarget(done1);
		SetJumpTarget(done2);
		break;
	}

	case IROp::DivU:
	{
		CMPLI(d, 0);
		FixupBranch byZero = B_Cond(_BEQ);
		DIVWU(SCRATCH1, n, d);
		MULLW(SCRATCH2, SCRATCH1, d);
		SUBF(hi, SCRATCH2, n);
		MR(lo, SCRATCH1);
		FixupBranch done1 = B();
		SetJumpTarget(byZero);
		// lo = n <= 0xFFFF ? 0xFFFF : -1, hi = n.
		LI(SCRATCH1, 0);
		ORI(SCRATCH1, SCRATCH1, 0xFFFF);
		CMPL(n, SCRATCH1);
		FixupBranch small = B_Cond(_BLE);
		LI(SCRATCH1, 0xFFFF);  // -1
		SetJumpTarget(small);
		MR(lo, SCRATCH1);
		MR(hi, n);
		SetJumpTarget(done1);
		break;
	}

	default:
		INVALIDOP;
		break;
	}
}

void PpcIRJitBackend::CompIR_Mult(IRInst inst) {
	CONDITIONAL_DISABLE(MULDIV);

	switch (inst.op) {
	case IROp::Mult:
	case IROp::MultU:
	{
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 1, MIPSMap::NOINIT }, { 'G', IRREG_HI, 1, MIPSMap::NOINIT } });
		PPCReg a = regs_.R(inst.src1), b = regs_.R(inst.src2);
		// LO and HI never share a native reg with a source.
		if (inst.op == IROp::Mult)
			MULHW(regs_.R(IRREG_HI), a, b);
		else
			MULHWU(regs_.R(IRREG_HI), a, b);
		MULLW(regs_.R(IRREG_LO), a, b);
		break;
	}

	case IROp::Madd:
	case IROp::MaddU:
	case IROp::Msub:
	case IROp::MsubU:
	{
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 1, MIPSMap::DIRTY }, { 'G', IRREG_HI, 1, MIPSMap::DIRTY } });
		PPCReg a = regs_.R(inst.src1), b = regs_.R(inst.src2);
		PPCReg lo = regs_.R(IRREG_LO), hi = regs_.R(IRREG_HI);
		bool isSigned = inst.op == IROp::Madd || inst.op == IROp::Msub;
		MULLW(SCRATCH1, a, b);
		if (isSigned)
			MULHW(SCRATCH2, a, b);
		else
			MULHWU(SCRATCH2, a, b);
		if (inst.op == IROp::Madd || inst.op == IROp::MaddU) {
			ADDC(lo, lo, SCRATCH1);
			ADDE(hi, hi, SCRATCH2);
		} else {
			// subfc/subfe compute rB - rA.
			SUBFC(lo, SCRATCH1, lo);
			SUBFE(hi, SCRATCH2, hi);
		}
		break;
	}

	default:
		INVALIDOP;
		break;
	}
}

} // namespace MIPSComp

#endif
