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

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

// The PowerPC emitter (Common/ppcEmitter, the Wii U recompiler's) against GNU as: each instruction the recompiler and
// the vertex JIT use, and the word powerpc-eabi-as assembles for it. Runs on any host (the emitter only writes words).

#include <cstdio>
#include <cstring>

#include "Common/ppcEmitter.h"
#include "UnitTest.h"

bool TestPpcEmitter() {
	using namespace PpcGen;

	u32 code[256]{};
	PPCXEmitter e((u8 *)code);

	e.ADDI(R3, R4, -42);
	e.ADDIS(R5, R6, 0x1234);
	e.ORI(R7, R8, 0xbeef);
	e.LWZ(R9, R10, 16);
	e.STW(R11, R1, -8);
	e.LWBRX(R12, R13, R14);
	e.STWBRX(R15, R16, R17);
	e.LHBRX(R18, R19, R20);
	e.STHBRX(R21, R22, R23);
	e.LBZ(R3, R4, 1);
	e.STB(R5, R6, 2);
	e.LHZ(R7, R8, 4);
	e.STH(R9, R10, 6);
	e.RLWINM(R3, R4, 16, 0, 31);
	e.RLWIMI(R5, R6, 8, 16, 23);
	e.SRAWI(R7, R8, 31);
	e.SLW(R9, R10, R11);
	e.ADD(R3, R4, R5);
	e.SUBF(R6, R7, R8);
	e.MULLW(R9, R10, R11);
	e.DIVW(R12, R13, R14);
	e.AND(R3, R4, R5);
	e.OR(R6, R7, R8);
	e.XOR(R9, R10, R11);
	e.NEG(R12, R13);
	e.EXTSB(R3, R4);
	e.EXTSH(R5, R6);
	e.CNTLZW(R7, R8);
	e.CMPI(R3, 100);
	e.CMPLI(R4, 200);
	e.CMP(R5, R6);
	e.MFLR(R0);
	e.MTLR(R0);
	e.MTCTR(R12);
	e.BCTRL();
	e.BLR();
	e.LFS(FPR1, R3, 8);
	e.LFD(FPR2, R4, 16);
	e.SFS(FPR3, R5, 24);
	e.FMR(FPR4, FPR5);
	e.FNEG(FPR6, FPR7);
	e.FCTIWZ(FPR8, FPR9);
	e.FADDS(FPR1, FPR2, FPR3);
	e.FMULS(FPR4, FPR5, FPR6);
	e.FMADDS(FPR7, FPR8, FPR9, FPR10);
	e.FCMPU(0, FPR11, FPR12);

	// powerpc-eabi-as -mregnames of the same instructions (addi 3,4,-42 ... fcmpu 0,11,12)
	static const u32 expected[] = {
		0x3864ffd6, 0x3ca61234, 0x6107beef, 0x812a0010, 0x9161fff8, 0x7d8d742c, 0x7df08d2c, 0x7e53a62c,
		0x7eb6bf2c, 0x88640001, 0x98a60002, 0xa0e80004, 0xb12a0006, 0x5483803e, 0x50c5442e, 0x7d07fe70,
		0x7d495830, 0x7c642a14, 0x7cc74050, 0x7d2a59d6, 0x7d8d73d6, 0x7c832838, 0x7ce64378, 0x7d495a78,
		0x7d8d00d0, 0x7c830774, 0x7cc50734, 0x7d070034, 0x2c030064, 0x280400c8, 0x7c053000, 0x7c0802a6,
		0x7c0803a6, 0x7d8903a6, 0x4e800421, 0x4e800020, 0xc0230008, 0xc8440010, 0xd0650018, 0xfc802890,
		0xfcc03850, 0xfd00481e, 0xec22182a, 0xec8501b2, 0xece8527a, 0xfc0b6000,
	};

	const ptrdiff_t len = (const u32 *)e.GetCodePointer() - code;
	EXPECT_EQ_INT(len, (int)ARRAY_SIZE(expected));
	// The emitter writes host-order words; the instruction stream is big-endian on the console.
	for (ptrdiff_t i = 0; i < len; ++i) {
		const u32 w = code[i];
		if (w != expected[i]) {
			printf("TestPpcEmitter: instruction %d: %08x, as gives %08x\n", (int)i, w, expected[i]);
			return false;
		}
	}
	return true;
}
