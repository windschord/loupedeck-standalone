#!/usr/bin/env python3
"""REQ-0057: the widths and line heights that the Web UI uses for the labels (FIT_W, FIT_LH in components/webui/www/index.html) are those of
the fonts in the firmware. Usage: check_label_font.py <LVGL src/font directory> [index.html]; run by the firmware build, which has LVGL.
"""
import pathlib
import re
import sys

DIGITS = "0123456789abcdefghijklmnopqrstuvwxyz"
SIZES = (10, 12, 14, 16, 18, 20, 28)
CHARS = 97  # ' '..'~', U+00B0, U+2022: the glyphs 1..97 of LVGL's built-in Montserrat


def font(src: str) -> tuple[int, str]:
    glyphs = src[src.index("glyph_dsc[] = {"):]
    adv = [int(a) for a in re.findall(r"\.adv_w = (\d+)", glyphs)][: CHARS + 1]
    maps = re.findall(r"\.range_start = (\d+), \.range_length = (\d+), \.glyph_id_start = (\d+)", src)
    other = re.search(r"unicode_list_1\[\] = \{\s*(0x[0-9a-f]+), (0x[0-9a-f]+)", src)
    if maps[0] != ("32", "95", "1") or maps[1][0] != "176" or maps[1][2] != "96" or not other:
        raise ValueError("another character map than expected: %s" % maps)
    if [int(x, 16) + 176 for x in other.groups()] != [0xB0, 0x2022] or len(adv) != CHARS + 1:
        raise ValueError("other glyphs than expected")
    # lv_font_get_glyph_dsc_fmt_txt(): 1/16 px, rounded for each character
    return int(re.search(r"\.line_height = (\d+)", src).group(1)), "".join(DIGITS[(a + 8) >> 4] for a in adv[1:])


def page(html: str) -> tuple[list[int], list[str]]:
    lh = re.search(r"FIT_LH=\[([\d,]+)\]", html).group(1)
    return [int(x) for x in lh.split(",")], re.findall(r"'([0-9a-z]{%d})'" % CHARS, re.search(r"FIT_W=\[(.*?)\]", html, re.S).group(1))


def main() -> int:
    root = pathlib.Path(__file__).resolve().parent.parent
    index = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else root / "components/webui/www/index.html"
    want = [font((pathlib.Path(sys.argv[1]) / ("lv_font_montserrat_%d.c" % s)).read_text()) for s in SIZES]
    lh, widths = page(index.read_text())
    if lh == [w[0] for w in want] and widths == [w[1] for w in want]:
        print("label font: the page has the widths of the firmware")
        return 0
    print("::error::FIT_LH / FIT_W in index.html are not those of the firmware. FIT_LH=[%s] FIT_W=['%s']" %
          (",".join(str(w[0]) for w in want), "','".join(w[1] for w in want)))
    return 1


if __name__ == "__main__":
    sys.exit(main())
