#!/usr/bin/env python3
"""Drive a Switch running the sys-botbase sysmodule (TCP 6000), and push builds with nxlink.

  nx_remote.py IP click A [B ...]        press and release buttons, one after another
  nx_remote.py IP hold R / release R     keep a button down / let it go
  nx_remote.py IP shot out.jpg           screenshot
  nx_remote.py IP raw 'getTitleID'       any sys-botbase command, prints the reply
  nx_remote.py IP seq 'hold R; click A; wait 4; release R; click Y'

Buttons: A B X Y L R ZL ZR PLUS MINUS DUP DDOWN DLEFT DRIGHT LSTICK RSTICK HOME CAPTURE
"""
import socket, sys, time, binascii

class Bot:
    def __init__(self, ip, port=6000):
        self.s = socket.create_connection((ip, port), timeout=10)
    def cmd(self, c, reply=False, timeout=15):
        self.s.sendall((c + '\r\n').encode())
        if not reply: return None
        self.s.settimeout(timeout); buf = b''
        while not buf.endswith(b'\n'):
            d = self.s.recv(1 << 16)
            if not d: break
            buf += d
        return buf.strip()
    def click(self, b, hold=0.08, gap=0.25):
        self.cmd(f'press {b}'); time.sleep(hold); self.cmd(f'release {b}'); time.sleep(gap)
    def shot(self, path):
        hexjpg = self.cmd('pixelPeek', reply=True, timeout=30)
        open(path, 'wb').write(binascii.unhexlify(hexjpg)); return path

def run_seq(bot, text):
    for step in [s.strip() for s in text.split(';') if s.strip()]:
        op, *args = step.split()
        if op == 'click': [bot.click(b) for b in args]
        elif op == 'hold': [bot.cmd(f'press {b}') for b in args]
        elif op == 'release': [bot.cmd(f'release {b}') for b in args]
        elif op == 'wait': time.sleep(float(args[0]))
        elif op == 'shot': print(bot.shot(args[0]))
        elif op == 'raw': print(bot.cmd(' '.join(args), reply=True))
        else: sys.exit(f'unknown step: {step}')

if __name__ == '__main__':
    if len(sys.argv) < 3: sys.exit(__doc__)
    bot = Bot(sys.argv[1]); op = sys.argv[2]
    run_seq(bot, sys.argv[3] if op == 'seq' else ' '.join(sys.argv[2:]))
