#pragma once
// Platform status lines (memory map, threads, shader compiles, the DMA engine check, exit): printed in diag builds
// (CMake WIIU_DIAG=ON, to the diag log), compiled out of a published build. The arguments are still type-checked there.
#include <stdio.h>

#ifndef WIIU_DIAG
#define WIIU_DIAG 0
#endif

#if WIIU_DIAG
#define WIIU_LOG(...) printf(__VA_ARGS__)
#else
#define WIIU_LOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
#endif
