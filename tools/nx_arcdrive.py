#!/usr/bin/env python3
"""In a training match (player 1 on the left): HEAT, then the Arc Drive motion (41236 + C) twice.
Usage: nx_arcdrive.py <switch-ip> [screenshot.jpg]"""
import sys, time, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nx_remote import Bot
b = Bot(sys.argv[1])
def arc():
    st = 0.045
    b.cmd('press DLEFT'); time.sleep(st)
    b.cmd('press DDOWN'); time.sleep(st)
    b.cmd('release DLEFT'); time.sleep(st)
    b.cmd('press DRIGHT'); time.sleep(st)
    b.cmd('release DDOWN'); time.sleep(st)
    b.cmd('press A'); time.sleep(0.08)
    b.cmd('release A'); b.cmd('release DRIGHT')
time.sleep(6)
b.click('ZL', hold=0.12, gap=1.5)
arc(); time.sleep(1.2)
if len(sys.argv) > 2: b.shot(sys.argv[2])
time.sleep(5)
arc(); time.sleep(6)
