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
#include <cstring>

#include "Common/MemoryUtil.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/PPC/IrPpcJit.h"
#if PPSSPP_PLATFORM(WIIU)
#include "WiiU/WiiUCores.h"
#include "WiiU/WiiUMemArena.h"
#endif

namespace MIPSComp {

using namespace PpcGen;
using namespace PpcIRJitConstants;

// InvalidateBlock writes li/lis+ori, stw, b at a block's start.
static constexpr int MIN_BLOCK_NORMAL_LEN = 16;
// lis+ori, b: room for OverwriteExit's single b.
static constexpr int MIN_BLOCK_EXIT_LEN = 12;
static constexpr u32 CODE_SPACE_SIZE = 1024 * 1024 * 7;

static_assert(sizeof(IRInst) == 8 && offsetof(IRInst, constant) == 4, "IRInst layout");

PpcIRJitBackend::PpcIRJitBackend(JitOptions &jitopt, IRBlockCache &blocks)
	: IRNativeBackend(blocks), jo(jitopt), regs_(&jitopt) {
	regs_.Init(this);
	// Const exits branch straight to the target's checked entry. IRJit::InvalidateCacheAt calls InvalidateBlock, which
	// points a dead block's entry back at the dispatcher.
	jo.enableBlocklink = true;
	jo.useBackJump = false;
	jo.useStaticAlloc = false;
	jo.enablePointerify = false;
	jo.optimizeForInterpreter = false;

	// The PPC JIT's size: the codegen area is a little under 8 MB and the vertex JIT shares it.
	AllocCodeSpace(CODE_SPACE_SIZE);
}

PpcIRJitBackend::~PpcIRJitBackend() {
#if WIIU_DIAG
	FuzzRelease();
#endif
}

void PpcIRJit::RunLoopUntil(u64 globalticks) {
#if PPSSPP_PLATFORM(WIIU)
	WiiU_CodegenCheckExec("IR JIT");
#endif
	IRNativeJit::RunLoopUntil(globalticks);
}

void PpcIRJitBackend::BranchCond(u32 boBi, const u8 *target) {
	s32 d = (s32)((intptr_t)target - (intptr_t)GetCodePointer());
	_assert_msg_(d >= -32768 && d < 32768, "bc out of range");
	Write32((16u << 26) | boBi | ((u32)d & 0xFFFC));
}

u8 *PpcIRJitBackend::BcForward(u32 boBi) {
	u8 *at = GetWritableCodePtr();
	Write32((16u << 26) | boBi);
	return at;
}

void PpcIRJitBackend::SetBcTarget(u8 *bc) {
	s32 d = (s32)(GetWritableCodePtr() - bc);
	_assert_msg_(d >= -32768 && d < 32768, "bc out of range");
	*(u32 *)bc |= (u32)d & 0xFFFC;
}

void PpcIRJitBackend::FlushAll() {
	regs_.FlushAll();
}

void PpcIRJitBackend::AddImm(PPCReg dest, PPCReg src, u32 imm) {
	_dbg_assert_(src != R0);
	if ((s32)imm == (s16)imm) {
		ADDI(dest, src, (s16)imm);
		return;
	}
	ADDIS(dest, src, (s16)((imm + 0x8000) >> 16));
	if ((imm & 0xFFFF) != 0)
		ADDI(dest, dest, (s16)(imm & 0xFFFF));
}

void PpcIRJitBackend::GuestAddress(IRReg base, s32 offset) {
	const int mb = __builtin_clz((u32)Memory::MEMVIEW32_MASK);
	if (regs_.IsGPRImm(base)) {
		MOVI2R(SCRATCH1, (regs_.GetGPRImm(base) + (u32)offset) & (u32)Memory::MEMVIEW32_MASK);
		return;
	}
	PPCReg b = regs_.R(base);
	// Masked-base cache: (base & mask) + off instead of (base + off) & mask. They differ only when the sum wraps,
	// and then by exactly the window size, which the arena's mirror guard pages turn into the same physical byte
	// (|offset| < 32 KB here, the guard is a 128 KB page).
	if (maskCacheOn_ && offset >= -0x8000 && offset < 0x8000) {
		if (maskBase_ != (int)base) {
			RLWINM(REG_MASKEDBASE, b, 0, mb, 31);
			maskBase_ = (int)base;
		}
		ADDI(SCRATCH1, REG_MASKEDBASE, (s16)offset);
		return;
	}
	if (offset != 0) {
		AddImm(SCRATCH1, b, (u32)offset);
		RLWINM(SCRATCH1, SCRATCH1, 0, mb, 31);
	} else {
		RLWINM(SCRATCH1, b, 0, mb, 31);
	}
}

PPCReg PpcIRJitBackend::GuestAddressReg(IRReg base, s32 offset) {
	if (offset == 0 && maskCacheOn_ && !regs_.IsGPRImm(base)) {
		if (maskBase_ != (int)base) {
			RLWINM(REG_MASKEDBASE, regs_.R(base), 0, __builtin_clz((u32)Memory::MEMVIEW32_MASK), 31);
			maskBase_ = (int)base;
		}
		return REG_MASKEDBASE;
	}
	GuestAddress(base, offset);
	return SCRATCH1;
}

bool PpcIRJitBackend::IsMaskCacheOp(IROp op) {
	switch (op) {
	case IROp::Load8: case IROp::Load8Ext: case IROp::Load16: case IROp::Load16Ext: case IROp::Load32:
	case IROp::Store8: case IROp::Store16: case IROp::Store32:
	case IROp::LoadFloat: case IROp::StoreFloat: case IROp::LoadVec4: case IROp::StoreVec4:
		return true;
	default:
		return false;
	}
}

bool PpcIRJitBackend::WritesGPRDest(IROp op) {
	switch (op) {
	case IROp::Load8: case IROp::Load8Ext: case IROp::Load16: case IROp::Load16Ext: case IROp::Load32:
		return true;
	default:
		return false;
	}
}

void PpcIRJitBackend::SetLessThan(PPCReg dest, PPCReg a, PPCReg b, bool isSigned) {
	if (isSigned) {
		// Flipping the sign bits turns a signed compare into an unsigned one.
		XORIS(SCRATCH1, a, 0x8000);
		XORIS(SCRATCH2, b, 0x8000);
		a = SCRATCH1;
		b = SCRATCH2;
	}
	// CA = a >= b (unsigned); dest = CA - 1 = -(a < b).
	SUBFC(SCRATCH1, b, a);
	SUBFE(dest, dest, dest);
	NEG(dest, dest);
}

int PpcIRJitBackend::NextFScratchSlot() {
	static_assert(offsetof(MIPSState, jitFScratch) + sizeof(MIPSState::jitFScratch) < 32768, "jitFScratch out of reach");
	int slot = fscratchSlot_;
	fscratchSlot_ = (fscratchSlot_ + 1) % (int)(sizeof(MIPSState::jitFScratch) / sizeof(u32));
	return (int)offsetof(MIPSState, jitFScratch) + 4 * slot;
}

void PpcIRJitBackend::ORIS(PPCReg dest, PPCReg src, u16 imm) {
	Write32((25u << 26) | (src << 21) | (dest << 16) | imm);
}

void PpcIRJitBackend::ANDC(PPCReg dest, PPCReg src, PPCReg mask) {
	// andc dest, src, mask: dest = src & ~mask
	Write32((31u << 26) | (src << 21) | (dest << 16) | (mask << 11) | (60u << 1));
}
// The checked entry that linked exits branch to: the dispatcher's downcount check inline (out through the outer loop
// when it ran out). Fixed lengths (lis+ori), so the block's native offset, which its emuhack holds, is known up front.
// It doesn't re-check the emuhack in guest memory, as the dispatcher does: on the console that check cost more than
// linking saves, and code is never overwritten without an invalidate.
void PpcIRJitBackend::EmitCheckedEntry(int block_num, u32 startPC) {
	const u8 *toOuter = GetCodePointer();
	LIS(R3, startPC >> 16);
	ORI(R3, R3, startPC & 0xFFFF);
	B(outerLoopPCInR3_);

	SetBlockCheckedOffset(block_num, (int)GetOffset(GetCodePointer()));
	const u32 hack = MIPS_EMUHACK_OPCODE | (u32)(GetOffset(GetCodePointer()) + 2 * 4);
	CMPI(REG_DOWNCOUNT, 0);
	BranchCond((12u << 21) | (0u << 16), toOuter);  // blt
	_assert_((u32)GetOffset(GetCodePointer()) == (hack & MIPS_EMUHACK_VALUE_MASK));
}

bool PpcIRJitBackend::CompileBlock(IRBlockCache *irBlockCache, int block_num) {
	if (GetSpaceLeft() < 0x800)
		return false;

	IRBlock *block = irBlockCache->GetBlock(block_num);
	BeginWrite(std::min(GetSpaceLeft(), (size_t)block->GetNumIRInstructions() * 96 + 512));

	const u32 startPC = block->GetOriginalStart();
	bool wroteCheckedOffset = false;
	if (jo.enableBlocklink) {
		EmitCheckedEntry(block_num, startPC);
		wroteCheckedOffset = true;
	}

	const u8 *blockStart = GetCodePointer();
	block->SetNativeOffset((int)GetOffset(blockStart));
	compilingBlockNum_ = block_num;
	regs_.Start(irBlockCache, block_num);

	const IRInst *instructions = irBlockCache->GetBlockInstructionPtr(*block);
	maskCacheOn_ = WiiU_ArenaHasGuards();
	maskBase_ = -1;
	for (int i = 0; i < block->GetNumIRInstructions(); ++i) {
		regs_.SetIRIndex(i);
		const IRInst &cur = instructions[i];
		if (!IsMaskCacheOp(cur.op))
			maskBase_ = -1;
		CompileIRInst(cur);
		// After other ops too: one can set the cache on a path that a branch skips (Store32Conditional).
		if (!IsMaskCacheOp(cur.op) || (WritesGPRDest(cur.op) && (int)cur.dest == maskBase_))
			maskBase_ = -1;

		if (GetSpaceLeft() < 0x800) {
			EndWrite();
			compilingBlockNum_ = -1;
			return false;
		}
	}

	int len = (int)GetOffset(GetCodePointer()) - block->GetNativeOffset();
	if (len < MIN_BLOCK_NORMAL_LEN)
		ReserveCodeSpace(MIN_BLOCK_NORMAL_LEN - len);

	if (!wroteCheckedOffset) {
		// Always recorded: it's also the block's end for size calculations.
		SetBlockCheckedOffset(block_num, (int)GetOffset(GetCodePointer()));
	}

	FlushIcache();
	EndWrite();
	compilingBlockNum_ = -1;
	return true;
}

void PpcIRJitBackend::WriteConstExit(uint32_t pc) {
	int block_num = blocks_.GetBlockNumberFromStartAddress(pc);
	const IRNativeBlock *nativeBlock = GetNativeBlock(block_num);

	int exitStart = (int)GetOffset(GetCodePointer());
	if (block_num >= 0 && jo.enableBlocklink && nativeBlock && nativeBlock->checkedOffset != 0) {
		B(GetBasePtr() + nativeBlock->checkedOffset);
	} else {
		MOVI2R(R3, pc);
		B(dispatcherPCInR3_);
	}

	if (jo.enableBlocklink) {
		int len = (int)GetOffset(GetCodePointer()) - exitStart;
		if (len < MIN_BLOCK_EXIT_LEN) {
			ReserveCodeSpace(MIN_BLOCK_EXIT_LEN - len);
			len = MIN_BLOCK_EXIT_LEN;
		}
		AddLinkableExit(compilingBlockNum_, pc, exitStart, len);
	}
}

void PpcIRJitBackend::OverwriteExit(int srcOffset, int len, int block_num) {
	_dbg_assert_(len >= MIN_BLOCK_EXIT_LEN);

	const IRNativeBlock *nativeBlock = GetNativeBlock(block_num);
	if (nativeBlock) {
		u8 *writable = GetWritablePtrFromCodePtr(GetBasePtr()) + srcOffset;
		ProtectMemoryPages(writable, len, MEM_PROT_READ | MEM_PROT_WRITE);
		PPCXEmitter emitter(writable);
		emitter.B(GetBasePtr() + nativeBlock->checkedOffset);
		int bytesWritten = (int)(emitter.GetWritableCodePtr() - writable);
		if (bytesWritten < len)
			emitter.ReserveCodeSpace(len - bytesWritten);
		emitter.FlushIcache();
		ProtectMemoryPages(writable, len, MEM_PROT_READ | MEM_PROT_EXEC);
	}
}

// The per-op fallback. The inst goes as two words (PPC32 would split a u64 across r3/r4 anyway, and the arena may
// move, so no pointer). Returns 0 to go on, or a PC to leave the block at.
static u32 DoIRInstWords(u32 head, u32 constant) {
	IRInst inst[2]{};
	memcpy(&inst[0], &head, sizeof(head));
	inst[0].constant = constant;
	inst[1].op = IROp::ExitToConst;
	inst[1].constant = 0;
	return IRInterpret(currentMIPS, &inst[0]);
}

void PpcIRJitBackend::CompIR_Generic(IRInst inst) {
	u32 head;
	memcpy(&head, &inst, sizeof(head));

	maskBase_ = -1;  // the call clobbers REG_MASKEDBASE (volatile)
	FlushAll();
	MOVI2R(R3, head);
	MOVI2R(R4, inst.constant);
	// Syscalls, replacements etc. read and change the downcount: MIPSState's copy is current around the call.
	STW(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	SaveStaticRegisters();  // IRInterpret reads and writes MIPSState::r
	QuickCallFunction((void *)&DoIRInstWords);
	LoadStaticRegisters();
	LWZ(REG_DOWNCOUNT, REG_CTX, offsetof(MIPSState, downcount));
	// Only exits and barriers can leave the block (IRInterpret returns 0 for the rest).
	if ((GetIRMeta(inst.op)->flags & (IRFLAG_EXIT | IRFLAG_BARRIER)) != 0) {
		CMPLI(R3, 0);
		FixupBranch keepGoing = B_Cond(_BEQ);
		B(dispatcherPCInR3_);
		SetJumpTarget(keepGoing);
	}
}

void PpcIRJitBackend::CompIR_Interpret(IRInst inst) {
	// MIPSInterpretFunc takes a MIPSOpcode struct, passed by reference on PPC32: IRInterpret does that for us.
	CompIR_Generic(inst);
}

bool PpcIRJitBackend::DescribeCodePtr(const u8 *ptr, std::string &name) const {
	if (IRNativeBackend::DescribeCodePtr(ptr, name))
		return true;
	if (ptr == dispatcherPCInR3_) {
		name = "dispatcherPCInR3";
	} else if (ptr == outerLoopPCInR3_) {
		name = "outerLoopPCInR3";
	} else if (ptr == outerLoop_) {
		name = "outerLoop";
	} else if (ptr == dispatcherNoCheck_) {
		name = "dispatcherNoCheck";
	} else if (ptr == quitLoop_) {
		name = "quitLoop";
	} else if (ptr >= GetBasePtr() && ptr < GetBasePtr() + jitStartOffset_) {
		name = "fixedCode";
	} else {
		return false;
	}
	return true;
}

void PpcIRJitBackend::ClearAllBlocks() {
	// Poisons the rest and leaves the whole area executable (CodeBlock.h, Wii U).
	ClearCodeSpace(jitStartOffset_);
	EraseAllLinks(-1);
}

void PpcIRJitBackend::InvalidateBlock(IRBlockCache *irBlockCache, int block_num) {
	IRBlock *block = irBlockCache->GetBlock(block_num);
	int offset = block->GetNativeOffset();
	u8 *writable = GetWritablePtrFromCodePtr(GetBasePtr()) + offset;

	// Overwrite the block with a jump to compile it again.
	u32 pc = block->GetOriginalStart();
	if (pc != 0) {
		ProtectMemoryPages(writable, MIN_BLOCK_NORMAL_LEN, MEM_PROT_READ | MEM_PROT_WRITE);
		PPCXEmitter emitter(writable);
		emitter.MOVI2R(R3, pc);
		emitter.B(dispatcherPCInR3_);
		int bytesWritten = (int)(emitter.GetWritableCodePtr() - writable);
		if (bytesWritten < MIN_BLOCK_NORMAL_LEN)
			emitter.ReserveCodeSpace(MIN_BLOCK_NORMAL_LEN - bytesWritten);
		emitter.FlushIcache();
		ProtectMemoryPages(writable, MIN_BLOCK_NORMAL_LEN, MEM_PROT_READ | MEM_PROT_EXEC);
	}

	EraseAllLinks(block_num);
}

} // namespace MIPSComp

#endif
