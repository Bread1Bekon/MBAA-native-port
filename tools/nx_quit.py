#!/usr/bin/env python3
"""Quit the port from a versus result screen or its main menu, back to the HOME screen.
Usage: nx_quit.py <switch-ip> [seconds to wait for a result screen, default 240]

Reads the screen before every press: finds the red selection bar, works out which menu and which row it is,
and only then presses. A screen it does not recognise is waited out (a match still running) and never
pressed into. Exit code 0 = HOME screen reached, 1 = gave up (nothing further pressed).

States it knows: versus result menu, main menu, the YES/NO check, the system's "software was closed" dialog
(the port's exit still ends with it), HOME.
"""
import sys, time, os, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nx_remote import Bot
from PIL import Image

MAIN = {131: 'ARCADE', 167: 'VERSUS', 203: 'TRAINING', 239: 'OPTION', 275: 'RANKING', 311: 'NETWORK MODE',
        375: 'RETURN TITLE', 411: 'EXIT GAME'}
RESULT = {258: 'ONCE AGAIN', 285: 'CHARACTER SELECT', 312: 'SAVE REPLAY', 339: 'RETURN MAIN MENU'}
CHECK = {362: 'YES', 390: 'NO'}
red = lambda p: p[0] > 150 and p[1] < 90 and p[2] < 110

def bar_rows(im, xs):
    """Centres of horizontal red bars present at every x in xs."""
    rows, run = [], []
    for y in range(100, 440):
        if all(red(im.getpixel((x, y))) for x in xs): run.append(y)
        elif run:
            if 8 <= len(run) <= 26: rows.append((run[0] + run[-1]) // 2)
            run = []
    return rows

def near(y, table):
    for k in table:
        if abs(k - y) <= 4: return table[k]
    return None

def classify(im):
    if abs(im.getpixel((640, 600))[0] - 45) < 12 and im.getpixel((280, 545))[0] > 200 and im.getpixel((280, 545))[1] < 60:
        return 'home', None
    if max(im.getpixel((300, 200))) < 20 and max(im.getpixel((640, 120))) > 200 and max(im.getpixel((100, 400))) < 20:
        return 'dialog', None
    r = bar_rows(im, (170, 200, 240))
    if len(r) != 1: return 'unknown', None
    if near(r[0], CHECK): return 'check', near(r[0], CHECK)   # rows no other menu has
    m, v = near(r[0], MAIN), near(r[0], RESULT)
    if m and v: return 'ambiguous', None            # y 311/312 exists in both menus
    if m: return 'main', m
    if v: return 'result', v
    return 'unknown', None

def main():
    ip = sys.argv[1]; wait = float(sys.argv[2]) if len(sys.argv) > 2 else 240
    b = Bot(ip); f = os.path.join(tempfile.mkdtemp(), 's.jpg')
    def look():
        for _ in range(3):                           # the same answer twice in a row, 1 s apart
            b.shot(f); a = classify(Image.open(f).convert('RGB')); time.sleep(1.0)
            b.shot(f); c = classify(Image.open(f).convert('RGB'))
            if a == c: return a
        return 'unknown', None
    t0 = time.time(); presses = 0; menu = None       # menu = the last menu identified for certain
    while presses < 40:
        st, row = look()
        print(f'[{time.time() - t0:5.0f}s] {st} {row or ""}', flush=True)
        if st == 'home': return 0
        if st == 'unknown':
            if time.time() - t0 > wait: print('screen not recognised - nothing further pressed'); return 1
            time.sleep(4); continue
        presses += 1
        if st in ('main', 'result'): menu = st
        if st == 'dialog': b.click('A', hold=0.2, gap=5)
        elif st == 'ambiguous':                      # row 311/312: SAVE REPLAY in the result menu, NETWORK MODE in the main menu
            b.click('DDOWN' if menu == 'result' else 'DUP', hold=0.2, gap=0.7)
        elif st == 'result': b.click('A', hold=0.2, gap=6) if row == 'RETURN MAIN MENU' else b.click('DDOWN', hold=0.2, gap=0.7)
        elif st == 'main': b.click('A', hold=0.2, gap=1.5) if row == 'EXIT GAME' else b.click('DUP', hold=0.2, gap=0.7)
        elif st == 'check': b.click('A', hold=0.2, gap=8) if row == 'YES' else b.click('DUP', hold=0.2, gap=0.8)
    print('too many presses - stopping'); return 1

if __name__ == '__main__': sys.exit(main())
