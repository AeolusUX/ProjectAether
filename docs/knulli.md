# KNULLI

KNULLI support is new. It has been built and tried in an emulator, not yet on a handheld, so treat
the first runs as tests and keep `play.log` from each.

## Which handhelds

| SoC | Handhelds on KNULLI | How the picture gets to the screen | State |
|---|---|---|---|
| Allwinner H700, Mali-G31 | RG35XX Plus, 2024, H and SP, RG40XX H and V, RG34XX, RG CubeXX | Framebuffer, through the Mali driver's own EGL | Untested |
| Allwinner H700 | RG28XX | The same, but the panel is mounted portrait | Not supported: the picture would be on its side |
| Allwinner A133, PowerVR GE8300 | TrimUI Brick, TrimUI Smart Pro | Framebuffer, through the PowerVR driver's EGL | Untested |
| Rockchip RK3566 | Miyoo Flip | KMS/DRM, as on dArkOS | Untested |

KNULLI's H700 and A133 builds have no KMS/DRM display. KNULLI patches a `mali` framebuffer driver into
its own SDL2, and the SDL3 the port ships has no such driver, so the port could not open a window there.
The package now carries a second SDL3 in `lib/fbdev`: the same SDL 3.4.16 with a framebuffer driver
(`docker/sdl3-fbdev/sdl3-mali-fbdev.patch`). `play.sh` picks it by itself when there is a `/dev/fb0`
and no connected KMS/DRM display, and the first line of `play.log` says which one it used:

```
launcher: display fbdev, controls setup/controls.txt, firmware knulli, device ...
```

dArkOS and the other KMS firmwares keep the SDL they had.

## Installing

1. Install PortMaster on KNULLI first, if it isn't there yet.
2. Unzip the game's zip into `roms/ports` on the card (`/userdata/roms/ports` over SSH).
3. Put your US ISO in `roms/ports/aethercoo/gamedata` (or `aethergos/gamedata`).
4. Start the game from **Ports**. If it isn't in the list, update the game lists in EmulationStation.

To try the change on a port that is already installed, without setting it up again: copy the new
`play.sh` over `ports/aethercoo/play.sh`, and the framebuffer SDL to `ports/aethercoo/lib/fbdev/libSDL3.so.0`.
The game isn't built again, because its `VERSION` file stays the same.

## What to check on the first runs

1. **The setup screen.** The first launch should show the setup screen with its progress bar. If it stays
   black, the setup still runs to its end; `setup-ui.log` says why the screen didn't open.
2. **The picture.** The game should fill the screen the way it does on dArkOS, at 640x480, 720x720
   (RG CubeXX), 720x480 (RG34XX) or 1024x768 (TrimUI).
3. **The buttons.** On the RG CubeXX and RG35XX H, the Dragon's Crown port found that KNULLI's button
   mapping swaps the face buttons. If Cross and Circle (or Square and Triangle) are swapped here too,
   copy `setup/controls.txt` to `controls.txt` next to `play.sh` and swap `pad:a` with `pad:b` (or
   `pad:x` with `pad:y`). That file replaces the package's buttons and an update leaves it alone.
4. **Sound and frame rate**, against the same scene on the R36S.

For a report, send `play.log`, `setup.log`, `setup-ui.log` and `log.txt` from the game's folder,
with the handheld and the KNULLI version.

## Switches

- `AETHER_FBDEV=1` in the environment forces the framebuffer SDL, `AETHER_FBDEV=0` the normal one.
- `SDL_MALI_NULL_WINDOW=1` or `0` overrides how the framebuffer driver hands its window to EGL. It is
  set by itself: NULL with the PowerVR driver (when `/dev/pvrsrvkm` exists), the framebuffer's size with Mali.
