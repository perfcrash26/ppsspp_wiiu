#pragma once
// Heaps (WiiU/WiiUHeaps.cpp). MEM2 is the default heap. MEM1 (32 MB) and the foreground bucket are claimed whole at
// start-up and turned into expanded heaps (for framebuffers and other GPU data). Frees of GPU memory wait until the
// GPU has finished the calls recorded so far (the render thread frees them after a frame's GX2DrawDone).
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void WiiU_MemoryInit(void);
void WiiU_MemoryRelease(void);
void *MEM2_alloc(unsigned int size, unsigned int align);
void MEM2_free(void *ptr);
void *MEM1_alloc(unsigned int size, unsigned int align);
void MEM1_free(void *ptr);
void *MEMBucket_alloc(unsigned int size, unsigned int align);
void MEMBucket_free(void *ptr);
uint32_t MEM2_avail(void);
uint32_t MEM1_avail(void);
uint32_t MEMBucket_avail(void);

// GPU memory freed with MEM1/MEM2/MEMBucket_free since the last call (render thread, after GX2DrawDone)
void WiiU_FreeDeferred(void);

#ifdef __cplusplus
}
#endif
