#pragma once
// Trust in the DMA engine (WiiU/WiiUDmaTrust.cpp). Engine copies are used for real only after 300 copies in this boot
// matched a CPU copy; one mismatch turns the engine off for the boot (Cemu: views are not aliases of the arena, so it
// never verifies there).
#include <cstddef>

int WiiU_DmaTrust();             // > 0 trusted, 0 verifying, < 0 off
void WiiU_DmaVerified(bool ok);  // the result of one shadow check while verifying
// Shadow check: the engine copies src (PSP memory) into a heap buffer, compared with `expect` (the CPU copy's result).
bool WiiU_DmaShadowCheck(const void *src, const void *expect, size_t n);
