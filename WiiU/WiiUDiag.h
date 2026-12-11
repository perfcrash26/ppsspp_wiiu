#pragma once
// Test automation for Cemu and console runs, in diag builds only (CMake WIIU_DIAG=ON; WiiU/diag/). A diag build is the
// release code plus this: a log over UDP and to the SD card, a stats line every 5 s, and the diag runner, which runs
// the steps in diag.txt in the data folder (see WiiU/diag/DiagRunner.cpp). A release build has none of it.
#ifndef WIIU_DIAG
#define WIIU_DIAG 0
#endif

#if WIIU_DIAG
void WiiUDiag_Init();                       // first thing in main: the log
void WiiUDiag_Start(const char *dataDir);   // graphics up: stats line, diag.txt steps (if the file exists)
void WiiUDiag_Frame(int frame);             // main loop, after each frame
void WiiUDiag_Shutdown();                   // last thing before exit
#else
inline void WiiUDiag_Init() {}
inline void WiiUDiag_Start(const char *) {}
inline void WiiUDiag_Frame(int) {}
inline void WiiUDiag_Shutdown() {}
#endif
