#pragma once
// GX2 render thread. The main thread (core 1, which also runs the PSP CPU and its JIT) records its GX2 calls into a
// single-producer ring; a thread on core 2 owns GX2 (GX2Init runs there) and replays them. In God of War GX2 and its
// cache maintenance were ~16% of core 1 on the console with cores 0 and 2 idle.
//
// Include this after the gx2/ headers: it then redirects the GX2 state/draw/clear/copy/swap functions of the file to
// the wrappers below (pure CPU helpers such as GX2Init*Reg or GX2CalcSurfaceSizeAndAlignment stay direct). Rules:
// - structs a call reads at call time (textures, samplers, colour/depth buffers, register blocks, fetch shaders) are
//   copied into the record; shaders, buffers and context state are passed by pointer and must outlive the call: their
//   owners call gx2q::Sync() before freeing them (MEM1/MEM2/bucket frees are deferred through the ring by themselves);
// - calls with a result or a wait (GX2DrawDone, GX2WaitForFlip, GX2Init, GX2Shutdown, context setup) wait until the
//   render thread has run everything before them;
// - only the main thread records; any other thread (and the render thread itself) calls GX2 directly as before.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

#include <coreinit/thread.h>
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/display.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/texture.h>

// GX2 clears and surface copies draw with GX2's own shaders: they bump this so the draw path's binding dedup
// (ShaderManagerGX2::BindShaders) binds everything again (also bumped by thin3d's ApplyPipeline)
extern uint32_t g_wiiuThin3dBindGen;

extern "C" void GX2ExpandDepthBuffer(GX2DepthBuffer *depthBuffer);  // in gx2.rpl, not declared by wut


