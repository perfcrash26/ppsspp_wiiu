#include "WiiU/WiiUCores.h"
#include "ppsspp_config.h"
#include <cstdio>
#include <cstring>
#if PPSSPP_ARCH(POWERPC)

#include "Common/Profiler/Profiler.h"
#include "Common/Serialize/Serializer.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSCodeUtils.h"
#include "Core/MIPS/MIPSInt.h"
#include "Core/MIPS/MIPSTables.h"

#include "PpcRegCache.h"
#include "ppcEmitter.h"
#include "PpcJit.h"

#include <malloc.h>
//#include <ppcintrinsics.h>

using namespace PpcGen;

extern volatile CoreState coreState;

namespace MIPSComp
{


void Jit::CompileDelaySlot(int flags)
{
	// preserve flag around the delay slot! Maybe this is not always necessary on ARM where 
	// we can (mostly) control whether we set the flag or not. Of course, if someone puts an slt in to the
	// delay slot, we're screwed.
	// The branch condition is in CR0 (nothing reads FLAGREG across a delay slot: only jr writes it, and a jr can't
	// be in a delay slot), so only CR0 needs keeping: delay-slot ops and C calls may change it.
	if (flags & DELAYSLOT_SAFE)
		MFCR(R19);

	js.inDelaySlot = true;
	MIPSOpcode op = Memory::Read_Instruction(js.compilerPC + 4);
	MIPSCompileOp(op, this);
	AddrCacheAfterOp(op);
	js.inDelaySlot = false;

	if (flags & DELAYSLOT_FLUSH)
		FlushAll();

	if (flags & DELAYSLOT_SAFE)
		MTCRF(0x80, R19);
}


void Jit::Compile(u32 em_address)
{
	PROFILE_THIS_SCOPE("jitc");
	if (GetSpaceLeft() < 0x10000 || blocks.IsFull())
	{
		ClearCache();
	}

	int block_num = blocks.AllocateBlock(em_address);
	JitBlock *b = blocks.GetBlock(block_num);
	ProtectMemoryPages(GetCodePtr(), 1, MEM_PROT_READ | MEM_PROT_WRITE);
	DoJit(em_address, b);
	ProtectMemoryPages(GetCodePtr(), 1, MEM_PROT_READ | MEM_PROT_EXEC);
	blocks.FinalizeBlock(block_num, jo.enableBlocklink);

	// Drat.  The VFPU hit an uneaten prefix at the end of a block.
	if (js.startDefaultPrefix && js.MayHavePrefix())
	{
		printf("jit: uneaten VFPU prefix at the end of the block at %08x: from now on every block starts in unknown-prefix mode\n", em_address);
		js.startDefaultPrefix = false;
		// Our assumptions are all wrong so it's clean-slate time.
		ClearCache();

		// Let's try that one more time.  We won't get back here because we toggled the value.
		Compile(em_address);
	}
}

bool Jit::DescribeCodePtr(const u8 *ptr, std::string &name)
{
	// TODO: Not used by anything yet.
	return false;
}

// A short checked entry is cmpwi DCNTREG,0; blt- stub. Every exit sets CR0 from DCNTREG just before its branch
// (WriteDownCount: addic. / subf. / cmpwi), so linked exits can skip the cmpwi.
const u8 *Jit::LinkTarget(const u8 *checkedEntry) {
	const u32 blt = *(const u32 *)(checkedEntry + 4);
	if ((blt & 0xFFFF0003) == 0x41800000 && (s16)(blt & 0xFFFC) < 0)
		return checkedEntry + 4;
	return checkedEntry;
}

// byte-swapped float loads/stores through jitScratch (the emitter's versions use a static scratch word)
void Jit::LoadFloatSwap(PPCReg FRt, PPCReg Base, PPCReg offset) {
	const int at = offsetof(MIPSState, jitScratch) + 6 * 4;
	LWBRX(R6, Base, offset);
	STW(R6, CTXREG, at);
	LFS(FRt, CTXREG, at);
}

void Jit::SaveFloatSwap(PPCReg FRt, PPCReg Base, PPCReg offset) {
	const int at = offsetof(MIPSState, jitScratch) + 6 * 4;
	SFS(FRt, CTXREG, at);
	LWZ(R6, CTXREG, at);
	STWBRX(R6, Base, offset);
}

void Jit::MOVI2F(PPCReg dest, float imm, bool negate) {
	static_assert(offsetof(MIPSState, jitConst) + sizeof(MIPSState::jitConst) < 32768, "jitConst must be in reach of CTXREG");
	u32 bits;
	memcpy(&bits, &imm, 4);
	MIPSState *m = mips_;
	int slot = 0;
	while (slot < m->jitConstUsed && m->jitConst[slot] != bits)
		slot++;
	if (slot == m->jitConstUsed && slot < (int)ARRAY_SIZE(m->jitConst))
		m->jitConst[m->jitConstUsed++] = bits;
	if (slot >= m->jitConstUsed) {  // jitConst is full: the emitter's lis/ori-addressed pool
		PPCXEmitter::MOVI2F(dest, imm, negate);
		return;
	}
	LFS(dest, CTXREG, (unsigned short)(offsetof(MIPSState, jitConst) + 4 * slot));
	if (negate)
		FNEG(dest, dest);
}

void Jit::LinkBlock(u8 *exitPoint, const u8 *checkedEntry) {
	if (PlatformIsWXExclusive()) {
		ProtectMemoryPages(exitPoint, 32, MEM_PROT_READ | MEM_PROT_WRITE);
	}
	const u8 *target = LinkTarget(checkedEntry);
	PPCXEmitter emit(exitPoint);
	emit.B(target);
	emit.FlushIcache();
	if (PlatformIsWXExclusive()) {
		ProtectMemoryPages(exitPoint, 32, MEM_PROT_READ | MEM_PROT_EXEC);
	}
}

void Jit::UnlinkBlock(u8 *checkedEntry, u32 originalAddress) {
	if (PlatformIsWXExclusive()) {
		ProtectMemoryPages(checkedEntry, 16, MEM_PROT_READ | MEM_PROT_WRITE);
	}
	PPCXEmitter emit(checkedEntry);
	// Short entries (PpcAsm.cpp: cmpwi; blt- to the block's exit stub, which sets this PC): branch to that stub.
	const u32 blt = *(const u32 *)(checkedEntry + 4);
	if ((blt & 0xFFFF0003) == 0x41800000 && (s16)(blt & 0xFFFC) < 0) {
		// both words: exits linked past the cmpwi land on the second one
		const u8 *stub = checkedEntry + 4 + (s16)(blt & 0xFFFC);
		emit.B(stub);
		emit.B(stub);
		emit.FlushIcache();
		if (PlatformIsWXExclusive())
			ProtectMemoryPages(checkedEntry, 16, MEM_PROT_READ | MEM_PROT_EXEC);
		return;
	}
	emit.MOVI2R(R3, originalAddress);
	// (stored R0 before: an invalidated block sent the CPU to a garbage PC, e.g. after loading new code)
	emit.STW(R3, CTXREG, offsetof(MIPSState, pc));
	emit.B(dispatcher);
	emit.FlushIcache();
	if (PlatformIsWXExclusive()) {
		ProtectMemoryPages(checkedEntry, 16, MEM_PROT_READ | MEM_PROT_EXEC);
	}
}

void Jit::MovFromPC(PPCReg r) {
	LWZ(r, CTXREG, offsetof(MIPSState, pc));
}

void Jit::MovToPC(PPCReg r) {
	STW(r, CTXREG, offsetof(MIPSState, pc));
}

void Jit::SaveDowncount(PPCReg r) {
	STW(r, CTXREG, offsetof(MIPSState, downcount));
}

void Jit::RestoreDowncount(PPCReg r) {
	LWZ(r, CTXREG, offsetof(MIPSState, downcount));
}

static void ShowDownCount() {
	if (currentMIPS->downcount<0) {
		//ERROR_LOG(DYNA_REC, "MIPSState, downcount %08x", currentMIPS->downcount);
		Crash();
	}
}

void Jit::WriteDownCount(int offset)
{
	// don't know if the result is correct
	int theDowncount = js.downcountAmount + offset;
	if (jo.downcountInRegister && theDowncount >= -32767 && theDowncount <= 32768) {
		// addic. DCNTREG, DCNTREG, -n: the subtraction and the compare with 0 (CR0, signed) in one instruction
		// No store to mips->downcount: every way out to C (dispatcher, Comp_Generic, syscalls) saves DCNTREG first,
		// and the math helpers the JIT calls don't read it.
		Write32((13u << 26) | ((u32)DCNTREG << 21) | ((u32)DCNTREG << 16) | ((u32)(-theDowncount) & 0xFFFF));
		return;
	}
	if (jo.downcountInRegister) {		
		// DCNTREG = DCNTREG - theDowncount;
		MOVI2R(SREG, theDowncount);	
		SUBF(DCNTREG, SREG, DCNTREG, 1);
	} else {
		// DCNTREG = MIPSState->downcount - theDowncount;
		MOVI2R(SREG, theDowncount);	
		LWZ(DCNTREG, CTXREG, offsetof(MIPSState, downcount));
		SUBF(DCNTREG, SREG, DCNTREG, 1);
		STW(DCNTREG, CTXREG, offsetof(MIPSState, downcount));
	}

	//QuickCallFunction(ShowDownCount);

	CMPI(DCNTREG, 0);
}

void Jit::Comp_Generic(MIPSOpcode op) {
	// vf2h is Comp_Generic in the shared op table: compile it here (the helper's own fallback, with prefixes, lands in
	// this function again, so take only the case it handles)
	if (!js.HasUnknownPrefix() && js.HasNoPrefix() && !strcmp(MIPSGetName(op), "vf2h")) {
		CompVfpuHalfHelper(op, false);
		return;
	}
	FlushAll();

	// basic jit !!
	MIPSInterpretFunc func = MIPSGetInterpretFunc(op);
	if (func)
	{
		// Save mips PC and cycles
		SaveDowncount(DCNTREG);
		MOVI2R(SREG, js.compilerPC);
		MovToPC(SREG);
		gpr.StorePinned();

		// call interpreted function
		MOVI2R(R3, op.encoding);
#if PPSSPP_PLATFORM(WIIU)
		// R3 is expected to contain the address of the 4-byte MIPSOpcode struct ...
		ADDI(R1, R1, -8);
		STWU(R3, R1, 0);
		MR(R3, R1);
#endif
		QuickCallFunction((void *)func);
#if PPSSPP_PLATFORM(WIIU)
		ADDI(R1, R1, 8);
#endif

		// restore pc and cycles
		RestoreDowncount(DCNTREG);
		gpr.LoadPinned();
	}
	const MIPSInfo info = MIPSGetInfo(op);
	if ((info & IS_VFPU) != 0 && (info & VFPU_NO_PREFIX) == 0)
	{
		// If it does eat them, it'll happen in MIPSCompileOp().
		if ((info & OUT_EAT_PREFIX) == 0) {
			const char *name = MIPSGetName(op);
			if (!func || (info & OUT_VFPU_PREFIX) != 0 || !strncmp(name, "vpfx", 4)) {
				// sets the prefixes (or no interpreter): whatever they are now is unknown here
				js.PrefixUnknown();
			} else if (!strcmp(name, "mfv") || !strcmp(name, "vmfvc")) {
				// neither uses nor eats them: FlushAll stored the known state, which stays valid
			} else {
				// Every other interpreted VFPU op ends with EatPrefixes(): they are the defaults now, already in
				// MIPSState. Marking them unknown made every later VFPU op in the block fall back as well.
				js.prefixS = 0xE4;
				js.prefixT = 0xE4;
				js.prefixD = 0;
				js.prefixSFlag = PpcJitState::PREFIX_KNOWN;
				js.prefixTFlag = PpcJitState::PREFIX_KNOWN;
				js.prefixDFlag = PpcJitState::PREFIX_KNOWN;
			}
		}
	}
}
	
void Jit::EatInstruction(MIPSOpcode op) {
	MIPSInfo info = MIPSGetInfo(op);
	_dbg_assert_msg_(!(info & DELAYSLOT), "Never eat a branch op.");
	_dbg_assert_msg_(!js.inDelaySlot, "Never eat an instruction inside a delayslot.");

	js.compilerPC += 4;
	js.downcountAmount += MIPSGetInstructionCycleEstimate(op);
	js.eaten++;
	AddrCacheAfterOp(op);
}

void Jit::Comp_RunBlock(MIPSOpcode op) {
	// This shouldn't be necessary, the dispatcher should catch us before we get here.
	ERROR_LOG(Log::JIT,"Comp_RunBlock should never be reached!");
}

void Jit::Comp_ReplacementFunc(MIPSOpcode op)
{
	// Replacement functions aren't compiled yet (on this big-endian host function hashing finds none to replace):
	// run the original instruction, as the other JITs do for a disabled replacement.
	MIPSCompileOp(Memory::Read_Instruction(js.compilerPC, true), this);
}

void Jit::Comp_DoNothing(MIPSOpcode op) {

}


void Jit::FlushAll()
{
	gpr.FlushAll();
	fpr.FlushAll();
	FlushPrefixV();
}

void Jit::FlushPrefixV()
{
	if ((js.prefixSFlag & PpcJitState::PREFIX_DIRTY) != 0) {
		MOVI2R(SREG, js.prefixS);
		STW(SREG, CTXREG, offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_SPREFIX]));
		js.prefixSFlag = (PpcJitState::PrefixState) (js.prefixSFlag & ~PpcJitState::PREFIX_DIRTY);
	}

	if ((js.prefixTFlag & PpcJitState::PREFIX_DIRTY) != 0) {
		MOVI2R(SREG, js.prefixT);
		STW(SREG, CTXREG, offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_TPREFIX]));
		js.prefixTFlag = (PpcJitState::PrefixState) (js.prefixTFlag & ~PpcJitState::PREFIX_DIRTY);
	}

	if ((js.prefixDFlag & PpcJitState::PREFIX_DIRTY) != 0) {
		MOVI2R(SREG, js.prefixD);
		STW(SREG, CTXREG, offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_DPREFIX]));
		js.prefixDFlag = (PpcJitState::PrefixState) (js.prefixDFlag & ~PpcJitState::PREFIX_DIRTY);
	}
}

