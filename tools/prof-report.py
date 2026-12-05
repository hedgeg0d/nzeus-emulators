#!/usr/bin/env python3
"""Report of NZ_BENCH_PROF output of the libretro player (hub/nzeus-retro.c).

  prof-report.py PROF.txt CORE_UNSTRIPPED.so.syms [--slow PCT]

CORE.syms is `nm -n --defined-only CORE.so | grep -i ' t '` of the UNSTRIPPED core build.
Prints the frame time spread, the functions of the whole run, and the functions in the
slowest frames (the frames over the PCT-th percentile, default 95) with their share
compared to the normal frames, so the work that makes a frame slow stands out."""
import bisect, collections, sys

def main():
    prof, syms = sys.argv[1], sys.argv[2]
    pct = float(sys.argv[sys.argv.index('--slow') + 1]) if '--slow' in sys.argv else 95.0
    S = []; F = {}; M = []
    for line in open(prof):
        p = line.split()
        if p[0] == 'F': F[int(p[1])] = int(p[2])
        elif p[0] == 'S': S.append((int(p[1]), int(p[2], 16)))
        elif p[0] == 'M':
            a, b = (int(x, 16) for x in p[1].split('-')); M.append((a, b, p[-1]))
    names = []; addrs = []
    for line in open(syms):
        p = line.split()
        if len(p) == 3: addrs.append(int(p[0], 16)); names.append(p[2])
    core_base = next(a for a, b, n in M if n.endswith('_libretro.so'))
    def where(pc):
        for a, b, n in M:
            if a <= pc < b:
                if n.endswith('_libretro.so'):
                    i = bisect.bisect_right(addrs, pc - core_base) - 1
                    return names[i] if i >= 0 else 'core?'
                return '[' + n.rsplit('/', 1)[-1] + ']'
        return '[?]'
    us = sorted(F.values()); n = len(us)
    cut = us[int(n * pct / 100)]
    print(f'frames {n}; core ms/frame: median {us[n//2]/1000:.2f}, p95 {us[int(n*.95)]/1000:.2f}, p99 {us[int(n*.99)]/1000:.2f}, max {us[-1]/1000:.2f}; over {16.67} ms: {sum(1 for u in us if u > 16667)}')
    slow = {f for f, u in F.items() if u >= cut}
    tot = collections.Counter(); sl = collections.Counter(); no = collections.Counter()
    for f, pc in S:
        w = where(pc); tot[w] += 1
        (sl if f in slow else no)[w] += 1
    def show(title, c, total):
        print(f'\n{title} ({total} samples)')
        for w, k in c.most_common(18): print(f'  {100*k/total:5.1f}%  {w}')
    show('whole run', tot, len(S))
    ns, nn = sum(sl.values()), sum(no.values())
    show(f'slow frames (>= {cut/1000:.2f} ms, {len(slow)} frames)', sl, ns)
    print('\nwhat the slow frames have more of (samples per frame, slow minus normal):')
    rows = []
    for w in set(sl) | set(no):
        a = sl[w] / max(1, len(slow)); b = no[w] / max(1, n - len(slow)); rows.append((a - b, a, b, w))
    for d, a, b, w in sorted(rows, reverse=True)[:12]: print(f'  +{d:5.2f}  ({b:.2f} -> {a:.2f} per frame)  {w}')
    worst = sorted(F.items(), key=lambda x: -x[1])[:8]
    print('\nslowest frames:', ', '.join(f'{f} ({u/1000:.1f} ms)' for f, u in worst))
main()
