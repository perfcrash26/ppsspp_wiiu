# Wii U build settings, included early by CMakeLists.txt when configuring with devkitPro's powerpc-eabi-cmake (wut),
# which sets WIIU. No OpenGL/Vulkan/SDL: the GPU backend is GX2 (GPU/GX2, Common/GPU/GX2), the CPU JIT is
# Core/MIPS/PPC, the platform layer is WiiU/.
add_compile_definitions(__wiiu__ __powerpc__ _GNU_SOURCE)
# No TLS on the Wii U (elf2rpl has no TLS relocations, wut no __tls_get_addr). The few thread_locals
# (software renderer JIT lookup caches, sol's Lua state) become plain statics; the software renderer must run
# on one thread for its caches.
add_compile_definitions(thread_local= __thread=)
add_compile_options(-Wno-format-truncation -Wno-format-overflow)
include_directories(BEFORE ${CMAKE_SOURCE_DIR}/WiiU/sysinclude)
# The Exp level on the startup logo screen's version line (WiiU/WiiUVersion.h), " diag" added in diag builds
set(WIIU_LEVEL "Exp4" CACHE STRING "Exp level shown on the startup logo screen")
add_compile_definitions(PPSSPP_WIIU_LEVEL="${WIIU_LEVEL}")
set(HEADLESS OFF CACHE BOOL "" FORCE)  # no headless test app on the Wii U
# diag build: the release code plus test automation (log over UDP and SD, diag.txt runner; WiiU/WiiUDiag.h). Never in
# a published build.
option(WIIU_DIAG "Wii U diag build (release code + test automation)" OFF)
if(WIIU_DIAG)
	add_compile_definitions(WIIU_DIAG=1)
endif()
# The Wii U Menu tile: "PPSSPP <level>" ("PPSSPP Exp4"), " diag" added in diag builds ("PPSSPP Exp4 diag"). A test
# build names its tile after its file instead (-DWIIU_APP_NAME=<file name>).
set(WIIU_APP_NAME "" CACHE STRING "Wii U Menu tile name; empty: PPSSPP <WIIU_LEVEL>[ diag]")
if(WIIU_APP_NAME)
	set(WIIU_TILE_NAME "${WIIU_APP_NAME}")
elseif(WIIU_DIAG)
	set(WIIU_TILE_NAME "PPSSPP ${WIIU_LEVEL} diag")
else()
	set(WIIU_TILE_NAME "PPSSPP ${WIIU_LEVEL}")
endif()
message(STATUS "Wii U tile: ${WIIU_TILE_NAME}")
# The older direct MIPS -> PowerPC JIT (Core/MIPS/PPC/Legacy, from the 2018-2020 Wii U build). Off: both CPU core
# settings "JIT" and "IR JIT" run the IR JIT with its PowerPC back end (Core/MIPS/PPC/IrPpc*).
option(WIIU_LEGACY_JIT "Wii U: build the older direct PowerPC JIT as the \"JIT\" CPU core" OFF)
if(WIIU_LEGACY_JIT)
	add_compile_definitions(WIIU_LEGACY_JIT=1)
endif()
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -include ${CMAKE_SOURCE_DIR}/WiiU/sysinclude/wiiu_net_compat.h")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -include ${CMAKE_SOURCE_DIR}/WiiU/sysinclude/wiiu_net_compat.h")
set(ARMIPS_USE_STD_FILESYSTEM ON CACHE BOOL "" FORCE)  # ghc::filesystem does not know the platform
# CafeGLSL (github.com/Exzap/CafeGLSL, MIT): GLSL -> GX2 at run time for the game's shaders. WIIU_CAFEGLSL_DIR: an
# unpacked copy of the pinned Wii U release (a local shared copy: no download). Empty: CMake downloads the pinned
# release into the build folder and checks its SHA-256.
set(WIIU_CAFEGLSL_DIR "" CACHE PATH "CafeGLSL Wii U release (include/, lib/); empty: fetch the pinned release")
if(NOT WIIU_CAFEGLSL_DIR)
	include(FetchContent)
	FetchContent_Declare(cafeglsl
		URL https://github.com/Exzap/CafeGLSL/releases/download/v1.0.0-rc1/cafeglsl-1.0.0-rc1-wiiu-ppc.tar.xz
		URL_HASH SHA256=4c18928e9f0c56d041352d6b676c8bdd5b9f89a9c0f61b25fa56207a45aec0fc
		DOWNLOAD_EXTRACT_TIMESTAMP TRUE
		SOURCE_SUBDIR no-cmake)  # the unpacked release only: no CMake project is added from it
	FetchContent_MakeAvailable(cafeglsl)
	set(WIIU_CAFEGLSL_DIR ${cafeglsl_SOURCE_DIR})
endif()
if(NOT EXISTS "${WIIU_CAFEGLSL_DIR}/lib/libcafeglsl.a")
	message(FATAL_ERROR "${WIIU_CAFEGLSL_DIR} has no lib/libcafeglsl.a: the games' shaders are compiled with CafeGLSL")
endif()
include_directories(${WIIU_CAFEGLSL_DIR}/include)
set(WIIU_CAFEGLSL_LIB ${WIIU_CAFEGLSL_DIR}/lib/libcafeglsl.a)
set(OPENGL_LIBRARIES "")
set(CMAKE_DL_LIBS "")  # no libdl
set(USE_DISCORD OFF CACHE BOOL "" FORCE)
set(USE_MINIUPNPC OFF CACHE BOOL "" FORCE)
set(HTTPS_NOT_AVAILABLE ON)
