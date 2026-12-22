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
   The Ghost of Sparta build needs upstream's US disc function map and the Vortex fix in `runtime/rt_gamefix.c` from the same checkout.

`port/ui/make-logo.ps1` draws the first-launch logo with a game's name under it.

## Display and controls on other firmwares

`play.sh` uses `lib/fbdev/libSDL3.so.0` when there is a `/dev/fb0` and no connected KMS/DRM display, as on KNULLI's H700 and A133 builds and on muOS, and writes which one it chose to the first line of `play.log`. `AETHER_FBDEV=1` or `0` decides it instead.

A `controls.txt` next to `play.sh` replaces the package's `setup/controls.txt` (`setup/controls-knulli.txt` on KNULLI), and an update of the port leaves it alone. It is for handhelds whose button mapping comes out swapped.

On PowerVR the renderer passes each draw's parameters in a storage block instead of a buffer texture, because the driver otherwise starts the GPU once per batch. `BIFROST_PAR_SSBO=0` or `1` decides it instead.

## Test switches

To try GL-thread affinity, put a line containing `BIFROST_AFFINITY=1` in `test-switches.txt` next to `play.sh`. It is off by default.

In *Ghost of Sparta*, a line `BIFROST_MIST_SWITCH=1` in that file adds test choices to Visual Effects: Low with the rain, Low without the sea mist, and Low without both.

## What is in this repository

| Folder | Contents |
|---|---|
| `port/` | The installable port: first-launch setup, its screen, the launcher and the packaging script |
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
