#pragma once
// The GQR setup both PowerPC vertex decoders use (VertexDecoderPPC.cpp: the JIT; VertexDecoderPPCNative.cpp: the
// native C++ decoder): paired-single quantized loads convert u8/s8/u16/s16 pairs to floats times 2^-scale.
#include "Common/CommonTypes.h"

namespace PpcVertexGqr {

// GQR numbers: load type/scale, store float
enum : u32 { GQ_FLOAT = 1, GQ_U8_7 = 2, GQ_S8_7 = 3, GQ_U16_15 = 4, GQ_S16_15 = 5, GQ_U16_0 = 6, GQ_S16_0 = 7 };
constexpr u32 Gqr(u32 type, u32 scale) { return (scale << 24) | (type << 16); }
constexpr u32 kGqr[8] = { 0, Gqr(0, 0), Gqr(4, 7), Gqr(6, 7), Gqr(5, 15), Gqr(7, 15), Gqr(5, 0), Gqr(7, 0) };
// user-mode aliases of GQR0-7 on Espresso (GQR0-7 at 912 are supervisor-only)
constexpr u32 kUgqr = 896;

}  // namespace PpcVertexGqr