namespace gx2q {

// Starts the render thread on `core` (before GX2Init). Off when `enable` is false: everything then stays direct.
void Start(int core, bool enable);
void Stop();  // after GX2Shutdown
void SetProducer(OSThread *t);  // threaded GE: which thread records (the other one must be idle)
void ForgetThread(OSThread *t);  // before freeing a producer thread (GE worker at stopgame): drops its cached range
// the calling thread records (the queue runs and this is the producer). Fast check: by the stack
// pointer against the producer's stack range (inline: two compares) instead of OSGetCurrentThread twice per record
// (Recording/Reserve/Publish were 4.2% of the GE worker); only after the first 200000 calls compared both
// ways with no mismatch (until then, and on any mismatch, the thread check decides)
struct ProducerRange { uintptr_t lo, hi; };
extern const ProducerRange *volatile g_producerRange;
bool RecordingSlow();
inline bool Recording() {
	const ProducerRange *r = g_producerRange;
	if (!r)
		return RecordingSlow();
	uintptr_t sp;
	asm volatile("mr %0, 1" : "=r"(sp));
	return sp >= r->lo && sp < r->hi;
}
void *Reserve(size_t bytes, void (*run)(void *));
void Publish();
void Sync();  // returns once the render thread has run every call recorded so far
void Kick();  // producer: publish the records held back (Publish) (end of a draw flush)

// Frames: the main thread numbers the frames it records; the render thread marks a frame done once the GPU finished
// it (GX2DrawDone at its swap). The per-frame rings (vertex, index, uniform, upload) use the half FrameHalf() picks,
// so recording frame n+1 only has to wait for frame n-1.
uint32_t FrameHalf();
uint32_t NextFrame();             // main thread, at the swap: number of the frame just recorded
void MarkFrameDone(uint32_t f);   // render thread
void WaitFrameDone(uint32_t f);   // main thread

template <class F>
inline void Call(F &&f) {
	using L = typename std::decay<F>::type;
	static_assert(std::is_trivially_destructible<L>::value, "GX2 queue records hold plain data only");
	if (!Recording()) {
		f();
		return;
	}
	void *p = Reserve(sizeof(L), [](void *q) { (*(L *)q)(); });
	new (p) L(std::forward<F>(f));
	Publish();
}

template <class F>
inline void CallSync(F &&f) {
	if (!Recording()) {
		f();
		return;
	}
	Call(std::forward<F>(f));
	Sync();
}

// --- wrappers (same signatures as wut's) ---
inline void SetFetchShader(const GX2FetchShader *s) { GX2FetchShader c = *s; Call([c] { ::GX2SetFetchShader(&c); }); }
inline void SetVertexShader(const GX2VertexShader *s) { Call([s] { ::GX2SetVertexShader(s); }); }
inline void SetPixelShader(const GX2PixelShader *s) { Call([s] { ::GX2SetPixelShader(s); }); }
inline void SetVertexUniformBlock(uint32_t loc, uint32_t size, const void *data) { Call([=] { ::GX2SetVertexUniformBlock(loc, size, data); }); }
inline void SetPixelUniformBlock(uint32_t loc, uint32_t size, const void *data) { Call([=] { ::GX2SetPixelUniformBlock(loc, size, data); }); }
inline void SetAttribBuffer(uint32_t index, uint32_t size, uint32_t stride, const void *buffer) { Call([=] { ::GX2SetAttribBuffer(index, size, stride, buffer); }); }
inline void DrawEx(GX2PrimitiveMode mode, uint32_t count, uint32_t offset, uint32_t instances) { Call([=] { ::GX2DrawEx(mode, count, offset, instances); }); }
inline void DrawIndexedEx(GX2PrimitiveMode mode, uint32_t count, GX2IndexType type, const void *indices, uint32_t offset, uint32_t instances) {
	Call([=] { ::GX2DrawIndexedEx(mode, count, type, indices, offset, instances); });
}
inline void SetPixelTexture(const GX2Texture *t, uint32_t unit) { GX2Texture c = *t; Call([c, unit] { ::GX2SetPixelTexture(&c, unit); }); }
inline void SetPixelSampler(const GX2Sampler *s, uint32_t unit) { GX2Sampler c = *s; Call([c, unit] { ::GX2SetPixelSampler(&c, unit); }); }
inline void SetColorBuffer(const GX2ColorBuffer *b, GX2RenderTarget t) { GX2ColorBuffer c = *b; Call([c, t] { ::GX2SetColorBuffer(&c, t); }); }
inline void SetDepthBuffer(const GX2DepthBuffer *b) { GX2DepthBuffer c = *b; Call([c] { ::GX2SetDepthBuffer(&c); }); }
inline void SetViewport(float x, float y, float w, float h, float n, float f) { Call([=] { ::GX2SetViewport(x, y, w, h, n, f); }); }
inline void SetScissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) { Call([=] { ::GX2SetScissor(x, y, w, h); }); }
inline void SetColorControlReg(const GX2ColorControlReg *r) { GX2ColorControlReg c = *r; Call([c] { ::GX2SetColorControlReg(&c); }); }
inline void SetBlendControlReg(const GX2BlendControlReg *r) { GX2BlendControlReg c = *r; Call([c] { ::GX2SetBlendControlReg(&c); }); }
inline void SetDepthStencilControlReg(const GX2DepthStencilControlReg *r) { GX2DepthStencilControlReg c = *r; Call([c] { ::GX2SetDepthStencilControlReg(&c); }); }
inline void SetTargetChannelMasksReg(const GX2TargetChannelMaskReg *r) { GX2TargetChannelMaskReg c = *r; Call([c] { ::GX2SetTargetChannelMasksReg(&c); }); }
inline void SetStencilMask(uint8_t pm, uint8_t pw, uint8_t pr, uint8_t bm, uint8_t bw, uint8_t br) { Call([=] { ::GX2SetStencilMask(pm, pw, pr, bm, bw, br); }); }
inline void SetBlendConstantColor(float r, float g, float b, float a) { Call([=] { ::GX2SetBlendConstantColor(r, g, b, a); }); }
inline void SetCullOnlyControl(GX2FrontFace f, BOOL cf, BOOL cb) { Call([=] { ::GX2SetCullOnlyControl(f, cf, cb); }); }
inline void SetDepthOnlyControl(BOOL t, BOOL w, GX2CompareFunction fn) { Call([=] { ::GX2SetDepthOnlyControl(t, w, fn); }); }
inline void SetColorControl(GX2LogicOp op, uint8_t blend, BOOL multiwrite, BOOL colorWrite) { Call([=] { ::GX2SetColorControl(op, blend, multiwrite, colorWrite); }); }
inline void SetBlendControl(GX2RenderTarget t, GX2BlendMode cs, GX2BlendMode cd, GX2BlendCombineMode cc, BOOL useAlpha, GX2BlendMode as, GX2BlendMode ad, GX2BlendCombineMode ac) {
	Call([=] { ::GX2SetBlendControl(t, cs, cd, cc, useAlpha, as, ad, ac); });
}
inline void SetShaderMode(GX2ShaderMode m) { Call([m] { ::GX2SetShaderMode(m); }); }
inline void SetContextState(GX2ContextState *s) { Call([s] { ::GX2SetContextState(s); }); }
inline void SetupContextStateEx(GX2ContextState *s, BOOL unk) { CallSync([=] { ::GX2SetupContextStateEx(s, unk); }); }
inline void Invalidate(GX2InvalidateMode mode, void *ptr, uint32_t size) { Call([=] { ::GX2Invalidate(mode, ptr, size); }); }
inline void ClearColor(GX2ColorBuffer *b, float r, float g, float bl, float a) { g_wiiuThin3dBindGen++; GX2ColorBuffer c = *b; Call([c, r, g, bl, a]() mutable { ::GX2ClearColor(&c, r, g, bl, a); }); }
inline void ClearDepthStencilEx(GX2DepthBuffer *b, float d, uint8_t s, GX2ClearFlags f) { g_wiiuThin3dBindGen++; GX2DepthBuffer c = *b; Call([c, d, s, f]() mutable { ::GX2ClearDepthStencilEx(&c, d, s, f); }); }
inline void ClearBuffersEx(GX2ColorBuffer *cb, GX2DepthBuffer *db, float r, float g, float b, float a, float d, uint8_t s, GX2ClearFlags f) {
	g_wiiuThin3dBindGen++;
	GX2ColorBuffer c = *cb;
	GX2DepthBuffer z = *db;
	Call([c, z, r, g, b, a, d, s, f]() mutable { ::GX2ClearBuffersEx(&c, &z, r, g, b, a, d, s, f); });
}
inline void CopySurface(const GX2Surface *src, uint32_t sm, uint32_t ss, GX2Surface *dst, uint32_t dm, uint32_t ds) {
	g_wiiuThin3dBindGen++;
	GX2Surface a = *src, b = *dst;
	Call([a, sm, ss, b, dm, ds]() mutable { ::GX2CopySurface(&a, sm, ss, &b, dm, ds); });
}
inline void SetRasterizerClipControlEx(BOOL rasterizer, BOOL zClip, BOOL halfZ) { Call([=] { ::GX2SetRasterizerClipControlEx(rasterizer, zClip, halfZ); }); }
inline void ExpandDepthBuffer(GX2DepthBuffer *db) {
	// decompresses the depth buffer in place (HiZ/HTILE) so a surface copy or texture read sees real depth values
	GX2DepthBuffer z = *db;
	Call([z]() mutable { ::GX2ExpandDepthBuffer(&z); });
}
inline void CopySurfaceEx(const GX2Surface *src, uint32_t sm, uint32_t ss, GX2Surface *dst, uint32_t dm, uint32_t ds, uint32_t n, GX2Rect *rects, GX2Point *points) {
	g_wiiuThin3dBindGen++;
	if (n > 4) {  // not used with more; keep it correct anyway
		CallSync([=] { ::GX2CopySurfaceEx(src, sm, ss, dst, dm, ds, n, rects, points); });
		return;
	}
	struct { GX2Surface a, b; GX2Rect r[4]; GX2Point p[4]; } c;
	c.a = *src;
	c.b = *dst;
	memcpy(c.r, rects, n * sizeof(GX2Rect));
	memcpy(c.p, points, n * sizeof(GX2Point));
	Call([c, sm, ss, dm, ds, n]() mutable { ::GX2CopySurfaceEx(&c.a, sm, ss, &c.b, dm, ds, n, c.r, c.p); });
}
inline void CopyColorBufferToScanBuffer(const GX2ColorBuffer *b, GX2ScanTarget t) { GX2ColorBuffer c = *b; Call([c, t] { ::GX2CopyColorBufferToScanBuffer(&c, t); }); }
inline void SwapScanBuffers() { Call([] { ::GX2SwapScanBuffers(); }); }
inline void Flush() { Call([] { ::GX2Flush(); }); }
inline BOOL DrawDone() {
	if (!Recording())
		return ::GX2DrawDone();
	BOOL r = 0;
	BOOL *rp = &r;
	CallSync([rp] { *rp = ::GX2DrawDone(); });
	return r;
}
inline void WaitForFlip() { CallSync([] { ::GX2WaitForFlip(); }); }
inline void SetSwapInterval(uint32_t i) { Call([i] { ::GX2SetSwapInterval(i); }); }
inline void SetTVEnable(BOOL e) { Call([e] { ::GX2SetTVEnable(e); }); }
inline void SetDRCEnable(BOOL e) { Call([e] { ::GX2SetDRCEnable(e); }); }
inline void SetTVBuffer(void *b, uint32_t size, GX2TVRenderMode m, GX2SurfaceFormat f, GX2BufferingMode bm) { CallSync([=] { ::GX2SetTVBuffer(b, size, m, f, bm); }); }
inline void SetDRCBuffer(void *b, uint32_t size, GX2DrcRenderMode m, GX2SurfaceFormat f, GX2BufferingMode bm) { CallSync([=] { ::GX2SetDRCBuffer(b, size, m, f, bm); }); }
inline void Init(uint32_t *attribs) { CallSync([attribs] { ::GX2Init(attribs); }); }
inline void Shutdown() { CallSync([] { ::GX2Shutdown(); }); }

}  // namespace gx2q

