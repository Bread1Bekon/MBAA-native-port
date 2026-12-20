#!/bin/sh
# From the HOME screen with a game selected: open the homebrew menu through that game (hold R), in application mode.
# Usage: tools/nx_hbmenu.sh <switch-ip>
exec python3 "$(dirname "$0")/nx_remote.py" "$1" seq "hold R; wait 0.3; click A; wait 2.5; click A; wait 10; release R; wait 1"
