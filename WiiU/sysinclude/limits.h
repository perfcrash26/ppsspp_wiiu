#pragma once
// Wii U: devkitPPC's <limits.h> leaves out the long long limits in C++ (Lua's luaconf.h needs LLONG_MAX).
#include_next <limits.h>
#ifndef LLONG_MAX
#define LLONG_MAX __LONG_LONG_MAX__
#endif
#ifndef LLONG_MIN
#define LLONG_MIN (-LLONG_MAX - 1LL)
#endif
#ifndef PATH_MAX
#define PATH_MAX 1024
#endif
#ifndef ULLONG_MAX
#define ULLONG_MAX (LLONG_MAX * 2ULL + 1ULL)
#endif
