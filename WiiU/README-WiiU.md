# PPSSPP Wii U

A native Wii U build of **PPSSPP**, the PSP emulator, with a PowerPC recompiler and a GX2 graphics backend.

NOTICE DO NOT REMOVE:  There are NO plans to ship a "release".  While this experimental build runs many games at full speed, has rich features and fixes many platform issues, the heaviest games (God of War: Ghost of Sparta in combat) still run at about 63.5% speed.  It is primarily a test bed for driving performance, stability and usability enhancements to a whole suite of WiiU emulators.

This project only exists because of the work of the PPSSPP developers and everyone before them, including the
earlier Wii U build of PPSSPP and its PowerPC recompiler, the wut toolchain and so much more.

**Version v1.20.4-Exp4** (experimental build; based on PPSSPP v1.20.4)

See: AI / Claude Disclosure below

## Status as of v1.20.4-Exp4

- **Target:** full speed in the heaviest PSP games (God of War: Ghost of Sparta in combat is the bench).
- **Exp4:** God of War: Ghost of Sparta runs at full speed in combat, at 30 fps; Need for Speed: Most Wanted 5-1-0,
  Metal Slug XX and Grand Theft Auto: Vice City Stories at full speed ([benches](BENCHES-WiiU.md)).


### Planned next

- Splitting the GPU thread's work, the limit in the heaviest games, over more than one core, so the emulated CPU
  and the graphics no longer take turns.
- The IR recompiler's last interpreted instructions (VFPU half-float and log/exp conversions in GTA, NFS and Metal
  Slug).
- Pro Controller, Classic Controller and Wii Remote input.
- The Wii U HOME menu (HOME quits the app today).

See also:

- [Known issues](KNOWN-ISSUES-WiiU.md)
- [Build notes](BUILD-NOTES-WiiU.md)
- [Benches](BENCHES-WiiU.md)

## Installing

Requires a Wii U running the Aroma homebrew environment.

1. Copy `ppsspp_wiiu.wuhb` to `sd:/wiiu/apps/ppsspp/`.
2. Put your games (`.iso`, `.cso`, `.chd`, `.pbp`) in `sd:/wiiu/ppsspp/games/`.
3. Launch **PPSSPP Wii U** from the Wii U Menu and pick a game in PPSSPP's game browser.

The first time a game runs, its graphics shaders are compiled and stored; expect short pauses until the cache
fills (it is kept for later runs).

Files under `sd:/wiiu/ppsspp/`:

| Path | Contents |
|---|---|
| `games/` | your games |
| `PSP/SYSTEM/` | PPSSPP's settings (`ppsspp.ini`, controls) |
| `PSP/SAVEDATA/` | game saves (the PSP's memory stick) |
| `PSP/PPSSPP_STATE/` | save states |
| `glslcache.bin` | compiled graphics shaders |

Exp1-Exp2 kept these in `v120/`; the first start of a newer build moves them up.

## Settings

PPSSPP's own menus and settings. On the Wii U some are fixed by this build, because the console has one graphics
backend and one recompiler: the graphics backend (GX2), hardware transform, the vertex decoder recompiler, fast
memory, and "lazy texture caching" (on). Rendering resolution above 1x, post-processing shaders and
texture upscaling are not yet tested on the console.

### Per-game settings for the Wii U

`compat_wiiu.ini` (in the app) turns on PPSSPP compatibility flags for some games on the Wii U, on top of PPSSPP's
`compat.ini`. Today: God of War: Ghost of Sparta (and its demo) at 30 fps (`FramerateHack30`) with its graphics
always on their own core (`GEWorkerAlways`). To turn a flag off, add it under `[General]` in
`sd:/wiiu/ppsspp/PSP/SYSTEM/ppsspp.ini`, or in the game's own settings file:

```
IgnoreCompatSettings = GEWorkerAlways
```

Several flags are separated by commas.

## Features

- **PowerPC recompilers** for the PSP's CPU (PPSSPP's IR compiled to PowerPC by default, or the older direct one),
  and one for the vertex decoder
- **GX2 graphics** on the TV and the GamePad at once (854x480)
- **Three cores:** the emulated CPU, the PSP's graphics processor and the GX2 calls each have a core
- **Audio** through the console's audio hardware
- **GamePad** buttons, both sticks and the touch screen (PPSSPP's on-screen menus)
- PPSSPP's save states, cheats and per-game settings

## Controls

| Action | GamePad |
|---|---|
| Cross Circle Square Triangle | B A Y X (positions as on a PSP) |
| L / R | L / R |
| Start / Select | + / − |
| D-pad | D-pad |
| Analog nub | left stick |
| ZL / ZR, stick clicks | free for PPSSPP's mappings (L2/R2, L3/R3) |
| Quit to the Wii U Menu | HOME |

Controls can be remapped in PPSSPP's control settings.

## Building for Wii U

See [BUILDING-WiiU.md](BUILDING-WiiU.md).

## Credits

- **PPSSPP** — Henrik Rydgård and the PPSSPP contributors.
- **The earlier Wii U build of PPSSPP** — aliaspider (2018-2020), and the PowerPC recompiler by Ced2911 (2013) and
  aliaspider, which this build is based on.
- **FFmpeg** — the FFmpeg developers (PSP video and audio decoding).
- **wut** (Wii U toolchain & library) — the devkitPro / wut team.
- **CafeGLSL** — Exzap; compiles PPSSPP's GLSL shaders to GX2 on the console.
- **Wii U build & optimizations** — perfcrash26, with Claude (see below).

Licences and notices for all of these: [THIRD-PARTY-NOTICES-WiiU.md](THIRD-PARTY-NOTICES-WiiU.md). This is an
independent build, not supported by the PPSSPP project: see the disclaimer in [README.md](../README.md).

## Known issues

See [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md), by build, the latest first.

## More

- [BUILD-NOTES-WiiU.md](BUILD-NOTES-WiiU.md): what's new, by build
- [BENCHES-WiiU.md](BENCHES-WiiU.md): speed per game, by build
- [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md): known issues, by build
- [DESIGN-WiiU.md](DESIGN-WiiU.md): what makes the Wii U build fast, and what's next
- [BUILDING-WiiU.md](BUILDING-WiiU.md): building from source
- [THIRD-PARTY-NOTICES-WiiU.md](THIRD-PARTY-NOTICES-WiiU.md): third-party code and its licences
- [README-PPSSPP.md](README-PPSSPP.md): the original PPSSPP README (other platforms)

## AI / Claude Disclosure

This Wii U build — the PowerPC recompiler work, the GX2 graphics backend, the threading and multi-core layout, the
DMA engine copies, the big-endian fixes, the AX audio, and the build and test tooling — was developed by
perfcrash26 working with **Claude (Anthropic's AI coding assistant, via Claude Code)**. Claude wrote and edited the
code, ran the build-and-test cycles, and analyzed the profiling data; every change was directed and reviewed, and
tested in an emulator and on real hardware (the [build notes](BUILD-NOTES-WiiU.md#experimental) list what is
not yet tested on a console). The PPSSPP emulator is the work of its developers (see Credits).
