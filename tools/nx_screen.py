#!/usr/bin/env python3
"""Screen checks and the two safe navigation steps used around a remote test run.

  nx_screen.py <switch-ip> home        exit 0 if the console shows the HOME screen, 1 otherwise (presses nothing)
  nx_screen.py <switch-ip> mainmenu    from the port's title screen: press A until its main menu shows (at most 5
                                       times, checking a screenshot after each); exit 1 if it never appears

Chain with `&&` so that nothing is pressed after a check fails.
"""
import sys, os, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nx_remote import Bot
from PIL import Image

def shot(b):
    f = os.path.join(tempfile.mkdtemp(), 's.jpg')
    b.shot(f)
    return Image.open(f).convert('RGB')

def is_home(im):          # grey background and the red "online" button in the bottom row
    p, q = im.getpixel((280, 545)), im.getpixel((640, 600))
    return p[0] > 200 and p[1] < 60 and abs(q[0] - 45) < 12 and abs(q[1] - 45) < 12

def is_main_menu(im):     # red selection bar on the first row (ARCADE)
    r, g, bl = im.getpixel((200, 131))
    return r > 150 and g < 90 and bl < 110

def main():
    b, what = Bot(sys.argv[1]), sys.argv[2]
    if what == 'home':
        ok = is_home(shot(b))
        print('HOME screen showing:', ok)
        return 0 if ok else 1
    if what == 'mainmenu':
        for _ in range(5):
            b.click('A', hold=0.2, gap=4)
            if is_main_menu(shot(b)):
                print('main menu showing')
                return 0
        print('main menu did not appear - nothing further pressed')
        return 1
    print(__doc__)
    return 2

if __name__ == '__main__':
    sys.exit(main())
