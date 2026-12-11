# PPSSPP Wii U: third-party code and licences

PPSSPP is free software under the GNU General Public License, version 2 or (at your option) any later version
(`LICENSE.TXT`). Because libkirk and aemu_postoffice below are under GPL version 3, the app as a whole is
distributed under GPL version 3, which PPSSPP's "or any later version" allows.

`WiiU/make-notices.sh` (run by `WiiU/build-wiiu.sh`) collects every licence text below into
`THIRD-PARTY-NOTICES.txt`, published beside `ppsspp_wiiu.wuhb`; the build fails if a text is missing. Texts not
found in the components' own folders are kept in `WiiU/licenses/`.

| Part | Where | Licence |
|---|---|---|
| PPSSPP | this tree | GPL-2.0-or-later, `LICENSE.TXT` |
| The earlier Wii U build of PPSSPP and its PowerPC recompiler (aliaspider; Ced2911) | `Core/MIPS/PPC/`, the GX2 and Wii U code it grew into | as PPSSPP |
| FFmpeg (libavcodec, libavformat, libavutil, libswresample, libswscale) | built from <https://github.com/hrydgard/ppsspp-ffmpeg> by `WiiU/build-wiiu.sh` | LGPL-2.1-or-later |
| ATRAC3/ATRAC3+ decoders (from FFmpeg) | `ext/at3_standalone/` | LGPL-2.1-or-later |
| CafeGLSL (shader compiler, from Mesa), Exzap | <https://github.com/Exzap/CafeGLSL>, v1.0.0-rc1, fetched by `WiiU/build-wiiu.sh` | MIT |
| glslang | `ext/glslang/` | BSD-3-Clause, BSD-2-Clause, MIT, Apache-2.0 |
| SPIRV-Cross | `ext/SPIRV-Cross/` | Apache-2.0 |
| Basis Universal (transcoder) | `ext/basis_universal/` | Apache-2.0 |
| armips | `ext/armips/` | MIT |
| libchdr (CHD images), with dr_flac and the LZMA SDK | `ext/libchdr/` | BSD-3-Clause; dr_flac public domain or MIT-0; LZMA SDK public domain |
| zstd | `ext/zstd/` | BSD (used under BSD) |
| zlib | `ext/zlib/` | zlib licence |
| libpng | `ext/libpng17/` | libpng licence |
| libzip | `ext/libzip/` | BSD-3-Clause |
| snappy | `ext/snappy/` | BSD-3-Clause |
| xxHash | `ext/xxhash.*` | BSD-2-Clause |
| CityHash | `ext/cityhash/` | MIT |
| Dear ImGui, stb_rect_pack | `ext/imgui/` | MIT (stb_rect_pack: MIT or public domain) |
| Lua, sol2 | `ext/lua/`, `ext/sol/` | MIT |
| pugixml, gason, RapidJSON | `ext/` | MIT |
| rcheevos (RetroAchievements) | `ext/rcheevos/` | MIT |
| Vulkan Memory Allocator | `ext/vma/` | MIT |
| NanoSVG | `ext/nanosvg/` | zlib licence |
| jpgd/jpge | `ext/jpge/` | public domain or Apache-2.0 |
| minimp3 | `ext/minimp3/` | CC0-1.0 |
| SFMT (SIMD Mersenne Twister) | `ext/sfmt19937/` | BSD-3-Clause |
| xBRZ | `ext/xbrz/` | GPL, with an exception for MAME |
| libkirk (PSP crypto) | `ext/libkirk/` | GPL-3.0-or-later; parts GPL-2.0 or 3.0, public domain |
| aemu_postoffice (ad hoc relay client) | `ext/aemu_postoffice/` | GPL-3.0 |
| wut (Wii U toolchain & library) | linked library, <https://github.com/devkitPro/wut> | zlib licence |
| Roboto Condensed and Inconsolata fonts | `assets/` | SIL Open Font License 1.1 |

No Sony code or data is included: the games are supplied by the user. PPSSPP's high-level emulation of the PSP
firmware is used; no PSP firmware is needed.
