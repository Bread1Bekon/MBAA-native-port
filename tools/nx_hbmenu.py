#!/usr/bin/env python3
"""From the HOME screen with the first game tile selected: open the homebrew menu through that game (R held),
in application mode.   Usage: nx_hbmenu.py <switch-ip>

Before the A press that starts the game it proves that presses arrive: the selection is moved one tile right and
back, with a screenshot check each time. (If R were lost and A arrived, the real game would start instead.)
sys-botbase's controller is detached first: one left over from before the console slept takes no input at all.
Stops without pressing A if anything is not as expected. Exit code 0 = the homebrew menu is showing."""
import sys, os, time, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nx_remote import Bot
from nx_dbi import is_hbmenu, is_home
from PIL import Image

def shot(b):
    f = os.path.join(tempfile.mkdtemp(), 's.jpg'); b.shot(f); return Image.open(f).convert('RGB')
def selected(im):          # which game tile (0 or 1) has the bright selection frame along its top edge
    def ring(x):
        for y in range(182, 196):
            r, g, bl = im.getpixel((x, y))
            if bl > 150 and g > 140 and r < bl - 40: return True
        return False
    a, c = ring(235), ring(505)
    return 0 if a and not c else 1 if c and not a else -1

b = Bot(sys.argv[1])
b.cmd('detachController'); time.sleep(1.5)       # a controller left over from before the console slept takes no input
im = shot(b)
if not is_home(im) or selected(im) != 0: sys.exit('HOME with the first tile selected is not showing - nothing pressed')
b.click('DRIGHT', hold=0.15, gap=1.0)
if selected(shot(b)) != 1: sys.exit('the selection did not move right: presses are not arriving - stopping')
b.click('DLEFT', hold=0.15, gap=1.0)
im = shot(b)
if not is_home(im) or selected(im) != 0: sys.exit('the selection did not come back to the first tile - stopping')
print('presses arrive; opening the homebrew menu', flush=True)
b.cmd('press R'); time.sleep(1.0)
b.click('A', hold=0.15, gap=2.5)
b.click('A', hold=0.15, gap=10)
b.cmd('release R'); time.sleep(1.5)
ok = is_hbmenu(shot(b))
print('homebrew menu showing:', ok)
sys.exit(0 if ok else 1)
