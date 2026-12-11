#pragma once
// SD card reads and writes that target the OSMapMemory window (PSP memory) are bounced through a heap buffer
// (WiiU/WiiUFsGuard.cpp): IOSU reads the card by DMA, and a mapped-window address is not something to hand to it.
#ifdef __cplusplus
extern "C" {
#endif

void WiiU_GuardFsDma(void);  // wraps the fs: device's read and write; once, at start-up

#ifdef __cplusplus
}
#endif
