<p align="center">
  <img src="assets/project-aether.png" alt="Project Aether logo" width="720">
</p>

# Project Aether

Play *God of War: Chains of Olympus* and *God of War: Ghost of Sparta* on the R36S and similar Linux handhelds. Both are native ports, not emulation, and start from the handheld's **Ports** menu.

You need your own copy of each game. The downloads contain no game files.

> **Not an official PortMaster port.** Project Aether is independent and not affiliated with PortMaster. It uses PortMaster's launcher conventions to start from the **Ports** menu.

## Download

Get the zips from the [Releases](https://github.com/AeolusUX/ProjectAether/releases) page:

- `aethercoo.zip`: *Chains of Olympus*
- `aethergos.zip`: *Ghost of Sparta*

Your handheld needs a 64-bit firmware. The ports are tested on dArkOS. KNULLI and muOS support are new, tested so far on one handheld each (RG CubeXX and TrimUI Brick Pro): see [docs/knulli.md](docs/knulli.md) and [docs/muos.md](docs/muos.md).

## Installing

1. Unzip the game's zip into the handheld's `ports` folder. On KNULLI it is `roms/ports`, and PortMaster has to be installed first. On muOS the `.sh` file goes in `ROMS/Ports` and the game's folder in `ports`, both at the top of the card.
2. Put your own US ISO in the game's `gamedata` folder:
   - *Chains of Olympus* (`UCUS98653`): `ports/aethercoo/gamedata`
   - *Ghost of Sparta* (`UCUS98737`): `ports/aethergos/gamedata`

   The European discs (`UCES00842`, and `UCES01401` or `UCES01473`) go in the same folders. They are a preview, not yet tried on a European disc: see [docs/regions.md](docs/regions.md).
3. Plug in the charger and start the game from the **Ports** menu. The first launch sets up the game, which takes a few minutes. If it's stopped, it continues the next time.

CSO files do not work.

## Controls

The buttons follow the PlayStation layout by position, whatever letters are printed on them.

| Button | Game |
|---|---|
| Bottom, right, left, top | Cross, Circle, Square, Triangle |
| L1, R1 | L, R |
| L1 + R1 + left stick | Roll |
| Hold R2 | Fast forward |
| **FN**, or **L2 + R2** together | Settings menu |
| **Select + Start** | Close the game. Hold it for a second during a load |
| Start or Cross during a movie | Skip the movie |

## Settings

Press **FN**, or **L2 + R2**, in the game to open the settings menu. The game pauses, and changes work at once.

**Visual Effects** picks how much the game draws:

| Effects | What you get |
|---|---|
| Low (default) | The fastest. No shadows, blur or glow, and lighter smoke. The picture is brightened to make up for the glow. In *Ghost of Sparta*, no rain over the ship |
| Medium | Blur and a lighter glow |
| High | Everything the game draws, including shadows |

The menu also has the resolution, a 30 or 60 FPS cap, picture filter, screen shape, volume, button layout and a frame rate display. Every setting is listed in [docs/settings.md](docs/settings.md).

## HD textures

The games can use HD texture packs made for PPSSPP. Packs are not included.

1. Close the game.
2. Copy the pack into the game's `textures` folder, so that `textures.ini` is in that folder.
3. Start the game. The pack is converted once, which takes a while.
4. Turn on **HD Texture Pack** in the settings menu.

What a pack needs, and how to convert it on a PC, is in [docs/hd-textures.md](docs/hd-textures.md).

## Documentation

- [Settings file](docs/settings.md): every setting and its values
- [HD texture packs](docs/hd-textures.md): what a pack needs, and converting it on a PC
- [Building and development](docs/building.md): building the packages, test switches and the repository layout
- [KNULLI](docs/knulli.md): which handhelds, how it starts there, and what to check on a first try
- [muOS](docs/muos.md): the same for muOS
- [European releases](docs/regions.md): the preview, what it lacks so far, and what to check

## Problems

Please report problems in the [issue tracker](https://github.com/AeolusUX/ProjectAether/issues). Each game's folder has a `play.log` that helps.

## Credits

Project Aether builds on [gow-psp-recomp v1.6.0](https://github.com/DrummingBird1/gow-psp-recomp/tree/0eef207548ad1c4c537d79dd8ad0e6de3b6d280b). This project adds the OpenGL ES renderer, changes to the runtime for the R36S, an ARM64 build that runs on a PC, the first-launch install, and the Ports launcher.

The first-launch screen uses the [Russo One](https://fonts.google.com/specimen/Russo+One) font by Jovanny Lemonad (SIL Open Font License, see [port/ui/RussoOne-OFL.txt](port/ui/RussoOne-OFL.txt)) and [stb_truetype](https://github.com/nothings/stb) by Sean Barrett (public domain). The texture pack converter reads pictures with stb_image, also by Sean Barrett, in the version that comes with [SDL](https://github.com/libsdl-org/SDL). The frame rate display uses [Roboto](https://github.com/googlefonts/roboto-2) by Google (Apache License 2.0, see [runtime/gles/roboto-LICENSE.txt](runtime/gles/roboto-LICENSE.txt)).

## AI assistance

Project Aether is AI-assisted. [AeolusUX](https://github.com/AeolusUX) leads the project, decides what goes into it and tries it out on the handhelds. [Codex](https://openai.com/codex/) by OpenAI and [Claude](https://claude.com/claude-code) by Anthropic are co-contributors: they helped with the code, the testing and the documentation.

Some commits name them as co-authors, but other commits may have had AI help too.

## License

The runtime in `runtime/gles/` includes modified files from gow-psp-recomp, licensed GPL-3.0-or-later. See [runtime/gles/LICENSE](runtime/gles/LICENSE) and [its README](runtime/gles/README.md).

*God of War* belongs to Sony Interactive Entertainment. This project is not affiliated with Sony, and it includes no game files.
