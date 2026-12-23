# Wii U, included at the end of CMakeLists.txt: drop the sources this platform cannot build (OpenGL, OpenXR) and add
# the Wii U ones, without touching the source lists above; then the .rpx and .wuhb.
function(wiiu_drop_sources target regex)
	get_target_property(srcs ${target} SOURCES)
	list(FILTER srcs EXCLUDE REGEX "${regex}")
	set_property(TARGET ${target} PROPERTY SOURCES ${srcs})
endfunction()
wiiu_drop_sources(Common "Common/GPU/OpenGL/|Common/VR/|Common/MemArenaPosix|Common/MemArenaWin32|Common/MemArenaAndroid|Common/MemArenaDarwin")
wiiu_drop_sources(${CoreLibName} "GPU/GeWorkerStd")  # the threaded GE's worker: WiiU/GeWorkerWiiU.cpp
# in Common, which everything links last, so its users resolve wherever they are
target_sources(Common PRIVATE
	WiiU/WiiUHeaps.cpp
	WiiU/WiiUFsGuard.cpp
	WiiU/PlatformStubsWiiU.cpp
	Common/MemArenaWiiU.cpp
	WiiU/MemoryUtilWiiU.cpp
	Common/ppcEmitter.cpp
	Common/GPU/GX2/thin3d_gx2.cpp
	WiiU/GX2ShaderCompiler.cpp
	WiiU/GX2Queue.cpp
	WiiU/WiiUCopy.cpp
	WiiU/WiiUDmaCopy.cpp
	WiiU/WiiUDmaTrust.cpp
	WiiU/WiiUGeWrites.cpp
)
target_sources(${CoreLibName} PRIVATE
	Core/MIPS/PPC/IrPpcAsm.cpp
	Core/MIPS/PPC/IrPpcComp.cpp
	Core/MIPS/PPC/IrPpcCompALU.cpp
	Core/MIPS/PPC/IrPpcCompFPU.cpp
	Core/MIPS/PPC/IrPpcCompVec.cpp
	Core/MIPS/PPC/IrPpcCompLoadStore.cpp
	Core/MIPS/PPC/IrPpcJit.cpp
	Core/MIPS/PPC/IrPpcRegCache.cpp
	GPU/Common/VertexDecoderPPC.cpp
	GPU/Common/VertexDecoderPPCNative.cpp
	GPU/GX2/GPU_GX2.cpp
	WiiU/GeWorkerWiiU.cpp
	GPU/GX2/DrawEngineGX2.cpp
	GPU/GX2/GpuFetchGX2.cpp
	GPU/GX2/GpuFrameRing.cpp
	GPU/GX2/VertexReuseGX2.cpp
	GPU/GX2/ShaderManagerGX2.cpp
	GPU/GX2/TextureCacheGX2.cpp
	GPU/GX2/FramebufferManagerGX2.cpp
	GPU/GX2/StateMappingGX2.cpp
)
# The older direct MIPS -> PowerPC JIT (Core/MIPS/PPC/Legacy), off by default: "JIT" is the IR JIT then
if(WIIU_DIAG)  # irfuzz: IR ops through the interpreter and the PowerPC back end (diag step)
	target_sources(${CoreLibName} PRIVATE Core/MIPS/PPC/IrPpcFuzz.cpp)
endif()
if(WIIU_LEGACY_JIT)
	target_sources(${CoreLibName} PRIVATE
		Core/MIPS/PPC/Legacy/PpcAsm.cpp
		Core/MIPS/PPC/Legacy/PpcCompAlu.cpp
		Core/MIPS/PPC/Legacy/PpcCompBranch.cpp
		Core/MIPS/PPC/Legacy/PpcCompFpu.cpp
		Core/MIPS/PPC/Legacy/PpcCompLoadStore.cpp
		Core/MIPS/PPC/Legacy/PpcCompReplace.cpp
		Core/MIPS/PPC/Legacy/PpcCompVFPU.cpp
		Core/MIPS/PPC/Legacy/PpcJit.cpp
		Core/MIPS/PPC/Legacy/PpcRegCache.cpp
		Core/MIPS/PPC/Legacy/PpcRegCacheFPU.cpp
	)
endif()
if(TargetBin)
	target_link_options(${TargetBin} PRIVATE -Wl,--wrap=ftruncate)  # WiiU/MemoryUtilWiiU.cpp
	wut_create_rpx(${TargetBin})
	# PPSSPP's assets ride in the bundle (mounted at fs:/vol/content when the app runs): the installs above copied
	# them to the build folder's assets/
	file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/wuhb-content")
	file(COPY "${CMAKE_BINARY_DIR}/assets" DESTINATION "${CMAKE_BINARY_DIR}/wuhb-content")
	wut_create_wuhb(${TargetBin} NAME "${WIIU_TILE_NAME}" SHORTNAME "${WIIU_TILE_NAME}" AUTHOR "PPSSPP team, Wii U build"
		CONTENT "${CMAKE_BINARY_DIR}/wuhb-content" ICON "${CMAKE_SOURCE_DIR}/icons/hicolor/128x128/apps/ppsspp.png")
endif()

# Link-time optimisation (on for builds; a few points of God of War on the console)
option(WIIU_LTO "Wii U: link-time optimisation" ON)
if(WIIU_LTO)
	foreach(t Common ${CoreLibName} native ${TargetBin})
		if(TARGET ${t})
			target_compile_options(${t} PRIVATE -flto=8)
		endif()
	endforeach()
	if(TargetBin)
		target_link_options(${TargetBin} PRIVATE -flto=8)
	endif()
	# GCC emits the 64-bit atomic helper calls after LTO resolved the symbols: their definitions must be plain code
	set_property(SOURCE WiiU/PlatformStubsWiiU.cpp APPEND PROPERTY COMPILE_OPTIONS -fno-lto)
endif()