void Jit::ClearCache() {
	blocks.Clear();
	ClearCodeSpace(0);
	GenerateFixedCode();
}

void Jit::InvalidateCache() {
	blocks.Clear();
}

void Jit::InvalidateCacheAt(u32 em_address, int length) {
	blocks.InvalidateICache(em_address, length);
}

Jit::Jit(MIPSState *mips) : blocks(mips, this), gpr(mips, &jo),fpr(mips),mips_(mips)
{
	blocks.Init();
	gpr.SetEmitter(this);
	fpr.SetEmitter(this);
	gpr.SetPinned(8);
#if PPSSPP_PLATFORM(WIIU)
	// we only have a little less than 8MB RWX memory available in the HBL environment.
	AllocCodeSpace(1024 * 1024 * 7);
#else
	AllocCodeSpace(1024 * 1024 * 16);
#endif
	GenerateFixedCode();

	js.startDefaultPrefix = true;
}

void Jit::RunLoopUntil(u64 globalticks) {	
	PROFILE_THIS_SCOPE("jit");
#ifdef _XBOX
	// force stack alinement
	//_alloca(16*1024);
#endif
	
	// Run the compiled code
#if PPSSPP_PLATFORM(WIIU)
	WiiU_CodegenCheckExec("MIPS JIT");
#endif
	((void (*)())enterCode)();
}


