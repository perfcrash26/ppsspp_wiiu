#pragma once
// The diag log (DiagLog.c): stdout/stderr lines go to the OS console, over UDP and to ppsspp/log.txt on the SD card.
#ifdef __cplusplus
extern "C" {
#endif
void WiiU_LogInit(void);
void WiiU_LogDeinit(void);
// One line straight to UDP and the OS console, with no lock and no stdio: for the watchdog and crash reports, which
// must still speak when a stuck thread holds the log mutex or a stdio lock.
void WiiU_LogRaw(const char *text);
// The log mutex's owner while another thread holds it, else NULL.
void *WiiU_LogMutexOwner(void);
#ifdef __cplusplus
}
#endif
