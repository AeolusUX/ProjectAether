# Building and development

You need a PC with Docker, a gow-psp-recomp checkout and the prebuilt upstream libraries. The libraries are not in this repository.

0. Fetch the C library files the port links against, once: `docker run --rm --platform linux/arm64 -v <repo>:/work/repo -v <inputs>/glibc-2.28:/out debian:buster-slim bash /work/repo/docker/glibc-2.28/get.sh`. They are glibc 2.28 from Debian 10, the same floor as the Dragon's Crown port, so the game also starts on firmwares older than the build container. `package.sh` reads them from `/work/in/glibc-2.28`.
   Fetch the reference userspace the package is checked against, once: `docker run --rm --platform linux/amd64 -v <repo>:/work/repo -v <inputs>/abi-ref:/out debian:buster-slim bash /work/repo/docker/abi-ref/get.sh`. It is Debian 10's arm64 glibc, libstdc++ (GCC 8) and libgcc_s, used only by `port/abi-check.sh`, never shipped. `package.sh` reads it from `/work/in/abi-ref` and stops when a program or library of the package, with either SDL, or a game linked as the handheld links it, needs a symbol version that userspace lacks; it also checks that the build tools find everything in `tools/lib`.
1. Build the runtime as described in [docker/arm64-build](../docker/arm64-build/README.md). That build also makes a development binary, which needs the game code generated from your own copy of the game.
2. Build the second SDL, for KNULLI's framebuffer handhelds, once: `docker run --rm --platform linux/arm64 -v <repo>:/work/repo -v <inputs>:/work/in debian:trixie-slim bash /work/repo/docker/sdl3-fbdev/build.sh`. It is SDL 3.4.16 with the video driver in `docker/sdl3-fbdev/sdl3-mali-fbdev.patch`, linked for glibc 2.28, and it lands in `/work/in/sdl3-fbdev`, where `package.sh` takes it from. See [knulli.md](knulli.md).
3. Run `port/package.sh` in an ARM64 `debian:trixie-slim` container to make the port folder. The folders it expects are listed at the top of the script. It also needs an ARM64 build of upstream's `gow_disc` in `/work/tools-in`.
   Pass `coo` for Chains of Olympus (the default) or `gos` for Ghost of Sparta.
   The port folder follows PortMaster's layout: it holds `port.json`, `gameinfo.xml`, `README.md`, `cover.jpg` and `screenshot.jpg`. For a cover with the box art, put a 640x480 `/work/in/cover-coo.jpg` (or `-gos`) there; without one it is the Aether logo. For the screenshot, put a 640x480 capture from the handheld at `/work/in/screenshot-coo.jpg` (or `-gos`); without one the cover is used. Keep captures out of this repository.
   Use a fresh destination for the selected game. The output directory can contain the other game.
   The Ghost of Sparta build needs upstream's US disc function map from the same checkout. The Vortex fix is this repository's `runtime/gamefix/rt_gamefix.c`, a copy of upstream's that checks every guest address before it writes; `port/gamefix-pin.sh` stops the package when the upstream checkout is not the one that copy was made from (see below).

## The Vortex fix and the known programs

