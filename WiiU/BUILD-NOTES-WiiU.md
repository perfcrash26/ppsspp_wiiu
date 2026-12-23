# PPSSPP Wii U: build notes

By build, the latest first. Speed per game: [BENCHES-WiiU.md](BENCHES-WiiU.md); known issues: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md).

## v1.20.4-Exp4

God of War: Ghost of Sparta at full speed in combat (100%, from 63.5%), at 30 fps.

- **PPSSPP's per-game function replacements and hooks** now apply on the Wii U. They match game code by a hash
  that came out wrong on a big-endian console, so none had applied before (among them God of War's frame-rate
  hook).
- **God of War: Ghost of Sparta** (every region and the demo) runs at 30 fps by default on the Wii U (PPSSPP's
  `FramerateHack30`), with its graphics always on their own core (`GEWorkerAlways`, new): at 30 fps the automatic
  choice kept them on the CPU's core. 100% on the console, against 88% with the automatic choice.
- **`compat_wiiu.ini`:** the Wii U's per-game flags, loaded after PPSSPP's `compat.ini` and listing only what
  differs from it. Any flag can be turned off with `IgnoreCompatSettings` (see the
  [README](README-WiiU.md#per-game-settings-for-the-wii-u)).
- **Startup screen:** the version, the Exp level and the credits.
- **Fixes:** the IR recompiler and the IR interpreter apply the game's FPU rounding mode and flush-to-zero; the
  PowerPC emitter's float compares write the right condition field; the vertex decoder recompiler falls back to
  the C decoder when its code area is full, instead of writing past it; helper threads are moved to their cores
  from another thread (the console refuses to move a running thread itself).

### Experimental

In Exp4 but not yet tested on a console (unchanged from Exp1):

- **The pause menu** (save states, settings changes in a game) and PPSSPP's other menus beyond the game browser.
- **Rendering resolution above 1x**, post-processing shaders and texture upscaling.

## v1.20.4-Exp3

A new default CPU recompiler and a fix for later game boots: God of War: Ghost of Sparta's combat at about 63.5%
(measured over a shorter window than Exp2's 59%; the older recompiler gives 63.0% on the same window).

- **IR recompiler with a PowerPC backend, now the default:** PPSSPP's own IR, compiled to PowerPC ("IR JIT" in the
  CPU core setting). It computes exactly what PPSSPP's IR interpreter computes (the same memory hashes in a God of
  War run, checked in an emulator). A few VFPU instructions (half-float and log/exp conversions) still go through the IR
  interpreter. The older recompiler is built only with the CMake option `WIIU_LEGACY_JIT` (then it is "JIT").
- **Every boot as fast as the first:** after a game was stopped, the next boot could lose about 5 points in God of
  War. The PSP memory block is now kept for the app's lifetime, and the tracking of what block transfers wrote
  (behind the vertex copy reuse) follows the block if it ever moves. Measured on the console over 7 boots in a row
  with game switches.
- **Save states** use PPSSPP's standard recompiler section, so they load across CPU cores and builds; states from
  earlier Wii U builds still load.
- **Guard pages** on both sides of the PSP memory window map the window's other end, so the IR recompiler can
  wrap a base address once for a run of loads and stores instead of on every access.
- **Stopping a game:** the graphics queue forgets the stopped GPU thread, so a new one at the same address doesn't
  inherit its stack range; GPU memory freed in a frame is freed only after the GPU has finished with it.

### Experimental

In Exp3 but not yet tested on a console (unchanged from Exp1):

- **The pause menu** (save states, settings changes in a game) and PPSSPP's other menus beyond the game browser.
- **Rendering resolution above 1x**, post-processing shaders and texture upscaling.

## v1.20.4-Exp2

Speed work on Exp1: God of War: Ghost of Sparta's combat from 51% to about 59%.

- **Deferred block transfers:** a block transfer on the DMA engine no longer makes the GPU thread wait for the copy
  right away. The thread waits only when something reads or writes the copied memory: a display list, vertices,
  indices, textures, CLUTs or framebuffer uploads. Until then, the emulated CPU is held back so it can't run past a
  transfer that hasn't landed. God of War +3.6 points.
- **Block-transfer mirrors:** vertex data the GPU fetches from a region a block transfer wrote is served from one
  copy of that region, instead of a copy per draw (DMA engine calls for vertex copies from ~274 to ~66 a frame).
  God of War +1.7 points.
- **CPU recompiler:** the eight hottest MIPS registers (a0-a3, s0, s1, sp, ra) stay in fixed PowerPC registers across
  blocks and are written back only around calls out of recompiled code. A guest address's host base is kept for
  later loads and stores off the same register in a block. Runs of float loads off one base are compiled together.
  God of War +2.4 points.

### Experimental

In Exp2 but not yet tested on a console (unchanged from Exp1):

- **The pause menu** (save states, settings changes in a game) and PPSSPP's other menus beyond the game browser.
- **Rendering resolution above 1x**, post-processing shaders and texture upscaling.

## v1.20.4-Exp1

The first experimental Wii U build on PPSSPP 1.20: a native app built to use the Wii U's three cores, its
GPU and its DMA engine.

- **CPU recompiler:** the PowerPC recompiler of the earlier Wii U build (PPSSPP 1.9), moved to 1.20, with native
  integer, branch, load/store, FPU and VFPU instructions, cheaper block entry and exit, and a block size limit so a
  huge block can't run past the code area. Its code lives in the system's code area, switched between writable and
  executable on the core that owns it.
- **Graphics:** a GX2 backend for PPSSPP's GPU code. The PSP's display lists run on their own thread (core 0) a
  little ahead of the CPU; GX2 calls are recorded and replayed by a render thread (core 2), which claims new ring
  cache lines with dcbz; the vertex decoder has its own PowerPC recompiler; vertex data can be fetched by the GPU
  directly; repeated vertex copies are reused.
- **DMA engine:** the PSP's block transfers and the vertex copies to the GPU go to the console's DMA engine. Each
  boot, the engine's first 300 copies are checked against a CPU copy before it is trusted.
- **Depth:** the console maps clip depth differently from what PPSSPP expects; the generated shaders remap it (God
  of War's gray screen).
- **Stability:** zero-count draws, which hang the console's GPU, are skipped; GPU memory is freed only after the GPU
  is done with it; uniform data no longer wraps over blocks still in use; memory barriers between the threads work
  on PowerPC.
- **Big-endian fixes** across the emulator: HLE structures in PSP memory, ELF/PBP loading, PRX keys, VFPU tables,
  decoded colours and texels, UI atlases.
- **Audio** through the console's audio hardware (AX).
- **Display** on the TV and the GamePad at once.

### Experimental (Exp1)

In Exp1 but not yet tested on a console:

- **The pause menu** (save states, settings changes in a game) and PPSSPP's other menus beyond the game browser.
- **Rendering resolution above 1x**, post-processing shaders and texture upscaling.

Tested on a console: a plain launch (menus with their fonts, the game browser, starting a game, HOME to quit),
and God of War: Ghost of Sparta, Need for Speed: Most Wanted 5-1-0, Metal Slug XX and Grand Theft
Auto: Vice City Stories, started from save states, with the speed work measured on each.
