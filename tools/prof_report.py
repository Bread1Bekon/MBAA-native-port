#!/usr/bin/env python3
"""prof_report.py <binary> <profile> [top]: resolve MBAA_PROF samples to symbols (uses nm)."""
import subprocess, sys, bisect, collections
binary, prof = sys.argv[1], sys.argv[2]; top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
syms = []
for l in subprocess.run(['nm', '-n', '--defined-only', binary], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 3 and p[1] in 'tTwW': syms.append((int(p[0], 16), p[2]))
base = next((a for a, n in syms if n == '__executable_start'), 0)
addrs = [a for a, _ in syms]
c = collections.Counter(); other = total = 0
for l in open(prof):
    k, v = l.split()
    if k == 'other': other = int(v); continue
    if k == 'total': total = int(v); continue
    i = bisect.bisect_right(addrs, int(k, 16) + base) - 1
    c[syms[i][1] if i >= 0 else '?'] += int(v)
groups = collections.Counter()
for n, v in c.items():
    groups['guest code (f_*)' if n.startswith('f_') else 'runtime: ' + n] += v
print(f'total samples {total}; outside the executable (libc, GL driver, kernel entry) {other} = {100*other/max(total,1):.1f}%')
g = sum(v for n, v in c.items() if n.startswith('f_'))
print(f'guest code {g} = {100*g/max(total,1):.1f}%; runtime in executable {sum(c.values())-g} = {100*(sum(c.values())-g)/max(total,1):.1f}%')
for n, v in c.most_common(top): print(f'{v:7d} {100*v/max(total,1):5.1f}%  {n}')
