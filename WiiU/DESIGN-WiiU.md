# PPSSPP Wii U: how it's fast, and what's next

The Wii U has three PowerPC 750 cores at 1.24 GHz, a Radeon-class GPU (GX2), and a DMA engine. A PSP game needs a
fast CPU for its MIPS code and a lot of per-draw work for its graphics; this build spreads that over all three cores
and moves memory copies off them.

## Optimizations

| Area | What | Effect |
|---|---|---|
| CPU | PPSSPP's IR recompiler with a PowerPC backend, the default since Exp3: it computes exactly what PPSSPP's IR interpreter computes; a few VFPU instructions still fall back to the interpreter; guard pages around the PSP memory window let it wrap a base address once for a run of accesses | God of War 63.5%, slightly ahead of the older recompiler (63.0%) |
| CPU (older, "JIT", CMake `WIIU_LEGACY_JIT`) | PowerPC recompiler (from the earlier Wii U build) with native ALU, branch, load/store, FPU and VFPU code, cheaper block entry/exit and float constants | the emulated CPU stops being the limit in most games |
| CPU registers (older) | the eight hottest MIPS registers stay in fixed PowerPC registers across blocks, written back only around calls out; a guest address's host base is reused within a block | God of War +2.4 points; the recompiled code's work -2 ms a frame |
| PSP memory | the PSP's memory block is kept for the app's lifetime, and the block-transfer write tracking follows it | every boot as fast as the first (a later boot lost about 5 points before Exp3) |
| Code area | recompiled code in the system's code area, written and switched to executable from its own core | the recompiler works under Aroma |
| GPU thread | the PSP's display lists run on core 0, a little ahead of the emulated CPU (lookahead), and inline for light games | graphics work leaves the CPU core |
| Render thread | GX2 calls recorded into a ring and replayed on core 2; a draw's shader and uniform binds travel in its draw record; wakeups rate-limited; new ring cache lines claimed with dcbz instead of fetched from memory | GX2's own cost leaves the graphics core; the line claims: God of War +2 points |
| Vertex decode | PowerPC recompiler for the vertex decoder; big flushes split with the CPU thread while it waits; GPU-side vertex fetch where the format allows | decode work shared with core 1 or moved to the GPU |
| Vertex reuse | vertex data copied for the GPU is reused while the source is unchanged (tracked per memory page and sync point) | repeated copies skipped |
| DMA engine | block transfers and vertex copies on the console's DMA engine, after a per-boot trust check of 300 verified copies | God of War 44% -> 51% |
| Deferred transfers | a block transfer's copy is waited for only where its memory is read or written; until then the emulated CPU is held behind it; vertex data from a copied region is served from one copy | God of War +5 points |
| Textures | lazy texture caching (PPSSPP's own option) on by default | God of War +3 points |
| Depth | the console maps clip depth GL-style; the generated vertex shaders remap it | correct depth (God of War's gray screen) |
| Function hashes | PPSSPP's MIPS function hashes computed the same on a big-endian host, so its per-game replacements and hooks apply | God of War's frame-rate hook works |
| Per-game flags | `compat_wiiu.ini`: God of War at 30 fps with its graphics always on core 0 (the automatic choice kept them inline at 30 fps) | God of War 63.5% -> 100% (Exp4) |

## Where the time goes now

In God of War's combat (Exp2, about 28 ms a frame at 59% speed):

- **GPU thread (core 0):** busy about 23 ms. It is the limit.
- **Emulated CPU (core 1):** works about 15 ms and waits for the GPU thread about 13 ms; the two mostly take turns.
- **Render thread and audio (core 2):** about 7 ms; the core is about 70% idle.

The GPU thread's time is spread thin: draw state, shader and uniform setup, texture checks and vertex work for about
1,400 draws a frame, with no single item above 2 ms. Making the CPU faster now shortens the frame by only about two
thirds of what it saves, because the CPU then waits longer for the GPU thread.

Exp3 measures 63.5% (about 26 ms a frame) on a shorter window, where the older recompiler gives 63.0%; the GPU
thread is still the limit.

Exp4 runs God of War at 30 fps at full speed (16.7 ms per 60 Hz refresh). With its graphics always on core 0, the
emulated CPU (core 1) works about 11 ms and waits for the graphics about 5.6 ms a refresh; the graphics work about
5.5 ms; the render thread (core 2) is idle about 6 ms. With the automatic choice the graphics ran inline at 30 fps,
the CPU's core was busy the whole 19.3 ms, and the game ran at 87%.

## Future work

- **Split the GPU thread's work** over more than one core (core 2 has room), and let the emulated CPU and the
  graphics run at the same time instead of taking turns.
- **The IR recompiler's last interpreted instructions:** VFPU half-float and log/exp conversions (in GTA, NFS and
  Metal Slug).
- **Input:** Pro Controller, Classic Controller and Wii Remote.
- **HOME menu:** give the GPU and memory back while the console's HOME menu is open.
