# PPSSPP Wii U: benches

Speed measured on a Wii U with an automated benchmark build of the same code (not part of this repository), with
the default settings. Each game starts from a save state, plays a scripted path, and is measured over 10 to 20
seconds; 100% = PSP speed (the speed is held at 100%, so a game at full speed shows about 100%).

- Known problems per game: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md)

## v1.20.4-Exp4

Measured over 600 frames right after each save state loads, as in Exp3. The save states are the same scenes as
Exp3's, saved again for the current save state format.

| Game | Speed | Scene | Notes |
|---|---|---|---|
| Need for Speed: Most Wanted 5-1-0 | 100% | race | |
| Metal Slug XX | 100% | gameplay | |
| Grand Theft Auto: Vice City Stories | 100% | walking, camera turning | |
| God of War: Ghost of Sparta | 100% | combat | at 30 fps (the Wii U default); 100.1% over 1,800 frames after 300 |

## v1.20.4-Exp3

God of War is measured over 600 frames right after its save state loads (a shorter, steadier window than Exp2's);
on this window the older recompiler measures 63.0% in the same build.

| Game | Speed | Scene | Notes |
|---|---|---|---|
| Need for Speed: Most Wanted 5-1-0 | 100% | race | |
| Metal Slug XX | 100% | gameplay | |
| Grand Theft Auto: Vice City Stories | 100% | walking, camera turning | lowest 99.8% |
| God of War: Ghost of Sparta | 63.5% | combat | IR recompiler; 63.2-63.7% over 6 windows in 3 boots, 7 boots in a row with game switches |

## v1.20.4-Exp2

| Game | Speed | Scene | Notes |
|---|---|---|---|
| Need for Speed: Most Wanted 5-1-0 | 100% | race | |
| Metal Slug XX | 100% | gameplay | |
| Grand Theft Auto: Vice City Stories | 100% | walking, camera turning | lowest 99.5% |
| God of War: Ghost of Sparta | 59% | combat | the heaviest scene tested; 58.7-59.1% over two runs |

## v1.20.4-Exp1

| Game | Speed | Scene | Notes |
|---|---|---|---|
| Need for Speed: Most Wanted 5-1-0 | 100% | race | |
| Metal Slug XX | 100% | gameplay | |
| Grand Theft Auto: Vice City Stories | 97% | walking, camera turning | lowest 92% |
| God of War: Ghost of Sparta | 51% | combat | the heaviest scene tested |

## God of War over the build's history

Same combat scene from a save state with a scripted fight, measured on the console (except the first row). Numbers
from different builds are about 1 point apart from boot to boot. Each build's own number is taken from development
builds of the same code.

| Step | GoW combat |
|---|---|
| Earlier build (PPSSPP ~1.10 base), first console runs, opening scene (not the same scene) | about 21-24% |
| v1.20 build, first run with the 3D drawn | 21% |
| Lazy texture caching | 26% |
| GE commands run on their own core, ahead of the CPU | 30% |
| Block-transfer copies with OSBlockMove, big ones split with a second core | 31% |
| Vertices fetched by the GPU straight from PSP memory | 35% |
| Float weights and 16-bit colours fetched by the GPU too | 39% |
| Profiling hooks out of the shipped paths, link-time optimization | 44% |
| Block transfers and vertex copies on the DMA engine | 51% |
| Packed render records, GX2 signal interval (Exp1 defaults) | 50% |
| Render ring claims its cache lines (dcbz) | 51% (Exp1) |
| Block transfers waited for only where their memory is read | 55% |
| Vertex data from block-transfer regions served from one copy | 56% |
| Float load runs compiled together | 56% (no change) |
| Hot MIPS registers kept in PowerPC registers, guest addresses reused | 59% (Exp2) |
| IR recompiler with a PowerPC backend as the default; write tracking fixed for later boots | 63.5% (Exp3, shorter window) |
| PPSSPP's function hooks applied (big-endian hash fix); 30 fps by default; graphics always on their own core | 100% (Exp4) |

On the DMA engine row: moving only block transfers to the engine was slower (the CPU then read the copied vertices
from cold memory); the gain came when the vertex copies moved to the engine too.
