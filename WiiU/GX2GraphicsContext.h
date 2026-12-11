#pragma once
// GX2 setup for the Wii U app: command buffer, TV/GamePad scan buffers, the backbuffer and the context state.
// thin3d_gx2 draws into the backbuffer; its Present() calls Present() here, which copies it to both screens.

#include "Common/GraphicsContext.h"
#include "WiiU/gx2/gx2_api.h"

class GX2GraphicsContext : public GraphicsContext {
public:
	GX2GraphicsContext() {}
	bool Init();
	void Shutdown() override;
	void Resize() override {}
	Draw::DrawContext *GetDrawContext() override { return draw_; }

	// wait for the GPU, show the backbuffer on the TV and the GamePad, wait for the flip
	void Present();

private:
	void SwapBuffers();
	struct RenderMode {
		int width;
		int height;
		GX2TVRenderMode mode;
	};
	Draw::DrawContext *draw_ = nullptr;
	void *cmd_buffer_ = nullptr;
	RenderMode render_mode_{};
	void *drc_scan_buffer_ = nullptr;
	void *tv_scan_buffer_ = nullptr;
	GX2ColorBuffer color_buffer_ = {};
	GX2DepthBuffer depth_buffer_ = {};
	GX2ContextState *ctx_state_ = nullptr;
};
