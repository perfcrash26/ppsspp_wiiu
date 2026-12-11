// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// GPU-side vertex fetch: a flush whose vertex format the GPU can read gets a fetch shader for the
// PSP layout and its vertices straight from PSP memory (copied once into the vertex ring, DrawEngineGX2::PushRawVerts),
// instead of being decoded. DrawEngineGX2::Flush asks PlanGpuFetch.
#include <algorithm>
#include <cstring>

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GX2/DrawEngineGX2.h"
#include "Core/MemMap.h"
#include "WiiU/WiiUMemArena.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

GX2FetchShader *BuildFetchShader(const GX2AttribStream *streams, u32 count);  // DrawEngineGX2.cpp

// PSP vertex layout from the vertex type, as VertexDecoder::SetVertexType lays it out: each component aligned to its
// element size, the vertex to the largest. Only what GPU fetch handles: no weights, no morph, not through mode.
namespace {
struct PspLayout {
	int wt, nw, tc, col, nrm, pos;  // wt: weight type (3 float), nw: weight count
	u32 wtoff, tcoff, coloff, nrmoff, posoff, size;
};
const u8 kTcSize[4] = { 0, 1, 2, 4 }, kNrmSize[4] = { 0, 1, 2, 4 }, kPosSize[4] = { 0, 1, 2, 4 };
u32 AlignUp(u32 x, u32 a) { return a ? (x + a - 1) & ~(a - 1) : x; }
bool LayoutOf(u32 vt, PspLayout *L) {
	L->tc = vt & 3;
	L->col = (vt >> 2) & 7;
	L->nrm = (vt >> 5) & 3;
	L->pos = (vt >> 7) & 3;
	L->wt = (vt & GE_VTYPE_WEIGHT_MASK) >> GE_VTYPE_WEIGHT_SHIFT;
	L->nw = L->wt ? (int)((vt & GE_VTYPE_WEIGHTCOUNT_MASK) >> GE_VTYPE_WEIGHTCOUNT_SHIFT) + 1 : 0;
	u32 off = 0, biggest = 1;
	L->wtoff = 0;
	if (L->wt) {
		const u32 e = kTcSize[L->wt];  // 1, 2 or 4 bytes, like the texcoord sizes
		off += L->nw * e;
		biggest = std::max(biggest, e);
	}
	if (L->tc) {
		const u32 e = kTcSize[L->tc];
		off = AlignUp(off, e);
		L->tcoff = off;
		off += 2 * e;
		biggest = std::max(biggest, e);
	}
	if (L->col) {
		const u32 e = L->col == 7 ? 4 : 2;
		off = AlignUp(off, e);
		L->coloff = off;
		off += e;
		biggest = std::max(biggest, e);
	}
	if (L->nrm) {
		const u32 e = kNrmSize[L->nrm];
		off = AlignUp(off, e);
		L->nrmoff = off;
		off += 3 * e;
		biggest = std::max(biggest, e);
	}
	const u32 e = kPosSize[L->pos];
	if (!e)
		return false;
	off = AlignUp(off, e);
	L->posoff = off;
	off += 3 * e;
	biggest = std::max(biggest, e);
	L->size = AlignUp(off, biggest);
	return true;
}

}  // namespace

