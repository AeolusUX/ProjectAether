# European releases (preview)

Both ports also take the European discs, as upstream gow-psp-recomp has since v1.6.0. They have not been run on a European disc yet, on a handheld or on a PC: please report how they go.

| Game | Package | US | Europe |
|---|---|---|---|
| *Chains of Olympus* | `aethercoo` | `UCUS98653` | `UCES00842` |
| *Ghost of Sparta* | `aethergos` | `UCUS98737` | `UCES01401`, and its v1.01 `UCES01473` |

Put the European ISO in the same `gamedata` folder as the US one would go. With both a US and a European disc there, the US one is used. `setup.log` names the release it built (`game: … (UCES00842, European)`), and so does `build/executable`.

## How a European disc is built

The package carries upstream's Ghidra function map of the US program, which does not fit the European one. For a European disc, `translate.py` finds the functions and jump tables from the program itself (`port/setup/analyze.py`, upstream's `auto_analyze`), and the game's coroutine switch by its code (`detect_co_switch`). Upstream checked this on the US *Chains of Olympus*: built that way, it gave the same game as the build from the map.

What a European build does not have yet:

- **The hot list.** `hot-functions.txt` names US addresses, so every function of a European build is compiled with tcc. Expect a lower frame rate than the US build. A hot list for a European release has to be sampled on a handheld, as the US ones were, or carried over from the US functions by their code.
- **The Vortex fix** (*Ghost of Sparta*). `rt_gos_advance_controller` is made for the US program's addresses, so a European build runs the game's own function, and `setup.log` says the program is `unknown`. The port runs at 30 frames per second by default, where the Vortex's timeline still moves (0.86 ms a frame); with fast forward held through that part, or at 60, it may not end. So `frame_rate=60` stays at 30 for such a program (`play.sh` sets `AETHER_30_ONLY=vortex`, and the menu shows the cap as 30 FPS). Carrying the fix over needs the European program's addresses for the same function.
- **The rain and sea mist switches** (*Ghost of Sparta*). They know those textures by a hash that includes where the game keeps them, which may differ on the European disc. If so, Low keeps the rain.
- **Measured programs.** `executables.txt` lists only the US programs. A line for a European one is added once it is measured from a real disc.

A texture pack for a European release goes in `textures`, or its folder named after the release (`textures/UCES00842`).

## What to check on a first try

1. The first launch finishes. `setup.log` shows `finding the functions from the program itself` and `coroutine switch at 0x…`.
2. The game reaches its menu and a level, with sound and movies.
3. The game's language: European discs have more languages, and the game starts in English.
4. Saving and loading.
5. *Ghost of Sparta*: the Vortex (on the boat, after the helmsman is struck by lightning) ends.

Send `setup.log` and `play.log` with the report.
