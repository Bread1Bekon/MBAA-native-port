#!/bin/sh
# From the HOME screen with a game selected: open the homebrew menu through that game (hold R), in application mode.
# Usage: tools/nx_hbmenu.sh <switch-ip>      (checks that button presses arrive first; see nx_hbmenu.py)
exec python3 "$(dirname "$0")/nx_hbmenu.py" "$1"
