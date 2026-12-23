"""The glyph table of the game's dialogue font sheets (assets/textures/fonts/dialogue_p0/p64/p128.png).

Each sheet is 256x40: two 20 px rows of packed, proportional glyphs in ASCII order. A glyph is a white core with a
grey outline (140-173), and outlines of neighbours touch, so glyphs are found as runs of columns holding core pixels
(grey > THRESH). COUNTS says how many glyphs a run holds (read by eye from a 5x render, 2026-11-29); runs of two are
cut at their least-inked column, and FIXED gives the few cells set by hand. The game's own width table was not found
(it is not a byte table with stride 1..16 in the EXE or in RAM), so this table is measured, not read.

    py -3.14 -m tools.ui.glyphs   prints the table
"""
from pathlib import Path

from tools.upscale.core import read_png

REPO = Path(__file__).resolve().parents[2]
FONTS = REPO / "assets" / "textures" / "fonts"
SHEETS = ("dialogue_p0", "dialogue_p64", "dialogue_p128")
THRESH = 180
CELL_H = 20
SPACE = 6   # advance of ' ' (not in the sheets), in sheet pixels
GAP = 1     # pixels between glyphs
# (sheet, row y, characters in order, glyphs per core run). \x01 \x02 = circle, triangle; \x03 = cross (the font's
# own PlayStation symbols); \x04 = the yen sign.
ROWS = [
    ("dialogue_p0", 0, "!\"#$%&'()*+,-./\x01\x02", [1] * 17),
    ("dialogue_p0", 20, "0123456789:;<=>?\x03", [1] * 8 + [2, 2] + [1] * 6),
    ("dialogue_p64", 0, "@ABCDEFGHIJKLMNO", [1] * 16),
    ("dialogue_p64", 20, "PQRSTUVWXYZ(\x04)^_", [1] * 16),
    ("dialogue_p128", 0, "`abcdefghijklmnopqrstuv", [1] * 9 + [3, 3] + [1] * 8),
    ("dialogue_p128", 20, "wxyz", [2, 1, 1]),
]
FIXED = {  # (sheet, row y, char): (core x, core width)
    ("dialogue_p128", 0, "i"): (105, 3), ("dialogue_p128", 0, "j"): (109, 7), ("dialogue_p128", 0, "k"): (117, 10),
    ("dialogue_p128", 0, "l"): (128, 4), ("dialogue_p128", 0, "m"): (133, 12), ("dialogue_p128", 0, "n"): (145, 9),
    ("dialogue_p128", 20, "w"): (0, 11), ("dialogue_p128", 20, "x"): (14, 8),
    ("dialogue_p0", 20, "8"): (97, 10), ("dialogue_p0", 20, "9"): (108, 10), ("dialogue_p0", 20, ":"): (120, 3),
    ("dialogue_p0", 20, ";"): (124, 4), ("dialogue_p0", 20, "<"): (129, 10), ("dialogue_p0", 20, "="): (140, 11),
    ("dialogue_p0", 20, ">"): (153, 10), ("dialogue_p0", 20, "?"): (164, 11),
}


def load_sheets():
    return {n: read_png(FONTS / (n + ".png")) for n in SHEETS}


def table(sheets=None):
    """{char: (sheet, x, y, w)}: the glyph's cell in its sheet (the core plus the outline column on its left)."""
    sheets = sheets or load_sheets()
    glyphs = {}
    for name, r0, chars, counts in ROWS:
        w, _, px = sheets[name]
        cols = [sum(1 for y in range(r0, r0 + CELL_H) if px[(y * w + x) * 4 + 3] and px[(y * w + x) * 4] > THRESH)
                for x in range(w)]
        runs, x = [], 0
        while x < w:
            if cols[x]:
                s = x
                while x < w and cols[x]:
                    x += 1
                runs.append((s, x - s))
            else:
                x += 1
        cells = []
        for (s, n), k in zip(runs, counts):
            cuts = [s]
            for j in range(1, k):
                guess = s + n * j // k
                cuts.append(min(range(guess - 3, guess + 4), key=lambda c: (cols[c], abs(c - guess))))
            cuts.append(s + n)
            for a, b in zip(cuts, cuts[1:]):
                while a < b and cols[a] == 0:
                    a += 1
                while b > a and cols[b - 1] == 0:
                    b -= 1
                cells.append((a, b - a))
        for ch, (s, n) in zip(chars, cells):
            s, n = FIXED.get((name, r0, ch), (s, n))
            glyphs[ch] = (name, max(0, s - 1), r0, n + 1)
    return glyphs


if __name__ == "__main__":
    for ch, v in table().items():
        print(repr(ch), v)
