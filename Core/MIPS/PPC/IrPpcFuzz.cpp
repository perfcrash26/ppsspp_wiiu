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

// irfuzz (diag builds): one IR op at a time on random and edge inputs, through IRInterpret and through the native
// backend, compared bit for bit over the registers IR can write (r, f/v, temps, vfpuCtrl, lo, hi, fcr31, fpcond).
// Runs on the emulator thread (diag "irfuzz", from a vblank hook) with the IR JIT active; the MIPSState is saved
// before and restored after. Memory, exit and system ops are not in the list.

#include "ppsspp_config.h"
#if PPSSPP_ARCH(POWERPC) && WIIU_DIAG

#include <cstdio>
#include <cstring>
#include <vector>

#include "Core/Config.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/PPC/IrPpcJit.h"
#include "WiiU/WiiUMemArena.h"

namespace MIPSComp {

using namespace PpcGen;
using namespace PpcIRJitConstants;

const u8 *PpcIRJitBackend::FuzzCompile(const std::vector<IRInst> &insts) {
	if (GetSpaceLeft() < 0x4000)
		return nullptr;
	if (!fuzzBlocks_)
		fuzzBlocks_ = new IRBlockCache(true);
	fuzzBlocks_->Clear();
	const int bn = fuzzBlocks_->AllocateBlock(0x08800000, 4, insts);
	if (bn < 0 || !fuzzBlocks_->GetBlock(bn))
		return nullptr;

	BeginWrite(insts.size() * 128 + 1024);
	AlignCode16();
	const u8 *entry = GetCodePointer();
	// enterDispatcher's frame and fixed registers (IrPpcAsm.cpp)
	MFLR(R0);
	STW(R0, R1, 4);
	STWU(R1, R1, -FRAME_SIZE);
	for (int i = 14; i < 32; ++i)
		STW((PPCReg)i, R1, FRAME_GPR_SAVE + 4 * (i - 14));
	for (int i = 14; i < 32; ++i)
		SFD((PPCReg)i, R1, FRAME_FPR_SAVE + 8 * (i - 14));
	MOVI2R(REG_CTX, (u32)(uintptr_t)currentMIPS);
	MOVI2R(REG_MEMBASE, (u32)(uintptr_t)Memory::base);
	MOVI2R(REG_CODEBASE, (u32)(uintptr_t)GetBasePtr());
	LWZ(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	LoadStaticRegisters();  // as enterDispatcher

	compilingBlockNum_ = -1;
	regs_.Start(fuzzBlocks_, bn);
	// the block compile's masked-base cache rules (IrPpcJit.cpp), so memory ops are fuzzed in the form blocks use
	maskCacheOn_ = WiiU_ArenaHasGuards();
	maskBase_ = -1;
	for (size_t i = 0; i < insts.size(); ++i) {
		regs_.SetIRIndex((int)i);
		if (!IsMaskCacheOp(insts[i].op))
			maskBase_ = -1;
		CompileIRInst(insts[i]);
		if (!IsMaskCacheOp(insts[i].op) || (WritesGPRDest(insts[i].op) && (int)insts[i].dest == maskBase_))
			maskBase_ = -1;
	}
	FlushAll();
	SaveStaticRegisters();  // the harness compares MIPSState

	STW(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	for (int i = 14; i < 32; ++i)
		LWZ((PPCReg)i, R1, FRAME_GPR_SAVE + 4 * (i - 14));
	for (int i = 14; i < 32; ++i)
		LFD((PPCReg)i, R1, FRAME_FPR_SAVE + 8 * (i - 14));
	ADDI(R1, R1, FRAME_SIZE);
	LWZ(R0, R1, 4);
	MTLR(R0);
	BLR();
	FlushIcache();
	EndWrite();
	return entry;
}

void PpcIRJitBackend::FuzzRelease() {
	delete fuzzBlocks_;
	fuzzBlocks_ = nullptr;
}

}  // namespace MIPSComp

namespace {

using namespace MIPSComp;

// The register words IR ops write: r[32], f/v[160], t[16], vfpuCtrl[16], vt[16], pc, lo, hi, fcr31, fpcond, ...,
// llBit (IRREG_LLBIT). The words between fpcond and llBit (nextPC, downcount, inDelaySlot) don't change.
const size_t kBeg = offsetof(MIPSState, r);
const size_t kEnd = offsetof(MIPSState, llBit) + 4;
const size_t kWords = (kEnd - kBeg) / 4;
static_assert(offsetof(MIPSState, llBit) == IRREG_LLBIT * 4, "IRREG_LLBIT");

// Memory ops: the base register points into this guest window (saved before each case, compared, restored).
const u32 kMemBase = 0x08800100;
const u32 kMemSize = 0x80;

bool IsMemOp(IROp op) {
	switch (op) {
	case IROp::Load32Linked: case IROp::Load32Left: case IROp::Load32Right:
	case IROp::Store32Left: case IROp::Store32Right: case IROp::Store32Conditional:
		return true;
	default:
		return false;
	}
}

// a batch of ops first, then the ops native before it, then fallback ops (the interpreter on both sides: a self-check).
const char *const kDefaultOps[] = {
	"Div", "DivU", "Vec4Init", "Vec4Shuffle", "FRecip", "FpCondFromReg", "FSqrt", "FSin", "FCos", "FRSqrt", "FAsin",
	"Add", "Sub", "Neg", "Not", "And", "Or", "Xor", "AddConst", "SubConst", "AndConst", "OrConst", "XorConst",
	"Shl", "Shr", "Sar", "Ror", "ShlImm", "ShrImm", "SarImm", "RorImm", "Slt", "SltConst", "SltU", "SltUConst",
	"Clz", "MovZ", "MovNZ", "Max", "Min", "BSwap16", "BSwap32", "Mult", "MultU", "Madd", "MaddU", "Msub", "MsubU",
	"MtLo", "MtHi", "MfLo", "MfHi", "Ext8to32", "Ext16to32", "ReverseBits", "Mov",
	"FAdd", "FSub", "FMul", "FDiv", "FMin", "FMax", "FMov", "FAbs", "FNeg", "FSign", "FCvtSW", "FCvtScaledSW",
	"FTrunc", "FCmp", "FCmovVfpuCC", "FCmpVfpuBit", "FCmpVfpuAggregate", "FpCondToReg", "FMovFromGPR", "FMovToGPR",
	"VfpuCtrlToReg", "FSat(0 - 1)", "FSat(-1 - 1)", "FCeil", "FFloor", "FRound", "FCvtWS", "FCvtScaledWS",
	"Vec4Blend", "Vec4Mov", "Vec4Add", "Vec4Sub", "Vec4Mul", "Vec4Div", "Vec4Scale", "Vec4Dot", "Vec4Neg", "Vec4Abs",
	"Vec2Unpack16To32", "Vec2Unpack16To31", "Vec4Unpack8To32", "Vec2Pack32To16", "Vec2Pack31To16", "Vec4Pack32To8",
	"Vec4Pack31To8", "Vec2ClampToZero", "Vec4ClampToZero", "Vec4DuplicateUpperBitsAndShift1",
	"FpCtrlFromReg", "FpCtrlToReg", "SetCtrlVFPU", "SetCtrlVFPUReg", "SetCtrlVFPUFReg",
	"Load32Linked", "Load32Left", "Load32Right", "Store32Left", "Store32Right", "Store32Conditional",
};

const u32 kFloatEdges[] = {
	0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007FFFFF, 0x807FFFFF, 0x00800000, 0x80800000, 0x3F800000,
	0xBF800000, 0x3F000000, 0xBF000000, 0x3FC00000, 0xBFC00000, 0x40200000, 0xC0200000, 0x40600000, 0x4B000000,
	0x4B000001, 0x4AFFFFFF, 0x4EFFFFFF, 0x4F000000, 0xCF000000, 0xCF000001, 0x7F7FFFFF, 0xFF7FFFFF, 0x7F800000,
	0xFF800000, 0x7FC00000, 0xFFC00000, 0x7FFFFFFF, 0x7F800001, 0xFF800001, 0x7FBFFFFF, 0x40490FDB, 0x3F7FFFFF,
	0x3F800001, 0x33800000, 0x5F000000, 0x3E800000,
};
const u32 kIntEdges[] = {
	0, 1, 2, 3, 0xFFFFFFFF, 0xFFFFFFFE, 0x80000000, 0x7FFFFFFF, 0x80000001, 0xFFFF, 0x10000, 0x8000, 0xFF, 0x100,
	0xFFFF8000, 0x7FFF,
};

u32 g_rng = 0x2545F491;
u32 Rand() {
	g_rng ^= g_rng << 13;
	g_rng ^= g_rng >> 17;
	g_rng ^= g_rng << 5;
	return g_rng;
}

u32 FloatInput() {
	const u32 k = Rand() % 10;
	if (k < 4)
		return kFloatEdges[Rand() % (sizeof(kFloatEdges) / 4)];
	if (k < 7)
		return Rand();
	// an ordinary float: exponent 100..154, either sign
	return (Rand() & 0x807FFFFF) | ((100 + Rand() % 55) << 23);
}

u32 IntInput() {
	const u32 k = Rand() % 4;
	if (k == 0)
		return kIntEdges[Rand() % (sizeof(kIntEdges) / 4)];
	if (k == 1)
		return Rand() % 64;
	return Rand();
}

bool IsSNaN(u32 v) {
	return (v & 0x7F800000) == 0x7F800000 && (v & 0x007FFFFF) != 0 && (v & 0x00400000) == 0;
}

const IRMeta *FindOp(const char *name) {
	for (int i = 0; i < 256; ++i) {
		const IRMeta *m = GetIRMeta((IROp)i);
		if (m && !strcmp(m->name, name))
			return m;
	}
	return nullptr;
}

int FPRParam(int lanes) {
	if (Rand() % 4 == 0)
		return (int)(Rand() % (32 / lanes)) * lanes;
	return 32 + (int)(Rand() % (128 / lanes)) * lanes;
}

// One operand set for the op; false if the op has an operand kind irfuzz doesn't generate.
bool MakeInst(const IRMeta *m, IRInst &inst) {
	inst = {};
	inst.op = m->op;
	u8 *slots[3] = { &inst.dest, &inst.src1, &inst.src2 };
	for (int k = 0; k < 4 && m->types[k]; ++k) {
		const char t = m->types[k];
		u8 v = 0;
		switch (t) {
		case '_': break;
		case 'G': v = (u8)(1 + Rand() % 31); break;
		case 'F': v = (u8)FPRParam(1); break;
		case '2': v = (u8)FPRParam(2); break;
		case 'V': v = (u8)FPRParam(4); break;
		case 'I': v = (u8)(Rand() & 0xFF); break;
		case 'm': v = (u8)(Rand() % 8); break;
		case 'T': v = (u8)(Rand() % 16); break;
		case 'v': v = (u8)(Rand() % 7); break;
		case 's': v = (u8)(Rand() & 0xFF); break;
		case 'C': inst.constant = IntInput(); continue;
		case 'c': inst.constant = Rand() & 0xF; continue;
		default: return false;
		}
		if (k < 3)
			*slots[k] = v;
	}
	// a third of the sources overlap dest (same register, or a lane of a dest vector / of a source vector)
	auto lanesOf = [](char t) { return t == 'F' ? 1 : t == '2' ? 2 : t == 'V' ? 4 : t == 'G' ? 1 : 0; };
	const char td = m->types[0];
	for (int k = 1; k < 3 && m->types[k] && lanesOf(td) && lanesOf(m->types[k]) && Rand() % 3 == 0; ++k) {
		const char ts = m->types[k];
		if ((td == 'G') != (ts == 'G'))
			continue;
		const int n = lanesOf(ts);
		int p = (int)inst.dest + (int)(Rand() % 7) - 3;
		p -= p % n;
		const int lo = ts == 'G' ? 1 : 0, hi = ts == 'G' ? 31 : 160 - n;
		if (p >= lo && p <= hi)
			*slots[k] = (u8)p;
	}
	if (IsMemOp(m->op))
		inst.constant = Rand() & 0x1F;  // small offset off the window base (Randomize puts the base in src1)
	// the frontend's shift immediates are MIPS sa fields (0-31)
	switch (m->op) {
	case IROp::ShlImm: case IROp::ShrImm: case IROp::SarImm: case IROp::RorImm:
		inst.src2 &= 31;
		break;
	default:
		break;
	}
	return true;
}

void SourceLanes(const IRMeta *m, const IRInst &inst, std::vector<int> &lanes) {
	lanes.clear();
	const u8 params[3] = { inst.dest, inst.src1, inst.src2 };
	for (int k = 0; k < 3 && m->types[k]; ++k) {
		const int n = m->types[k] == 'F' ? 1 : m->types[k] == '2' ? 2 : m->types[k] == 'V' ? 4 : 0;
		if (k == 0 && !(m->flags & IRFLAG_SRC3DST))
			continue;
		for (int i = 0; i < n; ++i)
			lanes.push_back(32 + params[k] + i);  // word index of f[param + i] from r[0]
	}
}

void Randomize(u32 *w) {
	for (int i = 1; i < 32; ++i)
		w[i] = IntInput();
	for (int i = 32; i < 192; ++i)
		w[i] = FloatInput();
	for (int i = 192; i < 208; ++i)
		w[i] = IntInput();
	w[IRREG_LO] = IntInput();
	w[IRREG_HI] = IntInput();
	w[IRREG_FPCOND] = Rand() & 1;
	w[IRREG_LLBIT] = Rand() & 1;
	w[IRREG_FCR31] = Rand() & 0x0181FFFF;  // FCvtWS rounds by its low 2 bits
}

}  // namespace

// diag "irfuzz [cases per op] [op|all]": prints one line per op and up to two mismatches each.
void WiiU_IRFuzz(int cases, const char *only) {
	if (!MIPSComp::jit || g_Config.iCpuCore != (int)CPUCore::JIT_IR) {
		printf("irfuzz: the IR JIT is not running\n");
		return;
	}
	PpcIRJitBackend &be = static_cast<PpcIRJit *>(MIPSComp::jit)->Backend();
	MIPSState *mips = currentMIPS;
	u8 *base = (u8 *)mips + kBeg;
	std::vector<u32> saved(kWords), start(kWords), want(kWords);
	memcpy(saved.data(), base, kEnd - kBeg);
	// the guest window memory ops use, restored at the end
	static u8 memSaved[kMemSize], memStart[kMemSize], memWant[kMemSize];
	memcpy(memSaved, Memory::GetPointerUnchecked(kMemBase), kMemSize);
	std::vector<int> lanes;
	int opsRun = 0, opsBad = 0;
	const int sets = 32;
	const int perSet = cases > sets ? cases / sets : 1;

	for (const char *name : kDefaultOps) {
		if (only && strcmp(only, "all") && strcmp(only, name))
			continue;
		const IRMeta *m = FindOp(name);
		if (!m) {
			printf("irfuzz: %s: no such op\n", name);
			continue;
		}
		int total = 0, bad = 0, badSnan = 0, badNan = 0, badX86 = 0, badDenorm = 0, shown = 0, shownNan = 0;
		bool skipped = false;
		for (int s = 0; s < sets && !skipped; ++s) {
			std::vector<IRInst> insts(2);
			if (!MakeInst(m, insts[0])) {
				skipped = true;
				break;
			}
			insts[1] = {};
			insts[1].op = IROp::ExitToConst;
			const u8 *fn = be.FuzzCompile(std::vector<IRInst>(1, insts[0]));
			if (!fn) {
				printf("irfuzz: %s: code space full\n", name);
				skipped = true;
				break;
			}
			SourceLanes(m, insts[0], lanes);
			const bool memOp = IsMemOp(m->op);
			u8 *win = memOp ? Memory::GetPointerWriteUnchecked(kMemBase) : nullptr;
			for (int c = 0; c < perSet; ++c) {
				memcpy(start.data(), saved.data(), kEnd - kBeg);
				Randomize(start.data());
				if (memOp) {
					start[insts[0].src1] = kMemBase + (Rand() & 0x1F);
					for (u32 i = 0; i < kMemSize; ++i)
						memStart[i] = (u8)Rand();
					memcpy(win, memStart, kMemSize);
				}
				memcpy(base, start.data(), kEnd - kBeg);
				IRInterpret(mips, insts.data());
				memcpy(want.data(), base, kEnd - kBeg);
				if (memOp) {
					memcpy(memWant, win, kMemSize);
					memcpy(win, memStart, kMemSize);
				}
				memcpy(base, start.data(), kEnd - kBeg);
				((void (*)())fn)();
				const u32 *got = (const u32 *)base;
				total++;
				int first = -1;
				for (size_t i = 0; i < kWords; ++i) {
					if (got[i] != want[i]) {
						first = (int)i;
						break;
					}
				}
				if (first < 0 && memOp && memcmp(win, memWant, kMemSize) != 0) {
					bad++;
					if (shown++ < 2) {
						char dis[96];
						DisassembleIR(dis, sizeof(dis), insts[0]);
						for (u32 i = 0; i < kMemSize; i += 4) {
							if (memcmp(win + i, memWant + i, 4)) {
								u32 w0, w1;
								memcpy(&w0, memWant + i, 4);
								memcpy(&w1, win + i, 4);
								printf("irfuzz:   %s: memory +%u want %08x got %08x | base %08x\n", dis, i, w0, w1,
								       start[insts[0].src1]);
								break;
							}
						}
					}
					continue;
				}
				if (first < 0)
					continue;
				bool snan = false;
				for (int l : lanes)
					snan = snan || IsSNaN(start[l]);
				if (snan) {
					badSnan++;
					continue;
				}
				// Every differing word NaN on both sides: payload / quiet bit / which input's NaN. Cemu runs JIT code in
				// its interpreter and the app's C in its recompiler, which differ there; the console decides.
				// Float -> int ops: their result is an int, so a NaN-looking word is not a NaN. Their only known Cemu
				// difference: the C's fctiwz of a value >= 2^31 runs as x86 cvttsd2si there (0x80000000) while the
				// JIT's fctiwz runs in Cemu's interpreter (0x7fffffff, the PPC saturation).
				const bool intResult = m->op == IROp::FCeil || m->op == IROp::FFloor || m->op == IROp::FRound ||
				                       m->op == IROp::FTrunc || m->op == IROp::FCvtWS || m->op == IROp::FCvtScaledWS;
				if (intResult) {
					bool x86Only = true;
					for (size_t i = (size_t)first; i < kWords && x86Only; ++i) {
						if (got[i] != want[i])
							x86Only = want[i] == 0x80000000 && got[i] == 0x7fffffff;
					}
					if (x86Only) {
						badX86++;
						continue;
					}
					// A denormal input: Cemu's recompiler flushes it in the C's fmuls, its interpreter doesn't; on the
					// console both follow FPSCR NI (same instructions).
					bool denormal = false;
					for (int l : lanes)
						denormal = denormal || ((start[l] & 0x7F800000) == 0 && (start[l] & 0x007FFFFF) != 0);
					if (denormal && m->op == IROp::FCvtScaledWS) {
						badDenorm++;
						continue;
					}
				}
				bool nanOnly = !intResult;
				for (size_t i = (size_t)first; i < kWords && nanOnly; ++i) {
					if (got[i] != want[i])
						nanOnly = (want[i] & 0x7F800000) == 0x7F800000 && (want[i] & 0x007FFFFF) &&
						          (got[i] & 0x7F800000) == 0x7F800000 && (got[i] & 0x007FFFFF);
				}
				if (nanOnly) {
					badNan++;
					if (shownNan++ < 1) {
						char dis[96];
						DisassembleIR(dis, sizeof(dis), insts[0]);
						printf("irfuzz:   %s: NaN only: word %d want %08x got %08x\n", dis, first, want[first], got[first]);
					}
					continue;
				}
				bad++;
				if (shown++ < 2) {
					char dis[96];
					DisassembleIR(dis, sizeof(dis), insts[0]);
					printf("irfuzz:   %s: word %d want %08x got %08x |", dis, first, want[first], got[first]);
					const u8 params[3] = { insts[0].dest, insts[0].src1, insts[0].src2 };
					for (int k = 1; k < 3 && m->types[k]; ++k) {
						const char t = m->types[k];
						if (t == 'G')
							printf(" src%d %08x", k, start[params[k]]);
						else if (t == 'F' || t == '2' || t == 'V')
							printf(" src%d %08x", k, start[32 + params[k]]);
					}
					printf(" const %08x\n", insts[0].constant);
				}
			}
		}
		memcpy(base, saved.data(), kEnd - kBeg);
		memcpy(Memory::GetPointerWriteUnchecked(kMemBase), memSaved, kMemSize);
		if (skipped) {
			printf("irfuzz: %s: skipped (operand kinds %s)\n", name, m->types);
			continue;
		}
		opsRun++;
		if (bad)
			opsBad++;
		printf("irfuzz: %s: %d cases, %d mismatches%s, %d NaN-only, %d with an SNaN input", name, total, bad,
		       bad ? " BAD" : "", badNan, badSnan);
		if (badX86)
			printf(", %d int-overflow (Cemu x86 cvttsd2si, see above)", badX86);
		if (badDenorm)
			printf(", %d denormal-input (Cemu recompiler flush)", badDenorm);
		printf("\n");
	}
	memcpy(base, saved.data(), kEnd - kBeg);
	memcpy(Memory::GetPointerWriteUnchecked(kMemBase), memSaved, kMemSize);
	printf("irfuzz: done: %d ops, %d with mismatches\n", opsRun, opsBad);
}

#endif
