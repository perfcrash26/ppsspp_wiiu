#pragma once
// The diag runner's watchdog (DiagWatchdog.cpp): a time budget per step, crash reports, and (with "wdog 1") a
// heartbeat and a report when the emulated vblank count stops.
#include <coreinit/thread.h>

namespace diag {

void WatchdogStart(OSThread *emuThread);
void WatchdogStop();
void WatchdogBeats(bool on);
void StepBegin(const char *line, const char *cmd, const char *rest);  // sets the step's budget
void StepsDone();

}  // namespace diag
