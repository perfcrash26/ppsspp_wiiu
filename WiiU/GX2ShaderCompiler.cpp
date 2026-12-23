// See GX2ShaderCompiler.h. The disk cache format is the one of the earlier Wii U build (2018-2020), so a card's
// existing glslcache.bin stays valid (records are keyed by the GLSL text, new texts simply miss).
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <unistd.h>

#include <coreinit/time.h>
#include "WiiU/gx2/gx2_api.h"
#include "WiiU/WiiULog.h"
#include <cafeglsl/CafeGLSLCompiler.h>

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "ext/xxhash.h"
#include "WiiU/GX2ShaderCompiler.h"
#include "WiiU/WiiUHeaps.h"
#include "WiiU/GX2Queue.h"  // last: routes this file's GX2 calls to the render thread

namespace {

const char *const kCachePath = "fs:/vol/external01/wiiu/ppsspp/glslcache.bin";
const u32 kCacheMagic = 0x50475832;  // 'PGX2'
const u32 kCacheVersion = 1;
struct CacheHeader { u32 magic, version; };
struct CacheRecord { u64 hash; u32 mode, regsSize, programSize, pad; };
struct CacheEntry { u32 mode; std::vector<u8> regs, program; };

std::recursive_mutex lock;  // thin3d (UI thread) and the GPU backend can both compile
std::unordered_map<u64, CacheEntry> cache;
FILE *cacheFile;
GX2ShaderCompileStats stats;
char infoLog[4096];

void OpenCache() {
	static bool opened;
	if (opened)
		return;
	opened = true;
	const CacheHeader want{ kCacheMagic, kCacheVersion };
	bool valid = false;
	if (FILE *f = fopen(kCachePath, "rb")) {
		fseek(f, 0, SEEK_END);
		const long fileSize = ftell(f);
		fseek(f, 0, SEEK_SET);
		CacheHeader h;
		valid = fread(&h, sizeof(h), 1, f) == 1 && h.magic == want.magic && h.version == want.version;
		CacheRecord r;
		// any short read (a torn last record) or bad size makes the file invalid: it is rewritten below
		while (valid && ftell(f) < fileSize) {
			CacheEntry e;
			valid = fread(&r, sizeof(r), 1, f) == 1 && r.regsSize <= 4096 && r.programSize <= (1 << 20);
			if (valid) {
				e.mode = r.mode;
				e.regs.resize(r.regsSize);
				e.program.resize(r.programSize);
				valid = fread(e.regs.data(), 1, r.regsSize, f) == r.regsSize && fread(e.program.data(), 1, r.programSize, f) == r.programSize;
			}
			if (valid)
				cache[r.hash] = std::move(e);
		}
		fclose(f);
	}
	cacheFile = fopen(kCachePath, valid ? "ab" : "wb");
	if (cacheFile && !valid) {
		// new file, or rewrite the good records after a torn one (e.g. power cut mid-write)
		fwrite(&want, sizeof(want), 1, cacheFile);
		for (auto &it : cache) {
			const CacheRecord r{ it.first, it.second.mode, (u32)it.second.regs.size(), (u32)it.second.program.size(), 0 };
			fwrite(&r, sizeof(r), 1, cacheFile);
			fwrite(it.second.regs.data(), 1, r.regsSize, cacheFile);
			fwrite(it.second.program.data(), 1, r.programSize, cacheFile);
		}
		fflush(cacheFile);
		fsync(fileno(cacheFile));
	}
	WIIU_LOG("glsl: cache %s: %d shaders%s%s\n", kCachePath, (int)cache.size(), valid ? "" : " (rewritten)", cacheFile ? "" : " (can't write)");
}

void Save(u64 hash, u32 mode, const void *regs, u32 regsSize, const void *program, u32 programSize) {
	// in memory too: different shader IDs often generate the same GLSL
	CacheEntry &e = cache[hash];
	e.mode = mode;
	e.regs.assign((const u8 *)regs, (const u8 *)regs + regsSize);
	e.program.assign((const u8 *)program, (const u8 *)program + programSize);
	if (!cacheFile)
		return;
	const CacheRecord r{ hash, mode, regsSize, programSize, 0 };
	fwrite(&r, sizeof(r), 1, cacheFile);
	fwrite(regs, 1, regsSize, cacheFile);
	fwrite(program, 1, programSize, cacheFile);
	fflush(cacheFile);
	fsync(fileno(cacheFile));
}

void InitCompiler() {
	static bool init;
	if (!init) {
		OSTime t0 = OSGetSystemTime();
		InitGLSLCompiler();
		WIIU_LOG("glsl: CafeGLSL %s init %.1f ms\n", GetGLSLCompilerVersion(), OSTicksToMicroseconds(OSGetSystemTime() - t0) / 1000.0);
		init = true;
	}
}

void *CopyProgram(const void *program, u32 size) {
	void *copy = MEM2_alloc(size, GX2_SHADER_ALIGNMENT);
	memcpy(copy, program, size);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, copy, size);
	return copy;
}

