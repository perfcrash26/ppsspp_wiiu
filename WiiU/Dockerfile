# Build environment for PPSSPP Wii U.
#
# devkitPro's devkitPPC image ships the Wii U toolchain (devkitPPC, wut, wut-tools with wuhbtool, wiiu-cmake);
# WiiU/build-wiiu.sh builds PPSSPP's FFmpeg at a fixed commit; CMake fetches CafeGLSL's Wii U release (pinned, with its
# SHA-256).
#
# From the repo root:
#   docker build -t ppsspp-wiiu WiiU
#   docker run --rm -v "$PWD":/src ppsspp-wiiu WiiU/build-wiiu.sh
# devkitPPC image of 2026-10-16 (GCC 16.2, wut 1.9.1), the toolchain v1.20.4-Exp1 and Exp2 were built with
FROM devkitpro/devkitppc@sha256:d50f8a886f2ce1d3c22685a774afb0845379876b47d9b41a9b729f4f63a54813

ENV DEVKITPRO=/opt/devkitpro \
    DEVKITPPC=/opt/devkitpro/devkitPPC
ENV PATH=${DEVKITPRO}/portlibs/wiiu/bin:${DEVKITPRO}/tools/bin:${DEVKITPPC}/bin:${PATH}

WORKDIR /src
