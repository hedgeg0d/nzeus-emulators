#!/usr/bin/env python3
"""Line-level report of NZ_BENCH_PROF output: prof-lines.py PROF.txt CORE_WITH_G.so ADDR2LINE [--slow PCT] [--top N]
CORE_WITH_G.so is the core built with -g (the code is the same as the stripped one)."""
import collections, subprocess, sys
prof, core, a2l = sys.argv[1:4]
top = int(sys.argv[sys.argv.index('--top') + 1]) if '--top' in sys.argv else 45
pct = float(sys.argv[sys.argv.index('--slow') + 1]) if '--slow' in sys.argv else 0
F = {}; S = []; base = None
for line in open(prof):
    p = line.split()
    if p[0] == 'F': F[int(p[1])] = int(p[2])
    elif p[0] == 'S': S.append((int(p[1]), int(p[2], 16)))
    elif p[0] == 'M' and p[-1].endswith('_libretro.so') and base is None: base = int(p[1].split('-')[0], 16)
us = sorted(F.values()); cut = us[int(len(us) * pct / 100)] if pct else 0
sel = [pc - base for f, pc in S if F.get(f, 0) >= cut and 0 <= pc - base < 0x200000]
uniq = sorted(set(sel))
out = subprocess.run([a2l, '-e', core, '-i', '-f', '-a'] + [hex(a) for a in uniq], capture_output=True, text=True).stdout.split('\n')
info = {}; i = 0; cur = None
while i < len(out):
    if out[i].startswith('0x'):
        cur = int(out[i], 16); info[cur] = []; i += 1
    elif cur is not None and i + 1 < len(out) and out[i]:
        info[cur].append((out[i], out[i + 1].rsplit('/', 1)[-1])); i += 2
    else: i += 1
c = collections.Counter(); fn = collections.Counter()
for pc in sel:
    chain = info.get(pc) or [('?', '?:0')]
    c[chain[0][1]] += 1; fn[chain[-1][0]] += 1
tot = len(sel)
print(f'{tot} samples' + (f' (frames over {cut/1000:.1f} ms)' if pct else ''))
print('\nby outermost function:'); [print(f'  {100*k/tot:5.1f}%  {n}') for n, k in fn.most_common(10)]
print('\nby source line (innermost):'); [print(f'  {100*k/tot:5.1f}%  {n}') for n, k in c.most_common(top)]
