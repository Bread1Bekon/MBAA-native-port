#!/bin/sh
# Push mbaa.nro to the homebrew menu's NetLoader and stream the port's log back.
# Usage: tools/nx_push.sh <switch-ip> <logfile> [seconds to keep listening, default 1800]
# Presses Y only if a screenshot shows the homebrew menu (buttons pressed into any other screen do whatever that
# screen does with them). Exit code 2 = the homebrew menu is not showing, nothing was pressed.
# Do not probe the NetLoader port (28280) first: NetLoader takes the probe for the transfer and fails.
cd "$(dirname "$0")/.." || exit 1
python3 - "$1" <<'PY' || exit 2
import sys, os, tempfile
sys.path.insert(0, 'tools')
from nx_remote import Bot
from PIL import Image
f = os.path.join(tempfile.mkdtemp(), 's.jpg')
Bot(sys.argv[1]).shot(f)
im = Image.open(f).convert('RGB')
bar = [im.getpixel((x, 700)) for x in (60, 300, 1200)]        # hbmenu: teal band along the bottom
top = [im.getpixel((x, 300)) for x in (700, 1000, 1200)]      # and a dark panel above it
ok = all(r < 110 and g > 110 and b > 110 for r, g, b in bar) and all(max(p) < 90 for p in top)
if not ok: print('nx_push: the homebrew menu is not on screen - nothing pressed', file=sys.stderr)
sys.exit(0 if ok else 1)
PY
python3 tools/nx_remote.py "$1" seq "click Y; wait 2.5" >/dev/null
docker run --rm --network host -u "$(id -u):$(id -g)" -v "$PWD":/src -w /src devkitpro/devkita64 \
    timeout "${3:-1800}" /opt/devkitpro/tools/bin/nxlink -a "$1" -p mbaacc/mbaacc.nro -s mbaa.nro > "$2" 2>&1
