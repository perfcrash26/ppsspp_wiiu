#pragma once
// Correctly rounded sqrtf for the 750 / Espresso, which has frsqrte but no fsqrt (newlib's sqrtf is a bit-by-bit
// software loop there). Estimate + 3 Newton steps in double (>= 40 bits from a 5-bit estimate), round to float, then
// fix the last bit against the exact squares of the neighbouring midpoints (25-bit values, so the squares are exact in
// double; a float's square root is never exactly a midpoint). Zero, negative, NaN and inf take the libm path.
#include <cmath>
#include <cstdint>
#include <cstring>

static inline double PpcRsqrtEstimate(double x) {
#if defined(__powerpc__) || defined(__PPC__)
	double r;
	asm("frsqrte %0,%1" : "=f"(r) : "f"(x));
	return r;
#else
	// host test stand-in: about a 12-bit estimate
	double r = 1.0 / std::sqrt(x);
	uint64_t b;
	memcpy(&b, &r, 8);
	b &= ~((1ULL << 40) - 1);
	memcpy(&r, &b, 8);
	return r;
#endif
}

static inline float PpcSqrtf(float xf) {
	if (!(xf > 0.0f) || xf == INFINITY)
		return sqrtf(xf);
	double x = xf;
	double r = PpcRsqrtEstimate(x);
	double hx = 0.5 * x;
	r = r * (1.5 - hx * r * r);
	r = r * (1.5 - hx * r * r);
	r = r * (1.5 - hx * r * r);
	float s = (float)(x * r);
	uint32_t b;
	memcpy(&b, &s, 4);
	// half an ulp of s (s is normal: the root of any positive float is >= 2^-75)
	uint64_t hb = (uint64_t)((b >> 23) - 24 + 1023 - 127) << 52;
	double h;
	memcpy(&h, &hb, 8);
	// below a power of two the next float down is only h away, so its midpoint is s - h/2 (26 bits, square still exact)
	double up = (double)s + h, dn = (double)s - ((b & 0x7fffff) ? h : 0.5 * h);
	if (x > up * up)
		b++;
	else if (x < dn * dn)
		b--;
	memcpy(&s, &b, 4);
	return s;
}
