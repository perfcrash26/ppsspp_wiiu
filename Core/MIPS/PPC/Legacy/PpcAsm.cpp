
#include "ppsspp_config.h"
#if PPSSPP_ARCH(POWERPC)

#include "Common/Serialize/Serializer.h"
#include "Common/MemoryUtil.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSCodeUtils.h"
#include "Core/MIPS/MIPSInt.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/JitCommon/JitCommon.h"

#include "PpcRegCache.h"
#include "ppcEmitter.h"
#include "PpcJit.h"

//#include <ppcintrinsics.h>

using namespace PpcGen;

extern volatile CoreState coreState;

namespace MIPSComp
{
static int dontLogBlocks = 20;
static int logBlocks = 40;

const u8 *Jit::DoJit(u32 em_address, JitBlock *b)
{
	js.cancel = false;
	js.blockStart = js.compilerPC = mips_->pc;
	js.downcountAmount = 0;
	js.curBlock = b;
	js.compiling = true;
	js.inDelaySlot = false;
	js.PrefixStart();

	// Out-of-line exit first (set the PC, leave through the outer loop), then the checked entry linked blocks
	// branch to: cmpwi + blt- back to it. The inline form was 7 instructions per block entry with an mtctr
	// (GTA on the console: ori 16%, mtctr 4% of JIT samples). UnlinkBlock points the entry at this exit too.
	const u8 *exitStub = GetCodePtr();
	MOVI2R(SREG, js.blockStart);
	B((const void *)outerLoopPCInR0);
	b->checkedEntry = (u8 *)GetCodePtr();
	CMPI(DCNTREG, 0);
	Write32(0x41800000 | ((u32)(exitStub - GetCodePtr()) & 0xfffc));  // blt- exitStub

	b->normalEntry = GetCodePtr();
	// TODO: this needs work
	MIPSAnalyst::AnalysisResults analysis; // = MIPSAnalyst::Analyze(em_address);

	gpr.Start(analysis);
	fpr.Start(analysis);
	AddrCacheReset();

	int numInstructions = 0;
	js.eaten = 0;
	int cycles = 0;
	int partialFlushOffset = 0;
	if (logBlocks > 0) logBlocks--;
	if (dontLogBlocks > 0) dontLogBlocks--;

// #define LOGASM
#ifdef LOGASM
	char temp[256];
#endif
	while (js.compiling)
	{
		gpr.SetCompilerPC(js.compilerPC);  // Let it know for log messages
		fpr.SetCompilerPC(js.compilerPC);
		MIPSOpcode inst = Memory::Read_Instruction(js.compilerPC);
		js.downcountAmount += MIPSGetInstructionCycleEstimate(inst);

		MIPSCompileOp(inst, this);
		AddrCacheAfterOp(inst);
	
		js.compilerPC += 4;
		numInstructions++;

		// a long run without branches could pass the end of the code area: end the block, as the other JITs do
		if (js.compiling && (GetSpaceLeft() < 0x800 || numInstructions >= JitBlockCache::MAX_BLOCK_INSTRUCTIONS)) {
			FlushAll();
			WriteExit(js.compilerPC, 0);  // a block ends at its first branch: no exit was written yet
			js.compiling = false;
		}
	}
#ifdef LOGASM
	if (logBlocks > 0 && dontLogBlocks == 0) {
		for (u32 cpc = em_address; cpc != js.compilerPC + 4; cpc += 4) {
			MIPSDisAsm(Memory::Read_Instruction(cpc), cpc, temp, true);
			INFO_LOG(Log::JIT,"M: %08x   %s", cpc, temp);
		}
	}
#endif

	b->codeSize = GetCodePtr() - b->normalEntry;

#if defined(LOGASM) && PPSSPP_PLATFORM(WIIU)
	if (logBlocks > 0 && dontLogBlocks == 0) {
		INFO_LOG(Log::JIT,"=============== ARM ===============");
		DisassemblePPC(b->normalEntry, GetCodePtr() - b->normalEntry);
	}
#endif	
	//DumpJit();

	AlignCode16();

	// Don't forget to zap the instruction cache!
	FlushIcache();

	b->originalSize = numInstructions + js.eaten;  // eaten ops (fused loads) are part of the block (invalidation)
	return b->normalEntry;
}

void Jit::DumpJit() {
#if defined(_XBOX) || PPSSPP_PLATFORM(WIIU)
#ifdef _XBOX
	const char* filename = "game:\\jit.bin";
#else
	const char* filename = "sd:/jit.bin";
#endif
	u32 len = (u32)GetCodePtr() - (u32)GetBasePtr();
	FILE * fd;
	fd = fopen(filename, "wb");
	fwrite(GetBasePtr(), len, 1, fd);
	fclose(fd);
#endif
}

void Jit::GenerateFixedCode() {
	ProtectMemoryPages(GetCodePtr(), 1, MEM_PROT_READ | MEM_PROT_WRITE);
	enterCode = AlignCode16();
	
	INFO_LOG(Log::JIT,"Base: %08x", (u32)Memory::base);
	INFO_LOG(Log::JIT,"enterCode: 0x%08x", (u32)enterCode);
	INFO_LOG(Log::JIT,"GetBasePtr: 0x%08x", (u32)GetBasePtr());

	Prologue();
	
	// Map fixed register
	MOVI2R(BASEREG,	(u32)Memory::base);
	MOVI2R(CTXREG,	(u32)mips_);
	MOVI2R(CODEREG, (u32)GetBasePtr());
	// pinned MIPS registers live in their PPC registers from here until the next way out to C
	gpr.EmitPinnedLoads(this);

	// Update downcount reg value from memory
	RestoreDowncount(DCNTREG);

	// SREG = mips->pc
	MovFromPC(SREG);

	// Keep current location, TODO rename it, outerLoopPCInR0 to outerLoopPCInR3 ?? 
	outerLoopPCInR0 = GetCodePtr();
	
	// mips->pc = SREG
	MovToPC(SREG);

	// Keep current location
	outerLoop = GetCodePtr();

	// Jit loop
	// {
		// Save downcount reg value to memory
		SaveDowncount(DCNTREG);
		// Call CoreTiming::Advance() => update donwcount (it can switch threads / run interrupts: MIPSState current)
		gpr.EmitPinnedStores(this);
		QuickCallFunction((void *)&CoreTiming::Advance);
		gpr.EmitPinnedLoads(this);
		// Update downcount reg value from memory
		RestoreDowncount(DCNTREG);

		// branch to skipToRealDispatch
		FixupBranch skipToRealDispatch = B(); //skip the sync and compare first time

		// Keep current location dispatcherCheckCoreState:
		dispatcherCheckCoreState = GetCodePtr();

		// The result of slice decrementation should be in flags if somebody jumped here
		// IMPORTANT - We jump on negative, not carry!!!
		// branch to bailCoreState: (jump if(what ??) negative )
		FixupBranch bailCoreState = BLT(); // BLT ???

		// SREG = coreState
		MOVI2R(SREG, (u32)&coreState);
		// Compare coreState and CORE_RUNNING
		LWZ(SREG, SREG); // SREG = *SREG
		CMPI(SREG, 0); // compare 0(CORE_RUNNING) and CR0

		// branch to badCoreState: (jump if coreState != CORE_RUNNING)
		FixupBranch badCoreState = BNE(); 

		// branch to skipToRealDispatch2:
		FixupBranch skipToRealDispatch2 = B(); //skip the sync and compare first time

		// Keep current location, TODO rename it, outerLoopPCInR0 to outerLoopPCInSREG ?? 
		dispatcherPCInR0 = GetCodePtr();

		// mips->pc = SREG
		MovToPC(SREG);

		// At this point : flags = EQ. Fine for the next check, no need to jump over it.
		// label dispatcher:
		dispatcher = GetCodePtr(); 

		// {
			// The result of slice decrementation should be in flags if somebody jumped here
			// IMPORTANT - We jump on negative, not carry!!!
			// label bail:
			// arm B_CC(CC_MI);
			FixupBranch bail = BLT();

			// label skipToRealDispatch:
			SetJumpTarget(skipToRealDispatch);

			// label skipToRealDispatch2:
			SetJumpTarget(skipToRealDispatch2);

			// Keep current location
			dispatcherNoCheck = GetCodePtr();
			
			// read op
			// R3 = mips->pc & Memory::MEMVIEW32_MASK
			LWZ(R3, CTXREG, offsetof(MIPSState, pc));
			// & Memory::MEMVIEW32_MASK (keep bits clz(mask)..31)
			RLWINM(R3, R3, 0, __builtin_clz((u32)Memory::MEMVIEW32_MASK), 31);

			// R3 = memory::base[r3];
			ADD(R3, BASEREG, R3);
			MOVI2R(R0, 0);
			LWBRX(R3, R3, R0);

			// R4 = R3 & MIPS_EMUHACK_VALUE_MASK
			RLWINM(R4, R3, 0, 8, 31);

			// R3 = R3 & MIPS_JITBLOCK_MASK (the sub-op too: only EMUOP_RUNBLOCK is a block, as MIPS_IS_RUNBLOCK)
			RLWINM(R3, R3, 0, 0, 7);

			// compare, op == MIPS_EMUHACK_OPCODE
			MOVI2R(SREG, MIPS_EMUHACK_OPCODE);
			CMPL(R3, SREG);

			// Branch if func block not found 
			FixupBranch notfound = BNE();

			// {
				// R3 = R4 +  GetBasePtr()
				ADD(R3, R4, CODEREG);
				
				MTCTR(R3);
				BCTR();
			// }

			// label notfound:
			SetJumpTarget(notfound);

			//Ok, no block, let's jit
			// Save downcount reg value to memory
			SaveDowncount(DCNTREG);

			// Exec JitAt => Compile block !
			QuickCallFunction((void *)&JitAt);
						
			// Update downcount reg value from memory
			RestoreDowncount(DCNTREG);
			
			// branch to dispatcherNoCheck:
			B(dispatcherNoCheck); // no point in special casing this
		// }

		// label bail:
		SetJumpTarget(bail);

		// label bailCoreState:
		SetJumpTarget(bailCoreState);

		// Compare coreState and CORE_RUNNING
		MOVI2R(SREG, (u32)&coreState);
		LWZ(SREG, SREG); // SREG = *SREG => SREG = coreState
		CMPLI(SREG, 0); // compare 0(CORE_RUNNING) and corestate

		BEQ(outerLoop);
	// }

	// badCoreState label:
	SetJumpTarget(badCoreState);

	// Keep current location
	breakpointBailout = GetCodePtr();

	// mips->downcount = DCNTREG
	SaveDowncount(DCNTREG);
	gpr.EmitPinnedStores(this);

	Epilogue();

	// Go back to caller
	BLR();

	// Don't forget to zap the instruction cache!
	FlushIcache();
	ProtectMemoryPages(GetCodePtr(), 1, MEM_PROT_READ | MEM_PROT_EXEC);
}

// Prologue / epilogue

/** save/load fpr in a static buffer ... **/
static double _fprTmp[32];

void Jit::Prologue() {
	// Save regs
#if PPSSPP_ARCH(32BIT)
	u32 regSize = 4;
#else
	u32 regSize = 8;
#endif
	u32 stackFrameSize = 0x1F0;

	// Write Prologue (setup stack frame etc ...)
	// Save Lr
	MFLR(R12);

	// Save gpr
	for(int i = 14; i < 32; i ++) {
#if PPSSPP_ARCH(32BIT)
		STW((PPCReg)i, R1, -((33 - i) * regSize));
#else
		STD((PPCReg)i, R1, -((33 - i) * regSize));
#endif
	}

	// Save r12
	STW(R12, R1, -regSize);
	// allocate stack
	STWU(R1, R1, -stackFrameSize);

	// load fpr buff
	MOVI2R(R5, (uintptr_t)&_fprTmp);

	// Save fpr
	for(int i = 14; i < 32; i ++) {
		SFD((PPCReg)i, R5, i * sizeof(double));
	}
}

void Jit::Epilogue() {		
#if PPSSPP_ARCH(32BIT)
	u32 regSize = 4;
#else
	u32 regSize = 8;
#endif
	u32 stackFrameSize = 0x1F0;

	//Break();

	// Write Epilogue (restore stack frame, return)
	// free stack
	ADDI(R1, R1, stackFrameSize);	
	// Restore gpr
	for(int i = 14; i < 32; i ++) {
#if PPSSPP_ARCH(32BIT)
		LWZ((PPCReg)i, R1, -((33 - i) * regSize));
#else
		LD((PPCReg)i, R1, -((33 - i) * regSize));
#endif
	}

	// recover r12 (LR saved register)
	LWZ (R12, R1, -regSize);

	// Restore Lr
	MTLR(R12);

	// load fpr buff
	MOVI2R(R5, (uintptr_t)&_fprTmp);

	// Load fpr
	for(int i = 14; i < 32; i ++) {
		LFD((PPCReg)i, R5, i * sizeof(double));
	}
}

}

#endif