// IDEA - could have a WriteDualExit that takes two destinations and two condition flags,
// and just have conditional that set PC "twice". This only works when we fall back to dispatcher
// though, as we need to have the SUBS flag set in the end. So with block linking in the mix,
// I don't think this gives us that much benefit.
void Jit::WriteExit(u32 destination, int exit_num)
{
	WriteDownCount(); 
	//If nobody has taken care of this yet (this can be removed when all branches are done)
	JitBlock *b = js.curBlock;
	b->exitAddress[exit_num] = destination;
	b->exitPtrs[exit_num] = GetWritableCodePtr();

	// Link opportunity!
	int block = blocks.GetBlockNumberFromStartAddress(destination);
	if (block >= 0 && jo.enableBlocklink) {
		// It exists! Joy of joy!
		B(LinkTarget(blocks.GetBlock(block)->checkedEntry));
		b->linkStatus[exit_num] = true;
	} else {
		MOVI2R(SREG, destination);
		B((const void *)dispatcherPCInR0);	
	}
}

void Jit::WriteExitDestInR(PPCReg Reg) 
{
	//Break();
	MovToPC(Reg);
	WriteDownCount();
	// TODO: shouldn't need an indirect branch here...
	B((const void *)dispatcher);
}

void Jit::WriteSyscallExit()
{
	WriteDownCount();
	B((const void *)dispatcherCheckCoreState);
}

MIPSOpcode Jit::GetOriginalOp(MIPSOpcode op) {
	JitBlockCache *bc = GetBlockCache();
	int block_num = bc->GetBlockNumberFromEmuHackOp(op, true);
	if (block_num >= 0) {
		return bc->GetOriginalFirstOp(block_num);
	} else {
		return op;
	}
}

}
#endif