*Ghost of Sparta*'s Vortex needs the runtime's own version of one game function (`rt_gos_advance_controller`, upstream issues #51 to #66). It reads and writes the game's objects at fixed places, so it is only right for the program it was checked against:

- `port/setup/executables.txt` lists the programs by game ID and the SHA-256 of the decrypted `EBOOT.BIN`, as `gow_disc --decrypt-eboot` writes it. `translate.py` puts the hook in only for a program listed there; another program of the same game is translated with the game's own function, and `setup.log` says so (`program: UCUS98737 <sha256> known` or `unknown`). Add a line only for a program measured from a real disc. A European release has no line yet, so its build runs without the hook (see [regions.md](regions.md)).
- The hook still checks the controller, the stack, the timeline, its vtable entry, the adjusted pointer and the called function before it writes anything. A state outside the game's memory stops the game with a runtime fault instead (`tests/c/run-gamefix.sh`).
- `port/gamefix-pin.sh <upstream>` checks that upstream's `runtime/rt_gamefix.c` is still the file the copy was made from (gow-psp-recomp 0eef207), that `recomp/runtime_funcs.json` still hooks 0x08A65854 with it, and that Ghidra's fingerprint of FUN_00261854 is unchanged. When upstream changes the file, carry the change over to `runtime/gamefix/rt_gamefix.c`, then update the hash in the script.
- The build records which program and which disc it was made from (`build/executable`, `build/disc`). A different disc file is checked on the next launch: the same program keeps the translation, another program is translated again. `executables.txt` counts in `CODE_VERSION`, so a change to the list translates again too.

`port/ui/make-logo.ps1` draws the first-launch logo with a game's name under it.

## VFPU instructions

Upstream's emitter turns every VFPU instruction into a call to the runtime's interpreter (`rt_vfpu`), which decodes it again each time it runs. `port/setup/vfpu_aot.py` writes the common ones out as C when the game is translated: loads and stores, moves, prefixes, the vector and matrix arithmetic, `vcmp` and `vcmov`. While no prefix is pending they do the same arithmetic in the same order as the interpreter; a pending prefix, and every instruction it doesn't handle, still goes to `rt_vfpu`. `translate.py --vfpu-interp` translates the old way, for A/B tests. `tests/c/run-vfpu-aot.sh` runs every form both ways from random states (gcc -O1, -O0, tcc and the sanitizers) and compares the results bit for bit, with any two NaNs counted as the same.

## Display and controls on other firmwares

`play.sh` uses `lib/fbdev/libSDL3.so.0` when there is a `/dev/fb0` and no connected KMS/DRM display, as on KNULLI's H700 and A133 builds and on muOS, and writes which one it chose to the first line of `play.log`. `AETHER_FBDEV=1` or `0` decides it instead.

A `controls.txt` next to `play.sh` replaces the package's `setup/controls.txt` (`setup/controls-knulli.txt` on KNULLI), and an update of the port leaves it alone. It is for handhelds whose button mapping comes out swapped.

On PowerVR the renderer passes each draw's parameters in a storage block instead of a buffer texture, because the driver otherwise starts the GPU once per batch. `BIFROST_PAR_SSBO=0` or `1` decides it instead.

## When the GPU or a context fails

- A frame's quarter of the mapped buffers is written again only after its fence is signalled. A fence that was not made, a failed wait (a lost context too) or one not done after 10 s is waited for with `glFinish` once; the mapped buffers are then turned off for the rest of the run, and `play.log` says so (`fences that failed` in the end statistics).
- When the GL thread, the shader thread or the present thread cannot take its context, the game goes on without that thread, with the context on the drawing thread again, and `play.log` names the step that failed. If the drawing thread cannot take its own context back, nothing more is drawn and that is logged too.
- A mapped buffer that cannot be made leaves nothing behind: every batch then uploads buffers of its own, as with `BIFROST_NO_ARENA=1`.

## Test switches

To try GL-thread affinity, put a line containing `BIFROST_AFFINITY=1` in `test-switches.txt` next to `play.sh`. It is off by default. It gives the GL thread the last CPU the game may use (`sched_getaffinity`, so a firmware's or cpuset's limits count) and takes only that CPU from the other threads' own masks; with fewer than four allowed CPUs it changes nothing. `play.log` says which CPUs it used.

In *Ghost of Sparta*, a line `BIFROST_MIST_SWITCH=1` in that file adds test choices to Visual Effects: Low with the rain, Low without the sea mist, and Low without both.

## What is in this repository

| Folder | Contents |
|---|---|
| `port/` | The installable port: first-launch setup, its screen, the launcher and the packaging script |
| `runtime/gamefix/` | The Vortex fix for *Ghost of Sparta*, compiled with upstream's runtime headers |
| `tests/` | The regression tests: `bash tests/run-host-tests.sh` (Docker; uses only made-up fixtures) |
| `runtime/gles/` | The OpenGL ES renderer and the modified runtime |
| `tools/hdpack/` | The texture pack converter, for the handheld and for a PC |
| `docker/arm64-build/` | The ARM64 build for a PC |
| `docker/sdl3-fbdev/` | The SDL for framebuffer handhelds (KNULLI on the H700 and A133, muOS): its video driver patch and build |
| `scripts/stage5/` | The development launcher, and the replay, speed and comparison tools |
| `scripts/stage4/` | Checks for the runtime on its own |
| `scripts/stage3/` | Disc image preparation |
| `scripts/stage2/` | The first graphics and framebuffer probes |
| `scripts/probe-r36s.sh` | Records the handheld's hardware, firmware and runtime environment |

Some code names, file names and settings still start with `bifrost`, the project's earlier name.

Game images, extracted files, generated game code, saves and device logs are kept outside this repository.

## Moving from the old folder

Until December 2026 the Chains of Olympus folder was called `aether-coo`. The first launch of the current version moves your ISO, saves, settings and texture pack from it, then removes it. If something can't be moved, the old folder stays, and `ports/aethercoo/move.log` says what is left.