// The PSP attributes as GX2 streams: the PSP data is little-endian like the GPU, so no endian swap anywhere
GX2FetchShader *DrawEngineGX2::PspFetchShader(u32 vtype, u32 delta) {
	const u32 key = (vtype & 0xFFFFFF) | (delta << 24);
	GX2FetchShader *fs;
	if (pspFetchMap_.Get(key, &fs))
		return fs;
	PspLayout L;
	LayoutOf(vtype, &L);
	GX2AttribStream streams[7];
	int n = 0;
	auto add = [&](u32 loc, u32 off, GX2AttribFormat fmt, u32 mask) {
		GX2AttribStream &e = streams[n++];
		e.location = loc;
		e.buffer = 0;
		e.offset = off + delta;
		e.format = fmt;
		e.type = GX2_ATTRIB_INDEX_PER_VERTEX;
		e.aluDivisor = 0;
		e.mask = mask;
		e.endianSwap = GX2_ENDIAN_SWAP_NONE;
	};
	if (L.tc) {
		static const GX2AttribFormat tcf[4] = { GX2_ATTRIB_FORMAT_FLOAT_32_32, GX2_ATTRIB_FORMAT_UNORM_8_8,
			(GX2AttribFormat)GX2_ATTRIB_TYPE_16_16, GX2_ATTRIB_FORMAT_FLOAT_32_32 };
		add(LOC_TEXCOORD, L.tcoff, tcf[L.tc], GX2_COMP_SEL(_x, _y, _0, _1));
	}
	if (L.wt == 3) {
		// float weights, read as the decoder writes them (w1 = weights 0-3, w2 = 4-7, missing ones 0)
		static const GX2AttribFormat wf[5] = { GX2_ATTRIB_FORMAT_FLOAT_32, GX2_ATTRIB_FORMAT_FLOAT_32,
			GX2_ATTRIB_FORMAT_FLOAT_32_32, GX2_ATTRIB_FORMAT_FLOAT_32_32_32, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32 };
		static const u32 ws[5] = { GX2_COMP_SEL(_0, _0, _0, _0), GX2_COMP_SEL(_x, _0, _0, _0), GX2_COMP_SEL(_x, _y, _0, _0),
			GX2_COMP_SEL(_x, _y, _z, _0), GX2_COMP_SEL(_x, _y, _z, _w) };
		const int n1 = std::min(L.nw, 4), n2 = L.nw - n1;
		add(LOC_W1, L.wtoff, wf[n1], ws[n1]);
		if (n2 > 0)
			add(LOC_W2, L.wtoff + 16, wf[n2], ws[n2]);
	}
	if (L.col == 6) {
		// PSP 4444: R bits 0-3, G 4-7 (byte 0), B 8-11, A 12-15 (byte 1): the two bytes as UNORM 8_8, the vertex shader
		// splits the nibbles (Cemu's fetch shader decompiler traps on the 4_4 format)
		add(LOC_COLOR0, L.coloff, GX2_ATTRIB_FORMAT_UNORM_8_8, GX2_COMP_SEL(_x, _y, _0, _1));
	} else if (L.col)
		add(LOC_COLOR0, L.coloff, GX2_ATTRIB_FORMAT_UNORM_8_8_8_8, GX2_COMP_SEL(_x, _y, _z, _w));
	if (L.nrm) {
		static const GX2AttribFormat nf[4] = { GX2_ATTRIB_FORMAT_FLOAT_32_32_32, GX2_ATTRIB_FORMAT_SNORM_8_8_8_8,
			(GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_TYPE_16_16_16_16), GX2_ATTRIB_FORMAT_FLOAT_32_32_32 };
		add(LOC_NORMAL, L.nrmoff, nf[L.nrm], GX2_COMP_SEL(_x, _y, _z, _1));
	}
	add(LOC_POSITION, L.posoff, GX2_ATTRIB_FORMAT_FLOAT_32_32_32, GX2_COMP_SEL(_x, _y, _z, _1));
	fs = BuildFetchShader(streams, (u32)n);
	pspFetchMap_.Insert(key, fs);
	return fs;
}

