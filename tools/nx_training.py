#!/usr/bin/env python3
"""From the port's title screen: enter training mode with the default characters and wait for the match.
Usage: nx_training.py <switch-ip>"""
import sys, time, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nx_remote import Bot
b = Bot(sys.argv[1])
b.click('A', hold=0.12, gap=4)                                  # title -> main menu
b.click('DDOWN', hold=0.12, gap=0.5); b.click('DDOWN', hold=0.12, gap=0.5)
b.click('A', hold=0.12, gap=7)                                  # TRAINING -> character select
for _ in range(9): b.click('A', hold=0.12, gap=2.2)             # characters, styles, stage
time.sleep(14)
