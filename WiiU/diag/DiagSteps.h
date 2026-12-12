#pragma once
// The diag runner's game steps (DiagSteps.cpp): boot, measure, frame hashes, save states, screenshots.
#include <string>

namespace diag {

void SetDataDir(const std::string &dir);
const std::string &DataDir();
std::string SdPath(const char *p);  // sd:/... -> fs:/vol/external01/...
void Result(const char *line);      // a result line: the log and results.txt in the data folder

int ParseCore(const char *name);  // jit | irjit | ir | interp
bool Boot(int core, const std::string &path);
void StopGame();
void Measure(double seconds, bool skipFirst, const char *label);
void MeasureV(int vblanks, const char *label);
void HashV(int vblanks, const char *label);
void HashOnVblank();  // emulator thread, every emulated vblank
void IRFuzz(int cases, const char *op);  // IR ops: interpreter vs the PowerPC back end (Core/MIPS/PPC/IrPpcFuzz.cpp)
void FuzzOnVblank();  // emulator thread, every emulated vblank
void State(const char *op, const char *name);
void Shot(const char *name, bool render = false);
void PrintConfig();
void GeDump(int frames);  // record the next <frames> GE frames as .ppdmp files (PSP/SYSTEM/DUMP)

}  // namespace diag
