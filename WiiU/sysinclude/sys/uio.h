#pragma once
// Wii U stand-in: struct iovec only (no readv/writev).
#include <stddef.h>
#ifndef WIIU_HAVE_IOVEC
#define WIIU_HAVE_IOVEC
struct iovec {
	void *iov_base;
	size_t iov_len;
};
#endif