#ifndef GX2Q_NO_MACROS
#define GX2SetFetchShader gx2q::SetFetchShader
#define GX2SetVertexShader gx2q::SetVertexShader
#define GX2SetPixelShader gx2q::SetPixelShader
#define GX2SetVertexUniformBlock gx2q::SetVertexUniformBlock
#define GX2SetPixelUniformBlock gx2q::SetPixelUniformBlock
#define GX2SetAttribBuffer gx2q::SetAttribBuffer
#define GX2DrawEx gx2q::DrawEx
#define GX2DrawIndexedEx gx2q::DrawIndexedEx
#define GX2SetPixelTexture gx2q::SetPixelTexture
#define GX2SetPixelSampler gx2q::SetPixelSampler
#define GX2SetColorBuffer gx2q::SetColorBuffer
#define GX2SetDepthBuffer gx2q::SetDepthBuffer
#define GX2SetViewport gx2q::SetViewport
#define GX2SetScissor gx2q::SetScissor
#define GX2SetColorControlReg gx2q::SetColorControlReg
#define GX2SetBlendControlReg gx2q::SetBlendControlReg
#define GX2SetDepthStencilControlReg gx2q::SetDepthStencilControlReg
#define GX2SetTargetChannelMasksReg gx2q::SetTargetChannelMasksReg
#define GX2SetStencilMask gx2q::SetStencilMask
#define GX2SetBlendConstantColor gx2q::SetBlendConstantColor
#define GX2SetCullOnlyControl gx2q::SetCullOnlyControl
#define GX2SetDepthOnlyControl gx2q::SetDepthOnlyControl
#define GX2SetColorControl gx2q::SetColorControl
#define GX2SetBlendControl gx2q::SetBlendControl
#define GX2SetShaderMode gx2q::SetShaderMode
#define GX2SetContextState gx2q::SetContextState
#define GX2SetupContextStateEx gx2q::SetupContextStateEx
#define GX2Invalidate gx2q::Invalidate
#define GX2ClearColor gx2q::ClearColor
#define GX2ClearDepthStencilEx gx2q::ClearDepthStencilEx
#define GX2ClearBuffersEx gx2q::ClearBuffersEx
#define GX2CopySurface gx2q::CopySurface
#define GX2CopySurfaceEx gx2q::CopySurfaceEx
#define GX2ExpandDepthBuffer gx2q::ExpandDepthBuffer
#define GX2SetRasterizerClipControlEx gx2q::SetRasterizerClipControlEx
#define GX2CopyColorBufferToScanBuffer gx2q::CopyColorBufferToScanBuffer
#define GX2SwapScanBuffers gx2q::SwapScanBuffers
#define GX2Flush gx2q::Flush
#define GX2DrawDone gx2q::DrawDone
#define GX2WaitForFlip gx2q::WaitForFlip
#define GX2SetSwapInterval gx2q::SetSwapInterval
#define GX2SetTVEnable gx2q::SetTVEnable
#define GX2SetDRCEnable gx2q::SetDRCEnable
#define GX2SetTVBuffer gx2q::SetTVBuffer
#define GX2SetDRCBuffer gx2q::SetDRCBuffer
#define GX2Init gx2q::Init
#define GX2Shutdown gx2q::Shutdown
#endif
