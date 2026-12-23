# PPSSPP Wii U: known issues

By build, the latest first. See [README-WiiU.md](README-WiiU.md) for installing and settings, and [BENCHES-WiiU.md](BENCHES-WiiU.md) for speed.

## v1.20.4-Exp4

- **God of War: Ghost of Sparta** runs at 30 fps (full speed). For 60 fps, turn off `FramerateHack30` (see the
  [README](README-WiiU.md#per-game-settings-for-the-wii-u)); the game then runs below full speed. God of War:
  Chains of Olympus has no Wii U settings yet.
- **God of War flicker:** rarely (about 1 frame in 10,000), part of the sky layer flashes dark for a frame.
- **Save states** from Exp1 and Exp2 don't load ("Failure at Jit"); states from Exp3 do.
- **Audio** crackles below full speed: set Settings > Audio > Playback mode to Smooth.
- **IR recompiler:** a few VFPU instructions (half-float and log/exp conversions; used by GTA, NFS and Metal Slug)
  still go through the IR interpreter. Those games run at full speed regardless.
- **Shader compiles:** the first time a game shows a new effect, its shader is compiled on the console, which
  pauses the game briefly. Compiled shaders are kept in `sd:/wiiu/ppsspp/glslcache.bin`.
- **HOME quits** the app at once, without the Wii U HOME menu; save first.
- **GamePad only:** Pro Controllers, Classic Controllers and Wii Remotes aren't read yet.
- **Online features** (HTTPS, ad hoc networking) are not available or not tested.
- **Experimental** (not yet tested on a console): see the [build notes](BUILD-NOTES-WiiU.md#experimental).

## v1.20.4-Exp3

- **God of War: Ghost of Sparta** runs at about 63.5% in combat: the PSP's graphics thread is the limit (see
  [DESIGN-WiiU.md](DESIGN-WiiU.md)).
- **God of War flicker:** rarely (about 1 frame in 10,000), part of the sky layer flashes dark for a frame.
- **Audio** crackles below full speed: set Settings > Audio > Playback mode to Smooth.
- **IR recompiler:** a few VFPU instructions (half-float and log/exp conversions; used by GTA, NFS and Metal Slug)
  still go through the IR interpreter. Those games run at full speed regardless.
- **Version** shows as "unknown" in PPSSPP's menu (also in Exp2): the build doesn't record its version yet.
- **Shader compiles:** the first time a game shows a new effect, its shader is compiled on the console, which
  pauses the game briefly. Compiled shaders are kept in `sd:/wiiu/ppsspp/glslcache.bin`.
- **HOME quits** the app at once, without the Wii U HOME menu; save first.
- **GamePad only:** Pro Controllers, Classic Controllers and Wii Remotes aren't read yet.
- **Online features** (HTTPS, ad hoc networking) are not available or not tested.
- **Experimental** (not yet tested on a console): see the [build notes](BUILD-NOTES-WiiU.md#experimental).

## v1.20.4-Exp2

- **God of War: Ghost of Sparta** runs at about 59% in combat: the PSP's graphics thread is the limit (see
  [DESIGN-WiiU.md](DESIGN-WiiU.md)).
- **Shader compiles:** the first time a game shows a new effect, its shader is compiled on the console, which
  pauses the game briefly. Compiled shaders are kept in `sd:/wiiu/ppsspp/v120/glslcache.bin`.
- **HOME quits** the app at once, without the Wii U HOME menu; save first.
- **GamePad only:** Pro Controllers, Classic Controllers and Wii Remotes aren't read yet.
- **Online features** (HTTPS, ad hoc networking) are not available or not tested.
- **Experimental** (not yet tested on a console): see the [build notes](BUILD-NOTES-WiiU.md#experimental).

## v1.20.4-Exp1

- **God of War: Ghost of Sparta** runs at about half speed in combat: the PSP's graphics thread is the limit (see
  [DESIGN-WiiU.md](DESIGN-WiiU.md)).
- **Grand Theft Auto: Vice City Stories** dips to about 92% in busy scenes.
- **Shader compiles:** the first time a game shows a new effect, its shader is compiled on the console, which
  pauses the game briefly. Compiled shaders are kept in `sd:/wiiu/ppsspp/v120/glslcache.bin`.
- **HOME quits** the app at once, without the Wii U HOME menu; save first.
- **GamePad only:** Pro Controllers, Classic Controllers and Wii Remotes aren't read yet.
- **Online features** (HTTPS, ad hoc networking) are not available or not tested.
- **Experimental** (not yet tested on a console): see the [build notes](BUILD-NOTES-WiiU.md#experimental).
