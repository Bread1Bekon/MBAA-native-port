#!/usr/bin/env python3
"""Start or stop DBI's MTP responder from the PC, so files on the SD card can be read over USB.

  nx_dbi.py <switch-ip> start    the homebrew menu must be showing: go to DBI, launch it, start "MTP connection"
  nx_dbi.py <switch-ip> stop     the MTP responder must be showing: stop it and exit DBI (lands on HOME)

Every confirm is preceded by a screenshot check of what is selected; on anything unexpected it stops and presses
nothing further (exit 1). Positions are for hbmenu 3.6 with DBI as the 7th entry and DBI 863's Russian menu.
"""
import sys, os, time, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nx_remote import Bot
from PIL import Image

def shot(b):
    f = os.path.join(tempfile.mkdtemp(), 's.jpg')
    b.shot(f)
    return Image.open(f).convert('RGB')

def is_hbmenu(im):
    bar = [im.getpixel((x, 700)) for x in (60, 300, 1200)]
    top = [im.getpixel((x, 300)) for x in (700, 1000, 1200)]
    return all(r < 110 and g > 110 and bl > 110 for r, g, bl in bar) and all(max(p) < 90 for p in top)

def dbi_bar(im):          # rows of DBI's blue selection bar
    blue = lambda p: p[2] > 90 and p[0] < 40 and p[1] < 40
    return [y for y in range(96, 460, 4) if blue(im.getpixel((900, y)))]

def is_home(im):
    p, q = im.getpixel((280, 545)), im.getpixel((640, 600))
    return p[0] > 200 and p[1] < 60 and abs(q[0] - 45) < 12 and abs(q[1] - 45) < 12

def stop(msg):
    print(msg + ' - stopping, nothing further pressed')
    return 1

def main():
    b, what = Bot(sys.argv[1]), sys.argv[2]
    if what == 'start':
        if not is_hbmenu(shot(b)): return stop('the homebrew menu is not showing')
        for _ in range(6): b.click('DRIGHT', hold=0.15, gap=0.5)
        im = shot(b)                                   # the big icon of the selected entry: DBI's dark blue square
        r, g, bl = im.getpixel((245, 160))
        if not (bl > 90 and r < 40 and g < 40): return stop('DBI is not the selected entry')
        b.click('A', hold=0.15, gap=6)
        for _ in range(16):
            rows = dbi_bar(shot(b))
            if not rows: return stop('DBI menu not showing')
            if 336 <= min(rows) and max(rows) <= 352: break
            b.click('DDOWN', hold=0.2, gap=0.5)
        else: return stop('MTP entry not reached')
        b.click('A', hold=0.2, gap=5)
        print('MTP responder started')
        return 0
    if what == 'stop':
        b.click('B', hold=0.2, gap=3)
        for _ in range(10):
            rows = dbi_bar(shot(b))
            if not rows: return stop('DBI menu not showing')
            if min(rows) >= 428: break
            b.click('DDOWN', hold=0.2, gap=0.5)
        else: return stop('exit entry not reached')
        b.click('A', hold=0.2, gap=6)
        ok = is_home(shot(b))
        print('HOME screen showing:', ok)
        return 0 if ok else 1
    print(__doc__)
    return 2

if __name__ == '__main__':
    sys.exit(main())
