#include "WiiU/GX2GraphicsContext.h"

#include <algorithm>
#include <cstring>

#include "Common/GPU/thin3d.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/Profiler/Profiler.h"
#include <coreinit/cache.h>
#include <coreinit/time.h>
#include "WiiU/WiiUHeaps.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

bool GX2GraphicsContext::Init() {
	// 854x480 on every TV mode (PPSSPP scales the PSP's 480x272 into it)
	render_mode_ = { 854, 480, GX2_TV_RENDER_MODE_WIDE_480P };
	gx2q::Start(2, true);  // before GX2Init: GX2 then belongs to the render thread's core

	cmd_buffer_ = MEM2_alloc(0x400000, 0x40);
	u32 init_attributes[] = { GX2_INIT_CMD_BUF_BASE, (u32)(uintptr_t)cmd_buffer_, GX2_INIT_CMD_BUF_POOL_SIZE, 0x400000, GX2_INIT_ARGC, 0, GX2_INIT_ARGV, 0, GX2_INIT_END };
	GX2Init(init_attributes);

	u32 size = 0, tmp = 0;
	GX2CalcTVSize(render_mode_.mode, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE, &size, &tmp);
	tv_scan_buffer_ = MEMBucket_alloc(size, GX2_SCAN_BUFFER_ALIGNMENT);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU, tv_scan_buffer_, size);
	GX2SetTVBuffer(tv_scan_buffer_, size, render_mode_.mode, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE);

	GX2CalcDRCSize(GX2_DRC_RENDER_MODE_SINGLE, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE, &size, &tmp);
	drc_scan_buffer_ = MEMBucket_alloc(size, GX2_SCAN_BUFFER_ALIGNMENT);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU, drc_scan_buffer_, size);
	GX2SetDRCBuffer(drc_scan_buffer_, size, GX2_DRC_RENDER_MODE_SINGLE, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE);

	color_buffer_.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	color_buffer_.surface.width = render_mode_.width;
	color_buffer_.surface.height = render_mode_.height;
	color_buffer_.surface.depth = 1;
	color_buffer_.surface.mipLevels = 1;
	color_buffer_.surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
	color_buffer_.surface.use = GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV;
	color_buffer_.viewNumSlices = 1;
	GX2CalcSurfaceSizeAndAlignment(&color_buffer_.surface);
	GX2InitColorBufferRegs(&color_buffer_);
	color_buffer_.surface.image = MEM1_alloc(color_buffer_.surface.imageSize, color_buffer_.surface.alignment);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU, color_buffer_.surface.image, color_buffer_.surface.imageSize);

	depth_buffer_.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	depth_buffer_.surface.width = render_mode_.width;
	depth_buffer_.surface.height = render_mode_.height;
	depth_buffer_.surface.depth = 1;
	depth_buffer_.surface.mipLevels = 1;
	depth_buffer_.surface.format = GX2_SURFACE_FORMAT_FLOAT_D24_S8;
	depth_buffer_.surface.use = GX2_SURFACE_USE_DEPTH_BUFFER;
	depth_buffer_.viewNumSlices = 1;
	GX2CalcSurfaceSizeAndAlignment(&depth_buffer_.surface);
	depth_buffer_.depthClear = 1.0f;  // fast-cleared tiles read back as this (see thin3d_gx2 Clear)
	GX2InitDepthBufferRegs(&depth_buffer_);
	depth_buffer_.surface.image = MEM1_alloc(depth_buffer_.surface.imageSize, depth_buffer_.surface.alignment);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU, depth_buffer_.surface.image, depth_buffer_.surface.imageSize);

	ctx_state_ = (GX2ContextState *)MEM2_alloc(sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
	GX2SetupContextStateEx(ctx_state_, GX2_TRUE);
	GX2SetContextState(ctx_state_);
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
	GX2SetColorBuffer(&color_buffer_, GX2_RENDER_TARGET_0);
	GX2SetDepthBuffer(&depth_buffer_);
	GX2SetViewport(0.0f, 0.0f, color_buffer_.surface.width, color_buffer_.surface.height, 0.0f, 1.0f);
	GX2SetScissor(0, 0, color_buffer_.surface.width, color_buffer_.surface.height);
	GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
	GX2SetColorControl(GX2_LOGIC_OP_COPY, 0xFF, GX2_DISABLE, GX2_ENABLE);
	GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD, GX2_ENABLE, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD);
	GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, GX2_DISABLE, GX2_DISABLE);
	GX2ClearColor(&color_buffer_, 0.0f, 0.0f, 0.0f, 1.0f);
	Present();
	GX2SetTVEnable(GX2_ENABLE);
	GX2SetDRCEnable(GX2_ENABLE);
	GX2SetSwapInterval(1);

	draw_ = Draw::T3DCreateGX2Context(ctx_state_, &color_buffer_, &depth_buffer_, [this]() { Present(); });
	return draw_ != nullptr;
}

void GX2GraphicsContext::Shutdown() {
	if (!draw_)
		return;
	delete draw_;
	draw_ = nullptr;
	GX2ClearColor(&color_buffer_, 0.0f, 0.0f, 0.0f, 1.0f);
	Present();
	GX2DrawDone();
	GX2Shutdown();
	GX2SetTVEnable(GX2_DISABLE);
	GX2SetDRCEnable(GX2_DISABLE);
	gx2q::Stop();
	MEM2_free(ctx_state_);
	ctx_state_ = nullptr;
	MEM2_free(cmd_buffer_);
	cmd_buffer_ = nullptr;
	MEM1_free(color_buffer_.surface.image);
	color_buffer_ = {};
	MEM1_free(depth_buffer_.surface.image);
	depth_buffer_ = {};
	MEMBucket_free(tv_scan_buffer_);
	tv_scan_buffer_ = nullptr;
	MEMBucket_free(drc_scan_buffer_);
	drc_scan_buffer_ = nullptr;
}

void GX2GraphicsContext::Present() {
	PROFILE_THIS_SCOPE("swap");
	const uint32_t frame = gx2q::NextFrame();
	if (gx2q::Recording()) {
		// The render thread waits for the GPU and the flip; the main thread goes on with the next frame (into the
		// other ring halves) and waits only for the frame before this one. Before, the main thread waited 12 ms/frame
		// here in God of War. Two records: the done mark must not wait for the flip as well.
		gx2q::Call([frame] {
			// Frees only after a finished GPU: a timed-out DrawDone means the GPU may still read what was freed this
			// frame (shaders, fetch programs, textures, rings), so those frees wait for the next frame that finishes.
			if (GX2DrawDone())
				WiiU_FreeDeferred();
			gx2q::MarkFrameDone(frame);
		});
		gx2q::Call([this] { SwapBuffers(); });
		gx2q::WaitFrameDone(frame - 1);
		return;
	}
	GX2DrawDone();
	WiiU_FreeDeferred();
	gx2q::MarkFrameDone(frame);
	SwapBuffers();
}

// Both screens show the color buffer; the flip waits for the scan buffers.
void GX2GraphicsContext::SwapBuffers() {
	GX2CopyColorBufferToScanBuffer(&color_buffer_, GX2_SCAN_TARGET_DRC);
	GX2CopyColorBufferToScanBuffer(&color_buffer_, GX2_SCAN_TARGET_TV);
	GX2SwapScanBuffers();
	GX2Flush();
	GX2WaitForFlip();
	GX2SetContextState(ctx_state_);
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
}