// Decides whether this flush's vertices can be fetched by the GPU straight from PSP memory. If so, sets up what the
// decode would have (vertex offsets for the index translation, the decoded count) without decoding.
bool DrawEngineGX2::PlanGpuFetch(GpuFetchPlan *plan) {
	const u32 vt = lastVType_;
	PspLayout L;
	// float weights fetched too (GoW: ~1400 skinned flushes/frame were decoded on the worker)
	const u32 wtype = (vt & GE_VTYPE_WEIGHT_MASK) >> GE_VTYPE_WEIGHT_SHIFT;
	// Cemu: 5-8 weights (the second weight stream, LOC_W2) drew stretched geometry in GoW: at most 4 until found
	const int nweights = wtype ? (int)((vt & GE_VTYPE_WEIGHTCOUNT_MASK) >> GE_VTYPE_WEIGHTCOUNT_SHIFT) + 1 : 0;
	const bool weightsOk = !wtype || (wtype == 3 && nweights <= 4 && !applySkinInDecode_ && !dec_->skinInDecode);
	if ((vt & GE_VTYPE_THROUGH_MASK) || !weightsOk || (vt & GE_VTYPE_MORPHCOUNT_MASK)) {
		// through mode, weights (not float, or skinned in the decoder), morph
		return false;
	}
	// 4444 colours fetched too (GoW: most of the skinned flushes left after the float weights)
	if (!LayoutOf(vt, &L) || L.pos != 3 || !(L.col == 0 || L.col == 7 || L.col == 6) ||
	    L.size != (u32)dec_->VertexSize()) {
		// format (positions not float, 16-bit colours) or layout mismatch
		return false;
	}
	if (L.tc && gstate.getUVGenMode() != GE_TEXMAP_TEXTURE_COORDS && gstate.getUVGenMode() != GE_TEXMAP_UNKNOWN) {
		// UV generation modes the decoder doesn't prescale
		return false;
	}
	if (useDepthRaster_ || numDecodedVerts_ != 0 || decodeVertsCounter_ != 0) {
		return false;
	}
	const u32 size = L.size;
	const u8 *start = nullptr, *end = nullptr;
	for (int i = 0; i < numDrawVerts_; i++) {
		const DeferredVerts &dv = drawVerts_[i];
		const u8 *a = (const u8 *)dv.verts + dv.indexLowerBound * size;
		const u8 *b = (const u8 *)dv.verts + (dv.indexUpperBound + 1) * size;
		if (!start || a < start)
			start = a;
		if (!end || b > end)
			end = b;
		if (L.tc && i > 0 && memcmp(&dv.uvScale, &drawVerts_[0].uvScale, sizeof(UVScale))) {
			// draws with different UV prescale in one flush
			return false;
		}
	}
	const u32 count = (u32)(end - start) / size;
	if ((u32)(end - start) % size || count > 65535 || count >= VERTEX_BUFFER_MAX) {
		return false;
	}
	for (int i = 0; i < numDrawVerts_; i++) {
		if (((const u8 *)drawVerts_[i].verts - start) % (int)size) {
			// draws not on one vertex grid
			return false;
		}
	}
	// the range must lie in one arena view (one contiguous MEM2 range): PushRawVerts copies it in one piece
	const u8 *arenaStart = WiiU_ArenaPointer(start);
	const u8 *arenaLast = WiiU_ArenaPointer(end - 1);
	if (!arenaStart || arenaLast != arenaStart + (end - start) - 1)
		return false;
	for (int i = 0; i < numDrawVerts_; i++)
		drawVertexOffsets_[i] = (int)(((const u8 *)drawVerts_[i].verts - start) / (int)size);
	numDecodedVerts_ = (int)count;
	decodeVertsCounter_ = numDrawVerts_;
	plan->stride = size;
	static const float kUvFactor[4] = { 0.0f, 255.0f / 128.0f, 65535.0f / 32768.0f, 1.0f };
	plan->uvFactor = L.tc ? kUvFactor[L.tc] : 0.0f;
	plan->uv = drawVerts_[0].uvScale;
	plan->col4444 = L.col == 6;
	// the raw PSP bytes copied into the vertex ring (the GPU draws a frame later, after the game may have rewritten them)
	const uintptr_t pushed = (uintptr_t)PushRawVerts(start, (size_t)(end - start));
	// a ring copy is 256-aligned; a slice of a block-transfer destination's copy is not: buffer aligned down, the
	// offset as the fetch delta
	plan->buffer = (void *)(pushed & ~(uintptr_t)255);
	plan->delta = (u32)(pushed & 255);
	plan->bytes = (u32)(end - start) + plan->delta;
	if (L.col)
		gstate_c.vertexFullAlpha = false;  // not scanned (the decoder checks every vertex's alpha); only a GPU-side hint
	return true;
}