// PPSSPP's GLSL_VULKAN text, adjusted for CafeGLSL: no descriptor sets ("set = 0, binding = N" -> "binding = N"),
// and thin3d's hand-written "#version 140" + ARB extension presets as 450 (Mesa wants 330+ for explicit output
// locations), with their Sampler0 moved from Vulkan's binding 1 to texture unit 0 (where thin3d_gx2 binds slot 0).
std::string FixForCafeGLSL(const char *glsl) {
	std::string s(glsl);
	if (s.compare(0, 13, "#version 140\n") == 0) {
		s.replace(0, 12, "#version 450");
		static const char kSampler1[] = "binding = 1) uniform sampler2D Sampler0";
		size_t pos = s.find(kSampler1);
		if (pos != std::string::npos)
			s[pos + strlen("binding = ")] = '0';
	}
	static const char *const kDrop[] = { "set = 0, ", "set=0, ", "set = 0,", "set=0," };
	for (const char *d : kDrop) {
		size_t n = strlen(d);
		for (size_t pos = s.find(d); pos != std::string::npos; pos = s.find(d, pos))
			s.erase(pos, n);
	}
	// Vulkan GLSL built-ins (the stencil upload VS uses gl_VertexIndex) under their GL names
	static const struct { const char *from, *to; } kRename[] = {
		{ "gl_VertexIndex", "gl_VertexID" },
		{ "gl_InstanceIndex", "gl_InstanceID" },
	};
	for (const auto &r : kRename) {
		size_t n = strlen(r.from);
		for (size_t pos = s.find(r.from); pos != std::string::npos; pos = s.find(r.from, pos + strlen(r.to)))
			s.replace(pos, n, r.to);
	}
	return s;
}

// Fills *out from the cache or compiles. Only regs, program and mode are kept: the variable tables are not needed
// with fixed binding slots.
template <typename S>
bool Build(const char *kind, const char *glslIn, S *out, const std::string &desc,
		GX2ShaderMode (*compile)(const char *, GLSLCompileMode, S **, char *, int, GLSL_COMPILER_FLAG), void (*freeShader)(S *)) {
	std::lock_guard<std::recursive_mutex> guard(lock);
	OpenCache();
	const std::string glsl = FixForCafeGLSL(glslIn);
	const u64 hash = XXH64(glsl.data(), glsl.size(), kind[0]);
	*out = S{};
	auto it = cache.find(hash);
	if (it != cache.end() && it->second.regs.size() == sizeof(out->regs)) {
		memcpy(&out->regs, it->second.regs.data(), sizeof(out->regs));
		out->size = (u32)it->second.program.size();
		out->program = CopyProgram(it->second.program.data(), out->size);
		out->mode = (GX2ShaderMode)it->second.mode;
		stats.cached++;
		return true;
	}
	InitCompiler();
	S *s = nullptr;
	OSTime t0 = OSGetSystemTime();
	GX2ShaderMode mode = compile(glsl.c_str(), GLSL_COMPILE_BLOCK, &s, infoLog, sizeof(infoLog), GLSL_COMPILER_FLAG_NONE);
	double ms = OSTicksToMicroseconds(OSGetSystemTime() - t0) / 1000.0;
	stats.compiled++;
	stats.totalMs += ms;
	if (mode == GLSL_SHADER_MODE_ERROR) {
		stats.failed++;
		ERROR_LOG(Log::G3D, "GX2: %s shader failed to compile (%s): %s", kind, desc.c_str(), infoLog);
		WIIU_LOG("glsl: %s FAILED (%s): %s\n", kind, desc.c_str(), infoLog);
		return false;
	}
	WIIU_LOG("glsl: %s %.1f ms (%d compiled, %.0f ms total, %d failed) %s\n", kind, ms, stats.compiled, stats.totalMs, stats.failed, desc.c_str());
	memcpy(&out->regs, &s->regs, sizeof(out->regs));
	out->size = s->size;
	out->program = CopyProgram(s->program, s->size);
	out->mode = mode;
	Save(hash, mode, &s->regs, sizeof(s->regs), s->program, s->size);
	freeShader(s);
	return true;
}

}  // namespace

bool GX2CompileGLSL(const char *glsl, GX2VertexShader *out, const std::string &desc) {
	return Build<GX2VertexShader>("vs", glsl, out, desc, CompileVertexShader, FreeVertexShader);
}

bool GX2CompileGLSL(const char *glsl, GX2PixelShader *out, const std::string &desc) {
	return Build<GX2PixelShader>("ps", glsl, out, desc, CompilePixelShader, FreePixelShader);
}

void GX2FreeCompiledShader(GX2VertexShader *s) {
	gx2q::Sync();  // queued GX2SetVertexShader calls point at the struct
	MEM2_free(s->program);
	s->program = nullptr;
}

void GX2FreeCompiledShader(GX2PixelShader *s) {
	gx2q::Sync();  // queued GX2SetPixelShader calls point at the struct
	MEM2_free(s->program);
	s->program = nullptr;
}

GX2ShaderCompileStats GX2GetShaderCompileStats() {
	std::lock_guard<std::recursive_mutex> guard(lock);
	return stats;
}
