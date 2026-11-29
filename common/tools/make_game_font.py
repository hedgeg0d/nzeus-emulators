# Makes gamefont.c: anti-aliased Montserrat text (characters 32..126) for the
# game players' menus, which draw straight into the screen memory without LVGL.
# Taken from LVGL's own font files (lv_font_montserrat_NN.c: Montserrat,
# SIL Open Font License; 4 bits per pixel). Kerning is left out.
#
# Usage: python3 make_game_font.py LVGL/src/font gamefont.c SIZE [SIZE...]
import re
import sys

font_dir, out_path, sizes = sys.argv[1], sys.argv[2], [int(s) for s in sys.argv[3:]]
parts = ['''/* gamefont.c - anti-aliased text for the game players' menus (see gamefont.h).
 * Made by tools/make_game_font.py from LVGL's Montserrat font files
 * (Montserrat: SIL Open Font License 1.1). Do not edit by hand. */
#include "gamefont.h"
''']
for size in sizes:
    src = open(f"{font_dir}/lv_font_montserrat_{size}.c").read()
    bm = re.search(r"glyph_bitmap\[\] = \{(.*?)\n\};", src, re.S).group(1)
    bm = re.sub(r"/\*.*?\*/", "", bm, flags=re.S)
    bitmap = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", bm)]
    dsc = [tuple(int(v) for v in m.groups()) for m in re.finditer(
        r"\{\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), "
        r"\.ofs_x = (-?\d+), \.ofs_y = (-?\d+)\}", src)]
    line_h = int(re.search(r"\.line_height = (\d+)", src).group(1))
    base = int(re.search(r"\.base_line = (\d+)", src).group(1))
    out_bm, glyphs = [], []
    for ch in range(32, 127):
        index, adv_w, w, h, ox, oy = dsc[ch - 32 + 1]          # glyph 0 is "none"
        n = w * h
        px = []
        for i in range(n):                                      # 4-bit pixels, high nibble first
            b = bitmap[index + i // 2]
            px.append((b >> 4) if i % 2 == 0 else (b & 15))
        glyphs.append((len(out_bm), (adv_w + 8) // 16, w, h, ox, oy))
        for i in range(0, n, 2):                                # repack the same way, from offset 0
            out_bm.append((px[i] << 4) | (px[i + 1] if i + 1 < n else 0))
    bm_c = ",\n\t".join(", ".join(f"0x{b:02x}" for b in out_bm[i:i + 16]) for i in range(0, len(out_bm), 16))
    gl_c = ",\n\t".join(f"{{ {g[0]}, {g[1]}, {g[2]}, {g[3]}, {g[4]}, {g[5]} }}" for g in glyphs)
    parts.append(f'''
static const unsigned char bitmap_{size}[] = {{
\t{bm_c}
}};
static const GameGlyph glyphs_{size}[95] = {{
\t{gl_c}
}};
const GameFont gamefont_{size} = {{ bitmap_{size}, glyphs_{size}, {line_h}, {base} }};
''')
open(out_path, "w").write("".join(parts))
