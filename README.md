<p align="center">
  <img src="assets/project-aether.png" alt="Project Aether logo" width="720">
</p>

# Project Aether

Project Aether brings *God of War: Chains of Olympus* and *God of War: Ghost of Sparta* to the R36S and similar Linux handhelds. Both are native ARM64 ports that use OpenGL ES, and each has its own launcher and install folder.

Both ports are in development. Please report issues for either game in the [Project Aether issue tracker](https://github.com/AeolusUX/ProjectAether/issues).

> **Not an official PortMaster port.** Project Aether is independent. It is not affiliated with, endorsed by, or distributed through PortMaster. It uses PortMaster's launcher conventions and controller mapping (`control.txt`) to start from the handheld's **Ports** menu.

The ports install from your own ISOs. The first launch builds the game on the handheld. The packages contain no game files or game code. You can [build the packages](#building) yourself.

### What works

- Transform, skinning and lighting on the graphics chip
- Drawing spread over several CPU threads
- Shaders built in the background and saved between launches
- Installing from an ISO on the first launch, with a progress screen
- Sound that stretches instead of crackling when a scene runs slow
- An optional on-screen frame rate and game speed display
- A [settings menu](#settings) in the game, with the buttons, volume, shadows, blur, glow, smoke and resolution
- Four resolutions, from the PSP's 480x272 up to 1280x725, all in the PSP's shape
- [HD texture packs](#hd-textures-optional) made for PPSSPP, from a folder next to the game

### Known limits

- Frame rates can drop in heavy fights on the R36S.
- Cloth on characters can occasionally flicker.

## Controls

The buttons follow the PlayStation layout by position, whatever letters are printed on them. The launcher finds the controller with PortMaster's mapping.

| Button | Game |
|---|---|
| Bottom, right, left, top | Cross, Circle, Square, Triangle |
| L1, R1 | L, R |
| L1 + R1 + left stick | Roll |
| Hold R2 | Fast forward |
| **FN**, or **L2 + R2** together | Open or close the settings menu |
| **Select + Start** | Close the game. Hold it for a second to close it during a load or if it stops responding |

## Installing

1. Copy `Aether Chains of Olympus.sh` and the `aethercoo` folder from the package into the handheld's `ports` folder. Until December 2026 the folder was called `aether-coo`. The first launch moves your ISO, saves, settings and texture pack from it, then removes it. If something can't be moved, the old folder stays, and `ports/aethercoo/move.log` says what is left.
2. Put your own *Chains of Olympus* ISO (US version, `UCUS98653`) in `ports/aethercoo/gamedata`. CSO files do not work.
3. Plug in the charger and start the game from the **Ports** menu. If the first-launch build is stopped, it continues the next time.

### Settings

Press **FN**, or **L2 + R2** together, in the game to open the settings menu. It also shows the battery level and the time, and can quit the game. The game pauses, changes work at once, and they are saved to `ports/aethercoo/settings.txt`. You can also edit that file while the game is closed.

| Setting | Values | Default | What it does |
|---|---|---|---|
| `show_fps` | `on`, `off` | `off` | Shows the frame rate and game speed at the top right of the screen |
| `shadows` | `on`, `off` | `off` | Draws the characters' shadows on the ground |
| `blur` | `on`, `off` | `off` | The soft blur the game lays over its picture |
| `glow` | `off`, `subtle`, `full` | `off` | The soft golden glow the game lays over bright places. Subtle makes nearly the same glow in two steps instead of seven and is faster; off is fastest, and the picture is brightened a little instead |
| `hd_textures` | `on`, `off` | `off` | Shows the texture pack in the textures folder, if there is one |
| `smoke` | `full`, `thin` | `thin` | Thin draws less of the thick smoke and dust in some scenes, where they slow the game down |
| `rain` | `on`, `off` | `off` | Ghost of Sparta only: the rain over the ship. Off is a little faster, with fewer stutters in the storm |
| `resolution` | `480x272`, `640x363`, `1024x580`, `1280x725` | `480x272` | 640x363 draws the game sharper, but slower. 1024x580 and 1280x725 are for handhelds with a larger screen and a faster graphics chip. On the R36S they are too slow to play |
| `picture` | `sharp`, `smooth` | `sharp` | Smooth softens the pixel edges |
| `screen` | `original`, `full` | `original` | Original keeps the PSP's shape, with black bars. Full fills the screen and stretches the picture a little |
| `volume` | `0` to `100` | `100` | The game's volume |
| `button_cross`, `button_circle`, `button_square`, `button_triangle`, `button_l`, `button_r`, `button_fast_forward` | `bottom`, `right`, `left`, `top`, `l1`, `r1`, `l2`, `r2`, `l3`, `r3` | PlayStation layout | Which button of the handheld does what |
| `right_stick_roll` | `on`, `off` | `off` | Rolls when you push the right stick, as well as with L1 + R1 + left stick |

### HD textures (optional)

The game can use an HD texture pack made for PPSSPP. Packs are not included: you need your own.

1. Close the game.
2. Copy the pack into `ports/aethercoo/textures`, so that `textures.ini` and the folders next to it are in that folder. Copying the pack's whole `UCUS98653` folder there works too.
3. Start the game. A converting screen shows first, then the game starts.
4. Turn on **HD textures** on the Performance page of the settings menu. It is off by default.

The pack is converted once. When you change the pack, the next launch converts only the pictures that changed. You can stop it with Select + Start, and it continues the next time.

To go back to the game's own textures, empty the folder and start the game again.

The pack has to be for the US version (`UCUS98653`), with `hash = quick` in its `textures.ini` and `.png` or `.dds` (DXT5) files. Textures larger than 512 pixels are made smaller. Anything the pack does not cover keeps the game's own texture. `ports/aethercoo/textures.log` lists the pictures that were left out because they are missing or are not real `.png` or `.dds` files.

**Converting on a PC (optional).** [tools/hdpack](tools/hdpack/hdpack.c) is the same converter. On Linux, or in a Linux container:

```sh
gcc -O3 -pthread hdpack.c -lm -o hdpack
./hdpack PACK_FOLDER my-pack.aether
```

`PACK_FOLDER` is the folder with `textures.ini`. Copy only `my-pack.aether` into `ports/aethercoo/textures`, without the pack: it is much smaller to copy, and the handheld has nothing to convert.

## Ghost of Sparta

Install `Aether Ghost of Sparta.sh` and the `aethergos` folder under `ports`.
Put your own US Ghost of Sparta ISO (`UCUS98737`) in `ports/aethergos/gamedata`.
Launch **Aether Ghost of Sparta** from the Ports menu to build it on the handheld.
Its build files, saves, settings, texture packs and logs live under `aethergos`.

## Building

You need a PC with Docker, a gow-psp-recomp checkout and the prebuilt upstream libraries. The libraries are not in this repository.

0. Fetch the C library files the port links against, once: `docker run --rm --platform linux/arm64 -v <repo>:/work/repo -v <inputs>/glibc-2.28:/out debian:buster-slim bash /work/repo/docker/glibc-2.28/get.sh`. They are glibc 2.28 from Debian 10, the same floor as the Dragon's Crown port, so the game also starts on firmwares older than the build container. `package.sh` reads them from `/work/in/glibc-2.28`.
1. Build the runtime as described in [docker/arm64-build](docker/arm64-build/README.md). That build also makes a development binary, which needs the game code generated from your own copy of the game.
2. Run `port/package.sh` in an ARM64 `debian:trixie-slim` container to make the port folder. The folders it expects are listed at the top of the script. It also needs an ARM64 build of upstream's `gow_disc` in `/work/tools-in`.
   Pass `coo` for Chains of Olympus (the default) or `gos` for Ghost of Sparta.
   The port folder follows PortMaster's layout: it holds `port.json`, `gameinfo.xml`, `README.md`, `cover.jpg` and `screenshot.jpg`. For a cover with the box art, put a 640x480 `/work/in/cover-coo.jpg` (or `-gos`) there; without one it is the Aether logo. For the screenshot, put a 640x480 capture from the handheld at `/work/in/screenshot-coo.jpg` (or `-gos`); without one the cover is used. Keep captures out of this repository.
   Use a fresh destination for the selected game. The output directory can contain the other game.
   The Ghost of Sparta build needs upstream's US disc function map and the Vortex fix in `runtime/rt_gamefix.c` from the same checkout.

`port/ui/make-logo.ps1` draws the first-launch logo with a game's name under it.

To try GL-thread affinity, put a line containing `BIFROST_AFFINITY=1` in `test-switches.txt` next to `play.sh`. It is off by default.

## What is in this repository

| Folder | Contents |
|---|---|
| `port/` | The installable port: first-launch setup, its screen, the launcher and the packaging script |
| `runtime/gles/` | The OpenGL ES renderer and the modified runtime |
| `tools/hdpack/` | The texture pack converter, for the handheld and for a PC |
| `docker/arm64-build/` | The ARM64 build for a PC |
| `scripts/stage5/` | The development launcher, and the replay, speed and comparison tools |
| `scripts/stage4/` | Checks for the runtime on its own |
| `scripts/stage3/` | Disc image preparation |
| `scripts/stage2/` | The first graphics and framebuffer probes |
| `scripts/probe-r36s.sh` | Records the handheld's hardware, firmware and runtime environment |

Some code names, file names and settings still start with `bifrost`, the project's earlier name.

Game images, extracted files, generated game code, saves and device logs are kept outside this repository.

## Credits

Project Aether builds on [gow-psp-recomp v1.6.0](https://github.com/DrummingBird1/gow-psp-recomp/tree/0eef207548ad1c4c537d79dd8ad0e6de3b6d280b). This project adds the OpenGL ES renderer, changes to the runtime for the R36S, an ARM64 build that runs on a PC, the first-launch install, and the Ports launcher.

The first-launch screen uses the [Russo One](https://fonts.google.com/specimen/Russo+One) font by Jovanny Lemonad (SIL Open Font License, see [port/ui/RussoOne-OFL.txt](port/ui/RussoOne-OFL.txt)) and [stb_truetype](https://github.com/nothings/stb) by Sean Barrett (public domain). The texture pack converter reads pictures with stb_image, also by Sean Barrett, in the version that comes with [SDL](https://github.com/libsdl-org/SDL). The frame rate display uses [Roboto](https://github.com/googlefonts/roboto-2) by Google (Apache License 2.0, see [runtime/gles/roboto-LICENSE.txt](runtime/gles/roboto-LICENSE.txt)).

## AI assistance

Project Aether is AI-assisted. [AeolusUX](https://github.com/AeolusUX) leads the project, decides what goes into it and tries it out on the handhelds. [Codex](https://openai.com/codex/) by OpenAI and [Claude](https://claude.com/claude-code) by Anthropic are co-contributors: they helped with the code, the testing and the documentation.

Some commits name them as co-authors, but other commits may have had AI help too.

## License

The runtime in `runtime/gles/` includes modified files from gow-psp-recomp, licensed GPL-3.0-or-later. See [runtime/gles/LICENSE](runtime/gles/LICENSE) and [its README](runtime/gles/README.md).

*God of War* belongs to Sony Interactive Entertainment. This project is not affiliated with Sony, and it includes no game files.
