#pragma once
// GE block transfer copies on the Wii U (GeMem_Copy in GPU/GeMemHooks.h): OSBlockMove; big copies
// (16 KB and up) are split with the core-2 copy helper (WiiUCopy.cpp) copying the second half.
#include <stddef.h>

void WiiU_BlockCopy(void *dst, const void *src, size_t n);
