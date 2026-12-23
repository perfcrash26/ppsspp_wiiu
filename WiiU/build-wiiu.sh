#!/bin/sh
# Build PPSSPP Wii U. From the repo root, inside the Docker image from WiiU/Dockerfile:
#   docker build -t ppsspp-wiiu WiiU
#   docker run --rm -v "$PWD":/src ppsspp-wiiu WiiU/build-wiiu.sh
# Output: build-wiiu/PPSSPP.wuhb, plus WiiU/dist/ = the files to publish
# (ppsspp_wiiu.wuhb + LICENSE.TXT + THIRD-PARTY-NOTICES.txt + SHA256SUMS).
set -e
cd "$(dirname "$0")/.."
DEPS=WiiU/build
mkdir -p "$DEPS"

# PPSSPP's FFmpeg (github.com/hrydgard/ppsspp-ffmpeg) at the commit the earlier Wii U build used
FFMPEG_REPO=https://github.com/hrydgard/ppsspp-ffmpeg.git
FFMPEG_COMMIT=51b8ee25c4cdac757cdb1277728754d1bd781200

if [ ! -f "$DEPS/ffmpeg-install/lib/libavcodec.a" ]; then
	echo ">> FFmpeg $FFMPEG_COMMIT"
	if [ ! -d "$DEPS/ppsspp-ffmpeg" ]; then
		git init -q "$DEPS/ppsspp-ffmpeg"
		git -C "$DEPS/ppsspp-ffmpeg" fetch -q --depth 1 "$FFMPEG_REPO" "$FFMPEG_COMMIT"
		git -C "$DEPS/ppsspp-ffmpeg" checkout -q FETCH_HEAD
	fi
	rm -rf "$DEPS/ffmpeg-build" && mkdir "$DEPS/ffmpeg-build"
	SRC=$(cd "$DEPS/ppsspp-ffmpeg" && pwd); OUT=$(cd "$DEPS" && pwd)/ffmpeg-install
	W="-Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types -Wno-error=int-conversion -Wno-error=implicit-int -Wno-error=return-mismatch"
	( cd "$DEPS/ffmpeg-build" && "$SRC/configure" --target-os=linux --prefix="$OUT" \
		--enable-cross-compile --arch=powerpc --cpu=750 --cc=powerpc-eabi-gcc --cross-prefix=powerpc-eabi- --nm=powerpc-eabi-nm \
		--extra-cflags="-O3 -Wno-psabi -fno-short-enums -fno-strict-aliasing -mcpu=750 -meabi -mhard-float -D__wiiu__ -D__powerpc__ -ffunction-sections -fdata-sections -isystem $DEVKITPRO/wut/include $W" \
		--extra-ldflags="-specs=$DEVKITPRO/wut/share/wut.specs -L$DEVKITPRO/wut/lib" --extra-libs="-lwut" \
		--disable-shared --enable-static --disable-everything --disable-pthreads --disable-w32threads --disable-os2threads \
		--disable-avdevice --disable-filters --disable-programs --disable-network --disable-avfilter --disable-postproc \
		--disable-encoders --disable-protocols --disable-hwaccels --disable-doc --disable-altivec --disable-iconv --disable-bzlib \
		--disable-lzma --disable-sdl --disable-xlib \
		--enable-decoder=h264,mpeg4,mpeg2video,mjpeg,mjpegb,aac,aac_latm,atrac3,atrac3p,mp3,pcm_s16le,pcm_s8 \
		--enable-demuxer=h264,m4v,mpegvideo,mpegps,mp3,avi,aac,pmp,oma,pcm_s16le,pcm_s8,wav \
		--enable-encoder=huffyuv,ffv1,mjpeg,pcm_s16le --enable-muxer=avi \
		--enable-parser=h264,mpeg4video,mpegaudio,mpegvideo,aac,aac_latm >/dev/null \
	  && make -j"$(nproc)" install >/dev/null )
fi

# the submodule fix in WiiU/patches (LZMA's CpuArch.h took newlib's _LITTLE_ENDIAN as the byte order), once
for p in WiiU/patches/libchdr-*.patch; do
	if patch -p1 -d ext/libchdr --dry-run -s -f < "$p" >/dev/null 2>&1; then
		echo ">> applying $p"
		patch -p1 -d ext/libchdr -s -f < "$p"
	elif ! patch -p1 -d ext/libchdr --dry-run -R -s -f < "$p" >/dev/null 2>&1; then
		echo "error: $p applies neither forward nor in reverse to ext/libchdr" >&2
		exit 1
	fi
done

echo ">> PPSSPP"
DEPS_ABS=$(cd "$DEPS" && pwd)
powerpc-eabi-cmake -S . -B build-wiiu -G Ninja -DCMAKE_BUILD_TYPE=Release -DUSE_DISCORD=OFF -DUSE_MINIUPNPC=OFF \
	-DFFMPEG_DIR="$DEPS_ABS/ffmpeg-install" \
	-DWIIU_LTO=ON -DCMAKE_AR="$DEVKITPPC/bin/powerpc-eabi-gcc-ar" -DCMAKE_RANLIB="$DEVKITPPC/bin/powerpc-eabi-gcc-ranlib" \
	-DWIIU_APP_NAME="PPSSPP Wii U"
ninja -C build-wiiu  # the default target includes the .wuhb

echo ">> assembling WiiU/dist/"
rm -rf WiiU/dist && mkdir WiiU/dist
cp build-wiiu/PPSSPP.wuhb WiiU/dist/ppsspp_wiiu.wuhb
cp LICENSE.TXT WiiU/dist/
WiiU/make-notices.sh WiiU/dist "$DEPS_ABS"
( cd WiiU/dist && sha256sum ppsspp_wiiu.wuhb LICENSE.TXT THIRD-PARTY-NOTICES.txt > SHA256SUMS )

echo "built: WiiU/dist/ppsspp_wiiu.wuhb"
cat WiiU/dist/SHA256SUMS
