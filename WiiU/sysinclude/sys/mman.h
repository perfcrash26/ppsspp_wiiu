#pragma once
// Wii U stand-in: no mmap. Memory and JIT code go through WiiU/MemoryUtilWiiU.cpp and Common/MemArenaWiiU.cpp; this
// only lets code that includes <sys/mman.h> for the constants compile. Calls fail.
#include <stddef.h>
#include <sys/types.h>

#define PROT_NONE  0
#define PROT_READ  1
#define PROT_WRITE 2
#define PROT_EXEC  4
#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANON      0x20
#define MAP_ANONYMOUS MAP_ANON
#define MAP_NORESERVE 0x4000
#define MAP_FAILED ((void *)-1)

#ifdef __cplusplus
extern "C" {
#endif
static inline void *mmap(void *a, size_t n, int p, int f, int fd, off_t o) { (void)a; (void)n; (void)p; (void)f; (void)fd; (void)o; return MAP_FAILED; }
static inline int munmap(void *a, size_t n) { (void)a; (void)n; return -1; }
static inline int mprotect(void *a, size_t n, int p) { (void)a; (void)n; (void)p; return -1; }
#ifdef __cplusplus
}
#endif
