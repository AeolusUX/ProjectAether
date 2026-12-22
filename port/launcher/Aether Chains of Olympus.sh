#!/bin/bash

XDG_DATA_HOME=${XDG_DATA_HOME:-$HOME/.local/share}

if [ -d "/opt/system/Tools/PortMaster/" ]; then
  controlfolder="/opt/system/Tools/PortMaster"
elif [ -d "/opt/tools/PortMaster/" ]; then
  controlfolder="/opt/tools/PortMaster"
elif [ -d "$XDG_DATA_HOME/PortMaster/" ]; then
  controlfolder="$XDG_DATA_HOME/PortMaster"
else
  controlfolder="/roms/ports/PortMaster"
fi

source $controlfolder/control.txt
[ -f "${controlfolder}/mod_${CFW_NAME}.txt" ] && source "${controlfolder}/mod_${CFW_NAME}.txt"
get_controls

# Project Aether: God of War: Chains of Olympus (native). The first launch builds the game from your ISO.
# The game reads the gamepad itself and closes on Select + Start, also during a load or a hang.
# gptokeyb2 only adds the firmware's hotkey exit (L3 or Guide on some devices).

GAMEDIR="$(cd "$(dirname "$0")" && pwd)/aethercoo"
# muOS keeps the launchers in ROMS/Ports and the port folders in ports, both at the top of the card
[ -d "$GAMEDIR" ] || GAMEDIR="/$directory/ports/aethercoo"
cd "$GAMEDIR" || { pm_finish; exit 1; }
> "$GAMEDIR/log.txt" && exec > >(tee "$GAMEDIR/log.txt") 2>&1

[ -n "${sdl_controllerconfig:-}" ] && export SDL_GAMECONTROLLERCONFIG="$sdl_controllerconfig"
chmod +x play.sh setup-ui hdpack setup/*.sh tools/bin/* tools/lib/ld-linux-aarch64.so.1 2>/dev/null

$GPTOKEYB2 "aethercoo" &
pm_platform_helper "$GAMEDIR/build/aethercoo"
# play.sh notes the firmware and device in play.log
CFW_NAME="${CFW_NAME:-}" DEVICE_NAME="${DEVICE_NAME:-}" ./play.sh

pm_finish
