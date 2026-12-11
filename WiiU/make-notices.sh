#!/bin/sh
# Write THIRD-PARTY-NOTICES.txt into OUTDIR (WiiU/build-wiiu.sh runs this): the components in the app besides
# PPSSPP itself (GPL 2 or later, LICENSE.TXT), each with its license text. Fails if any text is missing.
# DEPSDIR is where build-wiiu.sh put FFmpeg's source (ppsspp-ffmpeg/), default WiiU/build; CAFEGLSL is the CafeGLSL
# release CMake fetched, default build-wiiu/_deps/cafeglsl-src.
# usage: WiiU/make-notices.sh OUTDIR [DEPSDIR [CAFEGLSL]]
set -e
OUT="${1:?usage: make-notices.sh OUTDIR [DEPSDIR]}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
DEPS="${2:-$HERE/build}"
CAFEGLSL="${3:-$ROOT/build-wiiu/_deps/cafeglsl-src}"
mkdir -p "$OUT"

N="$OUT/THIRD-PARTY-NOTICES.txt"
cat > "$N" <<'EOF'
PPSSPP Wii U - third-party notices

PPSSPP itself is covered by the GNU General Public License version 2 or (at your
option) any later version (LICENSE.TXT). The app as a whole is distributed under
the GNU GPL too: since libkirk and aemu_postoffice below are under GPL version 3,
the combined app is covered by GPL version 3, which PPSSPP's "or any later
version" allows. The GPL 3 text is included below.

The app also contains the following software and fonts, each under its own
license, reproduced below.

  FFmpeg (libavcodec, libavformat, libavutil,
    libswresample, libswscale) .......... GNU LGPL 2.1 or later
  ATRAC3/ATRAC3+ decoders (from FFmpeg) .. GNU LGPL 2.1 or later
  CafeGLSL (shader compiler, from Mesa) .. MIT
  glslang ................................ BSD 3-clause, BSD 2-clause, MIT, Apache 2.0
  SPIRV-Cross ............................ Apache 2.0
  Basis Universal (transcoder) ........... Apache 2.0
  armips ................................. MIT
  libchdr (CHD images) ................... BSD 3-clause
  dr_flac (in libchdr) ................... public domain or MIT No Attribution
  LZMA SDK (7z, and in libchdr) .......... public domain
  zstd ................................... BSD or GPLv2, used under BSD
  zlib ................................... zlib license
  libpng ................................. libpng license
  libzip ................................. BSD 3-clause
  snappy ................................. BSD 3-clause
  xxHash ................................. BSD 2-clause
  CityHash ............................... MIT
  Dear ImGui ............................. MIT
  stb_rect_pack (also in Dear ImGui) ..... MIT or public domain
  Lua .................................... MIT
  sol2 ................................... MIT
  pugixml ................................ MIT
  gason .................................. MIT
  RapidJSON .............................. MIT
  rcheevos (RetroAchievements) ........... MIT
  Vulkan Memory Allocator ................ MIT
  NanoSVG ................................ zlib license
  jpgd/jpge .............................. public domain or Apache 2.0
  minimp3 ................................ CC0 1.0 (public domain)
  SFMT (SIMD Mersenne Twister) ........... BSD 3-clause
  xBRZ ................................... GNU GPL, with an exception for MAME
  libkirk (PSP crypto) ................... GNU GPL 3 or later; parts GPL 2 or 3, public domain
  aemu_postoffice (ad hoc relay client) .. GNU GPL 3
  wut (Wii U toolchain) .................. zlib license
  Roboto Condensed font .................. SIL Open Font License 1.1
  Inconsolata font ....................... SIL Open Font License 1.1

CafeGLSL is in the app: it compiles PPSSPP's GLSL shaders to GX2 shaders on the
console while games run.
EOF

add() {   # add NAME FILE
    [ -f "$2" ] || { echo "make-notices: missing license text for $1: $2" >&2; exit 1; }
    printf '\n\n==============================================================================\n%s\n==============================================================================\n\n' "$1" >> "$N"
    cat "$2" >> "$N"
}

add "FFmpeg (GNU LGPL 2.1)"        "$DEPS/ppsspp-ffmpeg/COPYING.LGPLv2.1"
add "ATRAC3/ATRAC3+ decoders"      "$HERE/licenses/at3_standalone-LICENSE.txt"
add "CafeGLSL"                     "$CAFEGLSL/LICENSE"
add "glslang"                      "$ROOT/ext/glslang/LICENSE.txt"
add "SPIRV-Cross (Apache License 2.0)" "$ROOT/ext/SPIRV-Cross/LICENSE"
add "Basis Universal (Apache License 2.0, text above)" "$HERE/licenses/basis_universal-LICENSE.txt"
add "armips"                       "$ROOT/ext/armips/LICENSE.txt"
add "libchdr"                      "$ROOT/ext/libchdr/LICENSE.txt"
add "dr_flac"                      "$HERE/licenses/dr_flac-LICENSE.txt"
add "LZMA SDK"                     "$ROOT/ext/libchdr/deps/lzma-24.05/LICENSE"
add "zstd"                         "$ROOT/ext/zstd/LICENSE"
add "zlib"                         "$ROOT/ext/zlib/LICENSE"
add "libpng"                       "$HERE/licenses/libpng-LICENSE.txt"
add "libzip"                       "$HERE/licenses/libzip-LICENSE.txt"
add "snappy"                       "$ROOT/ext/snappy/COPYING"
add "xxHash"                       "$HERE/licenses/xxhash-LICENSE.txt"
add "CityHash"                     "$ROOT/ext/cityhash/COPYING"
add "Dear ImGui"                   "$HERE/licenses/imgui-LICENSE.txt"
add "stb_rect_pack"                "$HERE/licenses/stb_rect_pack-LICENSE.txt"
add "Lua"                          "$HERE/licenses/lua-LICENSE.txt"
add "sol2"                         "$HERE/licenses/sol2-LICENSE.txt"
add "pugixml"                      "$HERE/licenses/pugixml-LICENSE.txt"
add "gason"                        "$ROOT/ext/gason/LICENSE"
add "RapidJSON"                    "$ROOT/ext/rapidjson/license.txt"
add "rcheevos"                     "$ROOT/ext/rcheevos/LICENSE"
add "Vulkan Memory Allocator"      "$HERE/licenses/vma-LICENSE.txt"
add "NanoSVG"                      "$ROOT/ext/nanosvg/LICENSE.txt"
add "jpgd/jpge"                    "$HERE/licenses/jpge-LICENSE.txt"
add "minimp3"                      "$HERE/licenses/minimp3-LICENSE.txt"
add "SFMT"                         "$HERE/licenses/sfmt19937-LICENSE.txt"
add "xBRZ"                         "$HERE/licenses/xbrz-LICENSE.txt"
add "libkirk"                      "$HERE/licenses/libkirk-LICENSE.txt"
add "GNU GPL 3 (libkirk, aemu_postoffice, and the app as a whole)" "$ROOT/ext/aemu_postoffice/gpl-3.0.txt"
add "wut"                          "$HERE/licenses/wut-LICENSE.txt"
add "Roboto Condensed font"        "$HERE/licenses/Roboto-Condensed-OFL.txt"
add "Inconsolata font"             "$HERE/licenses/Inconsolata-OFL.txt"

echo "notices: $N"
