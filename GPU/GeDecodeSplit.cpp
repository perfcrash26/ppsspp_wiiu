// Big flushes decoded on two threads (threaded GE, GPU/GeFrontend.cpp): DrawEngineCommon::DecodeVerts asks this first.
// - a share (Wii U: half; elsewhere PPSSPP_VDCPU percent, for ThreadSanitizer runs) of a big flush goes to
//   the emulator thread while it waits for the GE worker in Drain (GeFront::AssistStart); on the Wii U it decodes with
//   the vertex JIT on core 1 (~2x the worker's native decoder).
#include <algorithm>
#include <cstdlib>

#include "ppsspp_config.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GeFrontend.h"

// true: the flush's vertices are decoded (or as many as fit), as DecodeVerts would have
bool DrawEngineCommon::DecodeVertsSplit(const VertexDecoder *dec, u8 *dest) {
	const int numDrawVerts = numDrawVerts_;
	const int i = decodeVertsCounter_;
	const int stride = (int)dec->GetDecVtxFmt().stride;
	int numDecodedVerts = numDecodedVerts_;
	const GeWorkerPlatform::Config &cfg = GeFront::Config();
	const int cpuPct = cfg.splitPct, cpuMin = cfg.splitMin;
	{
		int total = 0;
		for (int k = i; k < numDrawVerts; k++) {
			const int c = drawVerts_[k].indexUpperBound - drawVerts_[k].indexLowerBound + 1;
			if (c + numDecodedVerts + total >= VERTEX_BUFFER_MAX)
				break;
			total += c;
		}
		// the emulator thread decodes its part with the JIT; with splitNeedsNative the worker's part must not use the C
		// steps (they keep per-decoder state)
		bool cpuOk = cpuPct > 0 && dec->jitted_ && total >= cpuMin && (!cfg.splitNeedsNative || dec->nativeOk_);
		// Both threads' decoders write gstate_c.vertexFullAlpha (JIT decoders AND their share into it, a handwritten one
		// assigns it): split, the result depended on who wrote last (TSan, GoW). The split decodes only formats whose
		// alpha it can check afterwards (no colour, or RGBA8) and recomputes the flag over the whole flush.
		const u8 c0fmt = dec->GetDecVtxFmt().c0fmt;
		if (cpuOk && c0fmt != DEC_NONE && c0fmt != DEC_U8_4)
			cpuOk = false;
		if (cpuOk) {
			const bool fullAlphaBefore = gstate_c.vertexFullAlpha;
			u8 *const flushDest = dest + numDecodedVerts * stride;
			struct Range { const u8 *src; u8 *dst; const UVScale *uv; int count; };
			struct CpuJob { const VertexDecoder *dec; Range r[MAX_DEFERRED_DRAW_VERTS]; int n; };
			static Range all[MAX_DEFERRED_DRAW_VERTS];
			static CpuJob cpuJob;
			const int vsize = dec->VertexSize();
			int nAll = 0, k = i;
			for (; k < numDrawVerts; k++) {
				const DeferredVerts &dv = drawVerts_[k];
				const int lo = dv.indexLowerBound, count = dv.indexUpperBound - lo + 1;
				if (count + numDecodedVerts >= VERTEX_BUFFER_MAX)
					break;
				drawVertexOffsets_[k] = numDecodedVerts - lo;
				all[nAll++] = { (const u8 *)dv.verts + lo * vsize, dest + numDecodedVerts * stride, &dv.uvScale, count };
				numDecodedVerts += count;
			}
			// vertices [a, b) of the flush as ranges
			auto slice = [&](int a, int b, Range *out) {
				int n = 0, pos = 0;
				for (int q = 0; q < nAll; q++) {
					const int lo = std::max(a, pos), hi = std::min(b, pos + all[q].count);
					if (hi > lo)
						out[n++] = { all[q].src + (lo - pos) * vsize, all[q].dst + (lo - pos) * stride, all[q].uv, hi - lo };
					pos += all[q].count;
				}
				return n;
			};
			int rest = total;  // [0, rest) for this thread
			bool cpuStarted = false;
			if (cpuOk) {
				const int cpuShare = (int)((int64_t)total * std::min(cpuPct, 100) / 100);
				cpuJob.dec = dec;
				cpuJob.n = slice(total - cpuShare, total, cpuJob.r);
				cpuStarted = cpuShare > 0 && GeFront::AssistStart([](void *p) {
					const CpuJob &j = *(const CpuJob *)p;
					for (int q = 0; q < j.n; q++)
						j.dec->DecodeVerts(j.r[q].dst, j.r[q].src, j.r[q].uv, j.r[q].count);
				}, &cpuJob);
				if (cpuStarted)
					rest = total - cpuShare;
			}
			static Range my[MAX_DEFERRED_DRAW_VERTS];
			const int nm = slice(0, rest, my);
			for (int q = 0; q < nm; q++)
				dec->DecodeVerts(my[q].dst, my[q].src, my[q].uv, my[q].count);
			if (cpuStarted)
				GeFront::AssistWait();
			if (cpuStarted) {
				bool full = fullAlphaBefore;
				if (c0fmt == DEC_U8_4) {
					const u8 *a = flushDest + dec->GetDecVtxFmt().c0off + 3;
					for (int v = 0; v < total && full; v++, a += stride)
						full = *a == 255;
				}
				gstate_c.vertexFullAlpha = full;
			}
			numDecodedVerts_ = numDecodedVerts;
			decodeVertsCounter_ = k;
			return true;
		}
	}
	return false;
}
