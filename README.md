<p align="center">
  <img src="assets/project-aether.png" alt="Project Aether logo" width="720">
</p>

# Project Aether

Native ARM64 ports of the PSP *God of War* games for the R36S and similar handhelds. *Chains of Olympus* is playable now, and *Ghost of Sparta* is planned. The port runs the game as a recompiled native program instead of through a PSP emulator, and draws with OpenGL ES.

> **Not an official PortMaster port.** Project Aether is independent. It is not affiliated with, endorsed by, or distributed through PortMaster. It uses PortMaster's launcher conventions and controller mapping (`control.txt`) to start from the handheld's **Ports** menu. Please report problems in [this repository's issue tracker](../../issues).

## Status

| Game | State |
|---|---|
| *Chains of Olympus* | Playable, still in development |
| *Ghost of Sparta* | Planned, not started |

Everything below is about *Chains of Olympus*. The game starts from the Ports menu and runs through the menus, the opening movie and the first fights, with sound and controls. Later levels have not been tested.

The port installs from your own ISO: the first launch builds the game on the handheld, which takes 3 to 5 minutes. It contains no game files or game code. There is no download yet, so you need to [build the package](#building) yourself.

| Tested with | |
|---|---|
| Handhelds | R36S (RK3326, Mali-G31, 640x480) and AISLPC AIS (RK3562, Mali-G52, 1024x768) |
| Systems | dArkOS4Clone on the R36S, with the 4.4 and the 5.10 kernel; dArkOS on the AIS, with the 5.10 kernel |
| Game | Chains of Olympus, US version (`UCUS98653`) |

### Speed

On the AIS, the opening fights hold 30 fps at 480x272, 640x363 and 1024x580, and run at about 20 fps at 1280x725 (one run each, 2026-12-14).

On the R36S, the same recorded session on each kernel, one run each, measured on 2026-12-13, before the steady frame rate in heavy fights was added:

| | 4.4 kernel | 5.10 kernel |
|---|---|---|
| Opening movie | 29.5 fps | 29.5 fps |
| Gameplay after the movie | 23.2 fps | 24.9 fps |

The game itself runs at about 97 to 100% of its normal speed. When a scene is too heavy, the picture updates less often instead of the game slowing down. Heavy fights are held at a steady 20 fps. In the recorded session on the 4.4 kernel, dips to 15 fps went from 13% of the heavy frames to 0.6%. This has not been measured on the 5.10 kernel.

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

- Heavy fights run at 20 fps on the R36S.
- The first-launch install has been tested on the R36S with the 4.4 kernel and on the AIS.
- Cloth on characters can occasionally flicker.
- HD texture packs have only been tested in the menus, the opening movie and the first fights.
- Loading a save made on the R36S works. Saving has only been checked in a test that triggers the game's own save.

## Controls

The buttons follow the PlayStation layout by position, whatever letters are printed on them. The launcher finds the controller with PortMaster's mapping.

| Button | Game |
|---|---|
| Bottom, right, left, top | Cross, Circle, Square, Triangle |
| L1, R1 | L, R |
| L1 + R1 + left stick | Roll |
| Hold R2 | Fast forward |
| **FN**, or **L2 + R2** together | Open or close the settings menu |
| **Select + Start** | Close the game |

## Installing

1. Copy `Aether Chains of Olympus.sh` and the `aether-coo` folder from the package into the handheld's `ports` folder.
2. Put your own *Chains of Olympus* ISO (US version, `UCUS98653`) in `ports/aether-coo/gamedata`. CSO files do not work.
3. Plug in the charger and start the game from the **Ports** menu. The first launch takes 3 to 5 minutes. If it is stopped, it continues the next time.

### Settings

Press **FN**, or **L2 + R2** together, in the game to open the settings menu. It also shows the battery level and the time, and can quit the game. The game pauses, changes work at once, and they are saved to `ports/aether-coo/settings.txt`. You can also edit that file while the game is closed.

| Setting | Values | Default | What it does |
|---|---|---|---|
| `show_fps` | `on`, `off` | `off` | Shows the frame rate and game speed at the top right of the screen |
| `shadows` | `on`, `off` | `off` | Draws the characters' shadows on the ground |
| `blur` | `on`, `off` | `on` | The soft blur the game lays over its picture |
| `glow` | `off`, `subtle`, `full` | `subtle` | The soft golden glow the game lays over bright places. Subtle makes nearly the same glow in two steps instead of seven and is faster; off is fastest, and the picture is darker |
| `hd_textures` | `on`, `off` | `on` | Shows the texture pack in the textures folder, if there is one |
| `smoke` | `full`, `thin` | `thin` | Thin draws less of the thick smoke and dust in some scenes, where they slow the game down |
| `resolution` | `480x272`, `640x363`, `1024x580`, `1280x725` | `480x272` | 640x363 draws the game sharper, but slower. 1024x580 and 1280x725 are for handhelds with a larger screen and a faster graphics chip. On the R36S they are too slow to play |
| `picture` | `sharp`, `smooth` | `sharp` | Smooth softens the pixel edges |
| `screen` | `original`, `full` | `original` | Original keeps the PSP's shape, with black bars. Full fills the screen and stretches the picture a little |
| `volume` | `0` to `100` | `100` | The game's volume |
| `button_cross`, `button_circle`, `button_square`, `button_triangle`, `button_l`, `button_r`, `button_fast_forward` | `bottom`, `right`, `left`, `top`, `l1`, `r1`, `l2`, `r2`, `l3`, `r3` | PlayStation layout | Which button of the handheld does what |
| `right_stick_roll` | `on`, `off` | `off` | Rolls when you push the right stick, as well as with L1 + R1 + left stick |

### HD textures (optional)

The game can use an HD texture pack made for PPSSPP. Packs are not included: you need your own.

1. Close the game.
2. Copy the pack into `ports/aether-coo/textures`, so that `textures.ini` and the folders next to it are in that folder. Copying the pack's whole `UCUS98653` folder there works too.
3. Start the game. A converting screen shows first, then the game starts with the new textures.

A pack of 1.2 GB took about 4 minutes on the R36S and 1.5 minutes on the AIS. It is converted once. When you change the pack, the next launch converts only the pictures that changed. You can stop it with Select + Start, and it continues the next time.

To go back to the game's own textures, empty the folder and start the game again.

The pack has to be for the US version (`UCUS98653`), with `hash = quick` in its `textures.ini` and `.png` or `.dds` (DXT5) files. Textures larger than 512 pixels are made smaller. Anything the pack does not cover keeps the game's own texture. `ports/aether-coo/textures.log` lists the pictures that were left out because they are missing or are not real `.png` or `.dds` files.

In the opening fights on the R36S, converted packs ran within about 1 fps of the game's own textures.

**Converting on a PC (optional).** [tools/hdpack](tools/hdpack/hdpack.c) is the same converter. On Linux, or in a Linux container:

```sh
gcc -O3 -pthread hdpack.c -lm -o hdpack
./hdpack PACK_FOLDER my-pack.aether
```

`PACK_FOLDER` is the folder with `textures.ini`. Copy only `my-pack.aether` into `ports/aether-coo/textures`, without the pack: it is much smaller to copy, and the handheld has nothing to convert.

## Building

You need a PC with Docker, a gow-psp-recomp checkout and the prebuilt upstream libraries. The libraries are not in this repository.

1. Build the runtime as described in [docker/arm64-build](docker/arm64-build/README.md). That build also makes a development binary, which needs the game code generated from your own copy of the game.
2. Run `port/package.sh` in an ARM64 `debian:trixie-slim` container to make the port folder. The folders it expects are listed at the top of the script. It also needs an ARM64 build of upstream's `gow_disc` in `/work/tools-in`.

`port/ui/make-logo.ps1` draws the first-launch logo with a game's name under it.

To try GL-thread affinity, put a line containing `BIFROST_AFFINITY=1` in `test-switches.txt` next to `play.sh`. It is off by default. On the R36S beach replay, affinity alone kept game speed near 100% at about 20 FPS, with fewer audio queue underruns and lower FPS than the baseline.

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
