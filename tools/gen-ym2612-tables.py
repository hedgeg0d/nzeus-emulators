#!/usr/bin/env python3
"""Regenerate cores/gwenesis/ym2612_tables.c.

Gwenesis computes two YM2612 tables at start with pow(), sin() and log(). On a console
without an FPU every one of those would trap into the kernel, so the tables are made here once
and the core carries them as constants (see no-float.patch).

The formulas are copied from init_tables() in gwenesis/src/sound/ym2612.c (commit 168e466):
  nz_tl_m[x]    = floor((1<<16) / 2^((x+1) * (ENV_STEP/4) / 8)),  x = 0..255
  nz_sin_tab[i] = rounded 8*log2(1/|sin((2i+1)*pi/1024)|) / (ENV_STEP/4), times 2, plus the sign bit
Python's math module calls the same libm functions as the C code, so the result is the same
as running the original code on the PC.

  python3 tools/gen-ym2612-tables.py > cores/gwenesis/ym2612_tables.c
  python3 tools/gen-ym2612-tables.py --check      # compare with the file in the repository
"""
import math
import os
import sys

ENV_STEP = 128.0 / 1024
TL_RES_LEN = 256
SIN_LEN = 1024


def tables():
    tl_m = [math.floor((1 << 16) / math.pow(2, (x + 1) * (ENV_STEP / 4.0) / 8.0))
            for x in range(TL_RES_LEN)]
    sin_tab = []
    for i in range(SIN_LEN):
        m = math.sin(((i * 2) + 1) * math.pi / SIN_LEN)
        o = 8 * math.log(1.0 / m if m > 0.0 else -1.0 / m) / math.log(2)
        o = o / (ENV_STEP / 4)
        n = int(2.0 * o)
        n = (n >> 1) + 1 if n & 1 else n >> 1
        sin_tab.append(n * 2 + (0 if m >= 0.0 else 1))
    return tl_m, sin_tab


def rows(a):
    return "".join(",".join(str(v) for v in a[i:i + 16]) + ",\n" for i in range(0, len(a), 16))


def render():
    tl_m, sin_tab = tables()
    return ("/* Tables of the YM2612 that Gwenesis computes at start with pow(), sin() and log(): made once\n"
            " * on a PC with the original code (and checked against the console libm), so the player runs\n"
            " * no floating point. See no-float.patch. */\n"
            "/* generated from ym2612.c init_tables() with the original double code */\n"
            "const int nz_tl_m[%d] = {\n%s};\n"
            "const short nz_sin_tab[%d] = {\n%s};\n"
            % (TL_RES_LEN, rows(tl_m), SIN_LEN, rows(sin_tab)))


if __name__ == "__main__":
    text = render()
    if "--check" in sys.argv:
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "cores", "gwenesis", "ym2612_tables.c")
        sys.exit(0 if open(path).read() == text else "ym2612_tables.c differs from the generator output")
    sys.stdout.write(text)
