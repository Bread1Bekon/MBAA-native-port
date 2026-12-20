#!/usr/bin/env python3
"""List COM-style vtable calls in an objdump -d -M intel listing and match them to interface layouts.

  objdump -d -M intel game/MBAA.exe > /tmp/dis.txt
  python3 tools/com_callsites.py /tmp/dis.txt tools/com_vtables.py IDirect3DDevice9 ID3DXEffect ...

Heuristic: vtable loaded as X=[R], `this` (R) is the last push, then `call [X+off]`. The push count since the
previous call is the stdcall arg count (incl. this); interleaved pushes for outer calls make some counts too
high, so read the counts as "most sites agree". Prints (offset, pushes) groups with the methods that fit.
"""
import re, sys, collections, subprocess
dis, tool = sys.argv[1], sys.argv[2]
ifs = sys.argv[3:]
lay = {}
for i in ifs:
    for l in subprocess.run(["python3", tool, "dump", i], capture_output=True, text=True).stdout.split("\n"):
        p = l.split()
        if len(p) == 4: lay.setdefault((int(p[1], 16), int(p[2])), []).append(i + "::" + p[3])
ins_re = re.compile(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} )+\s*(\w+)\s*(.*)$")
R = r"(e[a-ds][xip]|e[sd]i)"
vt = {}; pushes = []; sites = collections.defaultdict(list)
for line in open(dis):
    m = ins_re.match(line)
    if not m: continue
    addr, op, args = m.groups(); args = args.strip()
    if op in ("ret", "int3", "jmp"): vt = {}; pushes = []; continue
    if op == "push": pushes.append(args); continue
    if op == "call":
        mm = re.match(r"DWORD PTR \[" + R + r"(?:\+0x([0-9a-f]+))?\]$", args)
        if mm and mm.group(1) in vt and pushes and pushes[-1] == vt[mm.group(1)]:
            sites[(int(mm.group(2) or "0", 16), len(pushes))].append(addr)
        pushes = []; vt = {}; continue
    mv = re.match(R + r",DWORD PTR \[" + R + r"\]$", args)
    if op == "mov" and mv:
        vt = {k: v for k, v in vt.items() if v != mv.group(1)}
        vt[mv.group(1)] = mv.group(2); continue
    mw = re.match(R + r"(,|$)", args)
    if mw: vt.pop(mw.group(1), None); vt = {k: v for k, v in vt.items() if v != mw.group(1)}
for (off, n), l in sorted(sites.items()):
    print("+0x%03x n=%d  %3d sites  %-60s e.g. %s" % (off, n, len(l), " | ".join(lay.get((off, n), ["-"]))[:60], " ".join(l[:3])))
