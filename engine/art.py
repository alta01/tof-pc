"""PROTOTYPE: menu art from the disc and one hidden run (cursor, sounds) -> gui_assets.h."""
import math
from pathlib import Path
from tof import tim_export
from tof.archive import read_entry, read_toc
from tof.disc import Disc
from tools import vram_texture as vt
from tools.ui import feather, glyphs, header, runner, sfx
S = 4
KEYS = {"open": ["5308470", "44100", "5308470:11,5308470:12,5309757:12,5311227:11,5312513:11,5312513:12"],
        "move": ["5382893", "30000", "5382893:6,5384731:5"],
        "select": ["767015", "44100", "767015:8,768302:7,768853:8,770139:7,770691:8,771977:7,772528:8,773815:7"]}


def _cubic(x):
    x = abs(x)
    if x < 1: return 1.5 * x**3 - 2.5 * x * x + 1
    if x < 2: return -0.5 * x**3 + 2.5 * x * x - 4 * x + 2
    return 0.0


def enlarge(img, w, h):
    ker = []
    for i in range(S):
        c = (i + .5) / S - .5; b = math.floor(c); ker.append([(b + k, _cubic(c - b - k)) for k in (-1, 0, 1, 2)])
    get = lambda y, x: img[y * w + x] if 0 <= x < w and 0 <= y < h else 0.0
    mid = [[sum(c * get(y, X // S + o) for o, c in ker[X % S]) for X in range(w * S)] for y in range(h)]; zero = [0.0] * (w * S)
    for Y in range(h * S):
        rows = [(mid[Y // S + o] if 0 <= Y // S + o < h else zero, c) for o, c in ker[Y % S]]
        yield [sum(c * r[X] for r, c in rows) for X in range(w * S)]


def build(disc, run, ui, out):
    fonts = ui / "fonts"; fonts.mkdir(parents=True, exist_ok=True)
    with Disc(str(disc)) as d:
        es, _ = read_toc(d); get = lambda i: read_entry(d, {"lba": es[i].lba, "sectors": es[i].sectors, "size": es[i].size})
        nib = [v for b in tim_export.parse(get(26))["pixels"] for v in (b & 15, b >> 4)]
        for n in (129, 4586): (ui / ("%04d.bin" % n)).write_bytes(get(n))
    for k, s in enumerate(glyphs.SHEETS):
        px = bytearray(); lum = []
        for y in range(40):
            for x in range(256):
                i = nib[y * 768 + k * 256 + x]; g = (16 + i) << 3 | (16 + i) >> 2; px += bytes((g, g, g, 255)) if i else b"\0\0\0\0"; lum.append(float(g) if i else 0.0)
        (fonts / (s + ".png")).write_bytes(vt.png(256, 40, bytes(px))); hd = bytearray()
        for row in enlarge(lum, 256, 40):
            for v in row:
                t = min(1.0, max(0.0, (v - 40) / 100)); g = min(255, int(140 + 1.5 * max(0.0, v - 140))); hd += bytes((g, g, g, int(t * t * (3 - 2 * t) * 255)))
        (ui / ("font_hd_%s.png" % s)).write_bytes(vt.png(1024, 160, bytes(hd)))
    for hero, n in (("rue", 4586), ("maya", 129)): runner.main(["model", str(ui / ("%04d.bin" % n)), "2", str(ui / ("runner_%s.json" % hero)), "--hero", hero, "--flip"])
    feather.main([str(next(run.glob("frame_v7230.ppm"))), str(ui / "feather.png")])
    for name, (start, n, keys) in KEYS.items(): sfx.main([str(run / "spu"), str(ui / ("sfx_%s.wav" % name)), start, n, keys, "--max-ms", "650"])
    glyphs.FONTS, header.UI = fonts, ui; header.main([str(out)])
