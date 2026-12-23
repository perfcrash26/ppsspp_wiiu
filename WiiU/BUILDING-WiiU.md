# PPSSPP Wii U: building

You need Docker. From the repo root:

```
git submodule update --init --recursive
docker build -t ppsspp-wiiu WiiU
docker run --rm -v "$PWD":/src ppsspp-wiiu WiiU/build-wiiu.sh
```

`WiiU/Dockerfile` is devkitPro's devkitPPC image, pinned to the version this build was made with (devkitPPC with
GCC 16.2, wut 1.9.1 and `wuhbtool`). `WiiU/build-wiiu.sh`:

1. builds **FFmpeg** from PPSSPP's FFmpeg repository (`hrydgard/ppsspp-ffmpeg`, a fixed commit) with the decoders
   PPSSPP uses, into `WiiU/build/ffmpeg-install`;
2. configures PPSSPP with the Wii U toolchain (`powerpc-eabi-cmake`, link-time optimisation on) and builds
   `build-wiiu/PPSSPP.wuhb`, with PPSSPP's assets packed in as its content. CMake fetches **CafeGLSL** for the Wii U
   (Exzap/CafeGLSL v1.0.0-rc1, a build dependency in `WiiU/WiiUConfig.cmake`) and checks its SHA-256; the app uses
   it to compile PPSSPP's GLSL shaders to GX2 on the console;
3. collects the files to publish in `WiiU/dist/`: `ppsspp_wiiu.wuhb`, `LICENSE.TXT`, `THIRD-PARTY-NOTICES.txt`
   (written by `WiiU/make-notices.sh`) and `SHA256SUMS`.

Before step 3 it applies the libchdr fix in `WiiU/patches/` (LZMA's byte-order test misreads newlib's
`_LITTLE_ENDIAN`) to the submodule, once. Steps 1 and 2 are skipped when their output is already in `WiiU/build/`. Install the `.wuhb` as described in
[Installing](README-WiiU.md#installing).

CMake options for the Wii U:

| Option | Effect |
|---|---|
| `WIIU_CAFEGLSL_DIR` | an unpacked copy of the pinned CafeGLSL Wii U release (`include/`, `lib/`), no download; empty (default): CMake downloads it into the build folder |
| `WIIU_LTO` | link-time optimisation (on by default) |
| `WIIU_APP_NAME` | the Wii U Menu tile name; empty (default): `PPSSPP <WIIU_LEVEL>`, ` diag` added with `WIIU_DIAG` |
| `WIIU_DIAG` | a diag build: the release code plus test automation (log over UDP and to the SD card, the `diag.txt` step runner in `WiiU/diag`, the IR recompiler fuzz test); never in a published build |
| `WIIU_LEGACY_JIT` | also build the older direct PowerPC recompiler (`Core/MIPS/PPC/Legacy`) as the "JIT" CPU core |


Tests: `unittest/TestPpcEmitter.cpp` (the emitter against GNU as) and `unittest/TestWiiUVertexReuse.cpp` (the vertex
copy reuse rules) run in PPSSPP's unit test app on any host (`-DUNITTEST=ON`); a diag build runs the IR fuzz test
(`irfuzz` in `diag.txt`) in Cemu or on the console.
