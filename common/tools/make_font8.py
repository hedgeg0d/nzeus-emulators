# Makes font8.c: a plain 8 x 8 bitmap table (characters 32..127) for the
# programs that draw text straight into the screen memory without LVGL (the
# game players' menus). Taken from font_mono16.c, which is LVGL's unscii 8 x 8
# font (public domain glyphs) with every row doubled: every second row is kept.
#
# Usage: python3 make_font8.py font_mono16.c font8.c
import re
import sys

src = open(sys.argv[1]).read()
bm_block = re.search(r"glyph_bitmap\[\] = \{(.*?)\n\};", src, re.S).group(1)
bm_block = re.sub(r"/\*.*?\*/", "", bm_block, flags=re.S)
bitmap = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", bm_block)]
dsc = [tuple(int(v) for v in m.groups()) for m in re.finditer(
    r"\{\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), "
    r"\.ofs_x = (-?\d+), \.ofs_y = (-?\d+)\}", src)]
assert len(dsc) >= 97, len(dsc)

def bits(start, count):
    return [(bitmap[start + i // 8] >> (7 - i % 8)) & 1 for i in range(count)]

rows_out = []
for ch in range(32, 128):
    index, adv_w, box_w, box_h, ofs_x, ofs_y = dsc[ch - 32 + 1]   # glyph 0 is the "none" glyph
    cell = [[0] * 8 for _ in range(16)]
    if box_w and box_h:
        b = bits(index, box_w * box_h)
        top = 16 - 2 - (ofs_y + box_h)       # baseline: 2 rows (1 unscii row) above the cell bottom
        for r in range(box_h):
            for c in range(box_w):
                y, x = top + r, ofs_x + c
                if 0 <= y < 16 and 0 <= x < 8 and b[r * box_w + c]:
                    cell[y][x] = 1
    rows_out.append([int("".join(map(str, cell[y])), 2) for y in range(0, 16, 2)])

body = ",\n\t".join("{ " + ", ".join(f"0x{v:02x}" for v in g) + " }" for g in rows_out)
open(sys.argv[2], "w").write(f"""/* font8.c - 8 x 8 pixel characters 32..127, one byte per row, top row first,
 * the leftmost pixel in the top bit. Made by tools/make_font8.py from
 * font_mono16.c (LVGL's unscii 8 x 8 font, public domain glyphs). Do not edit
 * by hand. */
#include "font8.h"

const unsigned char font8[96][8] = {{
\t{body},
}};
""")
