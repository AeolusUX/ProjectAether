# muOS

muOS support is new. *Chains of Olympus* was tested on a TrimUI Brick Pro with muOS 2606.0 (setup, picture, sound,
buttons, first fight). On other handhelds, treat the first runs as tests and keep `play.log` from each.

## Which handhelds

muOS runs on the same chips as KNULLI's framebuffer builds, and the port starts there the same way: through
the second SDL in `lib/fbdev`, which draws with the GPU driver's own framebuffer EGL. See [knulli.md](knulli.md)
for how that works.

| SoC | Handhelds on muOS | State |
|---|---|---|
| Allwinner H700, Mali-G31 | RG35XX Plus, 2024, H, SP and Pro, RG40XX H and V, RG34XX and RG34XX SP, RG CubeXX | Untested |
| Allwinner H700 | RG28XX | Not supported: the panel is mounted portrait, so the picture would be on its side |
| Allwinner A133P, PowerVR GE8300 | TrimUI Brick, Brick Pro and Smart Pro | Works on the Brick Pro; the others are untested |

The muOS changes in the Dragon's Crown and Odin Sphere ports (the `mugl` forwarder and `PORT_32BIT` for
sound) are for 32-bit games. Project Aether is 64-bit and uses muOS's own 64-bit GPU driver and sound, so
it needs neither.

## Installing

1. PortMaster comes with muOS. Open it once from **Applications** if you haven't yet.
2. Unzip the game's zip on your PC. Put the `.sh` file in `ROMS/Ports` and the `aethercoo` (or `aethergos`)
   folder in `ports`, both at the top of the SD card. Create `ROMS/Ports` if it's missing.
3. Put your US ISO in `ports/aethercoo/gamedata` (or `ports/aethergos/gamedata`).
4. Start the game from **Ports**.

The launcher looks for the game's folder next to itself first, as on dArkOS and KNULLI, and then in
`ports` at the top of the card, as muOS lays it out.

## What to check on the first runs

1. **The setup screen.** The first launch should show the setup screen with its progress bar. If it stays
   black, the setup still runs to its end; `setup-ui.log` says why the screen didn't open. If `setup.log`
   says that xargs has no `-d`, the setup builds with the shell's own job pool instead, which is expected.
2. **The picture.** `play.log` should start with `launcher: display fbdev ... firmware muOS`. The game should
   fill the screen at 640x480, 720x720 (RG CubeXX), 720x480 (RG34XX), 1024x768 (TrimUI Brick) or
   1280x720 (TrimUI Smart Pro).
3. **The buttons.** If Cross and Circle (or Square and Triangle) are swapped, copy `setup/controls.txt` to
   `controls.txt` next to `play.sh` and swap `pad:a` with `pad:b` (or `pad:x` with `pad:y`).
4. **Sound.** muOS plays sound through PipeWire, and the port's SDL reaches it through ALSA, as muOS's own
   menus do. If the game is silent, send `play.log`.
5. **Frame rate**, against the same scene on the R36S.

For a report, send `play.log`, `setup.log`, `setup-ui.log` and `log.txt` from the game's folder, with the
handheld and the muOS version.
