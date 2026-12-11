#pragma once
// No dynamic loading on the Wii U; enough of <dlfcn.h> for code that probes for optional libraries.
#ifdef __cplusplus
extern "C" {
#endif
static inline void *dlopen(const char *file, int mode) { (void)file; (void)mode; return 0; }
static inline int dlclose(void *handle) { (void)handle; return 0; }
static inline void *dlsym(void *handle, const char *name) { (void)handle; (void)name; return 0; }
static inline char *dlerror(void) { return 0; }
#define RTLD_LAZY 0x00001
#define RTLD_NOW 0x00002
#define RTLD_GLOBAL 0x00100
#define RTLD_LOCAL 0
#ifdef __cplusplus
}
#endif
