#pragma once
// GLSL -> GX2 shaders at run time with CafeGLSL (github.com/Exzap/CafeGLSL, MIT), with a disk cache on the SD card
// (sd:/wiiu/ppsspp/glslcache.bin, keyed by a hash of the GLSL text). All shaders of the Wii U build go through here:
// thin3d's (UI, presentation, post-processing) and the GPU backend's (the PSP's draws).
//
// Sources are PPSSPP's GLSL_VULKAN dialect; GX2CompileGLSL drops what CafeGLSL rejects ("set = 0" in layouts).
// Bindings map straight to GX2 slots: uniform block binding N -> block slot N, sampler binding N -> texture unit N,
// vertex input location N -> attribute semantic N, varying location N -> the same semantic in VS and PS.
#include <string>
#include <gx2/shaders.h>

// Fills *out (registers, program in MEM2, shader mode) and returns true, or logs the error and returns false.
// desc is for the log only. The program memory of a filled shader is freed with GX2FreeCompiledShader.
bool GX2CompileGLSL(const char *glsl, GX2VertexShader *out, const std::string &desc);
bool GX2CompileGLSL(const char *glsl, GX2PixelShader *out, const std::string &desc);
void GX2FreeCompiledShader(GX2VertexShader *s);
void GX2FreeCompiledShader(GX2PixelShader *s);

// counters for the log: compiled, served from the cache, failed, total compile ms
struct GX2ShaderCompileStats {
	int compiled, cached, failed;
	double totalMs;
};
GX2ShaderCompileStats GX2GetShaderCompileStats();
