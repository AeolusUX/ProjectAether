# Settings file

Every setting in the game's menu is saved to `settings.txt` in the game's folder (`ports/aethercoo` or `ports/aethergos`). You can edit it while the game is closed.

The **Visual Effects** choice in the menu sets shadows, blur, glow, smoke and rain together. Changing one of them here shows the effects as Custom in the menu.

| Setting | Values | Default | What it does |
|---|---|---|---|
| `show_fps` | `on`, `off` | `off` | Shows the frame rate and game speed at the top right of the screen |
| `shadows` | `on`, `off` | `off` | Draws the characters' shadows on the ground |
| `blur` | `on`, `off` | `off` | The soft blur the game lays over its picture |
| `glow` | `off`, `subtle`, `full` | `off` | The soft golden glow the game lays over bright places. Subtle makes nearly the same glow in two steps instead of seven and is faster; off is fastest, and the picture is brightened a little instead |
| `hd_textures` | `on`, `off` | `off` | Shows the texture pack in the textures folder, if there is one |
| `smoke` | `full`, `thin` | `thin` | Thin draws less of the thick smoke and dust in some scenes, where they slow the game down |
| `rain` | `on`, `off` | `off` | Ghost of Sparta only: the rain over the ship. Off is a little faster, with fewer stutters in the storm |
| `resolution` | `480x272`, `640x363`, `720x405`, `1024x580`, `1280x725` | `480x272` | 640x363 draws the game sharper, but slower. 720x405 is one and a half times the PSP's width, a little sharper again, and a 16:9 picture (the others keep the PSP's shape, a little narrower). 1024x580 and 1280x725 are for handhelds with a larger screen and a faster graphics chip. On the R36S they are too slow to play |
| `frame_rate` | `30`, `60` | `30` | The most frames a second (**Frame Rate Cap** in the menu). At 60, a scene the handheld can't draw in time settles at a steady 30, and a heavier one at 20, as at 30. Movies stay at 30. Ghost of Sparta from a program without the Vortex fix (a European disc) stays at 30, and the menu says so (see [regions.md](regions.md)) |
| `picture` | `sharp`, `smooth` | `sharp` | Smooth softens the pixel edges |
| `screen` | `original`, `full` | `original` | Original keeps the PSP's shape, with black bars. Full fills the screen and stretches the picture a little |
| `volume` | `0` to `100` | `100` | The game's volume |
| `button_cross`, `button_circle`, `button_square`, `button_triangle`, `button_l`, `button_r`, `button_fast_forward` | `bottom`, `right`, `left`, `top`, `l1`, `r1`, `l2`, `r2`, `l3`, `r3` | PlayStation layout | Which button of the handheld does what |
| `right_stick_roll` | `on`, `off` | `off` | Rolls when you push the right stick, as well as with L1 + R1 + left stick |

## How the file is read

- One setting per line, `name=value`. Spaces around the name and the value, upper or lower case and Windows line ends (CRLF) do not matter. A line starting with `#` is a comment.
- On/off settings also take `1`/`0`, `yes`/`no` and `true`/`false`. `volume` takes a whole number from 0 to 100 and keeps the nearest step of 10.
- A value that is none of these is left out: the setting keeps its default (or its earlier line), and `play.log` names the line. Before, an unknown on/off value turned the setting off, and a volume like `150` or `55x` was taken.
- When a setting is in the file twice, the last line counts. The menu writes the value back into every line of that setting and leaves the other lines alone.

## What goes over the file

For tests, a variable in the environment goes over `settings.txt`: first `AETHER_<name>`, then the older `BIFROST_<name>`, then the file, then the default.

| Variable | Values | What it does |
|---|---|---|
| `AETHER_OSD`, `BIFROST_OSD` | `1`/`0`, `on`/`off` | The frame rate display, whatever `show_fps` says. Another value is left out and logged |
| `AETHER_LIFT`, `BIFROST_LIFT` | `gain,gamma` or `red,green,blue,gamma`, each above 0 and below 8 | How much the picture is brightened with the glow off. The launcher gives Ghost of Sparta its own unless one of them is set. Another value is left out and logged |

The settings file, the texture pack, whether 60 fps is allowed and the game's identity are the launcher's: `play.sh` sets them for every start (`BIFROST_SETTINGS`, `AETHER_HD` and `BIFROST_HD`, `AETHER_30_ONLY`, `AETHER_GAME_ID`), so a variable left in the environment does not change them. The thread and timing switches it passes (`BIFROST_GE_THREAD`, `BIFROST_GL_THREAD`, `BIFROST_MULTITEX`, `BIFROST_PRESENT_THREAD`, `BIFROST_FLIP_VBLANKS`, `BIFROST_AUDIO_STRETCH`) are the tested set and are fixed there too.
