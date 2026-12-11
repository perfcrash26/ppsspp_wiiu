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
set(WIIU_APP_NAME "PPSSPP" CACHE STRING "name of the Wii U Menu tile")
set(HEADLESS OFF CACHE BOOL "" FORCE)  # no headless test app on the Wii U
# The older direct MIPS -> PowerPC JIT (Core/MIPS/PPC/Legacy, from the 2018-2020 Wii U port). Off: both CPU core
# settings "JIT" and "IR JIT" run the IR JIT with its PowerPC back end (Core/MIPS/PPC/IrPpc*).
option(WIIU_LEGACY_JIT "Wii U: build the older direct PowerPC JIT as the \"JIT\" CPU core" OFF)
if(WIIU_LEGACY_JIT)
	add_compile_definitions(WIIU_LEGACY_JIT=1)
endif()
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -include ${CMAKE_SOURCE_DIR}/WiiU/sysinclude/wiiu_net_compat.h")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -include ${CMAKE_SOURCE_DIR}/WiiU/sysinclude/wiiu_net_compat.h")
set(ARMIPS_USE_STD_FILESYSTEM ON CACHE BOOL "" FORCE)  # ghc::filesystem does not know the platform
set(OPENGL_LIBRARIES "")
set(CMAKE_DL_LIBS "")  # no libdl
set(USE_DISCORD OFF CACHE BOOL "" FORCE)
set(USE_MINIUPNPC OFF CACHE BOOL "" FORCE)
set(HTTPS_NOT_AVAILABLE ON)
