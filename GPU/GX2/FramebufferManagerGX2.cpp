// Copyright (c) 2017- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#include "Common/Common.h"
#include "Common/GPU/thin3d.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/GX2/FramebufferManagerGX2.h"

FramebufferManagerGX2::FramebufferManagerGX2(Draw::DrawContext *draw) : FramebufferManagerCommon(draw) {
	presentation_->SetLanguage(GLSL_VULKAN);  // compiled by CafeGLSL in thin3d_gx2
	preferredPixelsFormat_ = Draw::DataFormat::R8G8B8A8_UNORM;
}
