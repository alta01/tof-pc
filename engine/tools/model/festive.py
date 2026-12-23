"""Christmas costumes for Rue and Mint, baked from the user's own disc.

  py -3.14 -m tools.model.festive OUT_DIR [--disc BIN]     write xmas-rue.tofovr and xmas-mint.tofovr
  py -3.14 -m tools.model.festive OUT_DIR --files DIR      read 4586.bin and 4588.bin from DIR instead
  ... --bundles                                            also write the finished bundles (.bin)

Each costume edits the character's own bundle, so skeleton, animations, hitboxes and vertex numbers stay his or hers:
  - a recolour gives faces a new palette row over the same texture pixels;
  - new geometry (Santa hat, scarf, hair) is made of rigid vertices on an existing bone, placed in model space on the
    standing pose (animation 0, frame 1) and taken back through that bone's matrix;
  - Rue's hat ribbon keeps its vertices and bones, so it moves as it always did; only its colours change.
The recipes (tools/override.py) hold the bytes that differ from the disc's file. native/dress.c applies them. Nothing
baked is committed: this file is the source.
"""
import argparse
import colorsys
import math
import random
import sys
from pathlib import Path

from tof.formats import character, character_anim, character_tex
from tools import override
from tools.model import bundle

RUE_FILE, MINT_FILE = 4586, 4588
RED = ((48, 2, 12), (255, 58, 52))
WHITE = ((150, 150, 176), (255, 254, 250))
BLACK = ((10, 9, 14), (92, 88, 104))
GOLD = ((90, 50, 8), (255, 214, 90))
RIBBON_TIP, RIBBON_LIGHT, RIBBON_DARK = (236, 240, 232), (44, 150, 66), (26, 104, 46)
QUAD, TRI = 0x8c, 0x84  # group types of gouraud textured faces (tof.formats.character)
RAD = math.radians


def ramp(level, colours):
    lo, hi = colours
    level = min(1.0, max(0.0, level))
    return tuple(int(lo[k] + (hi[k] - lo[k]) * level) for k in range(3))


# --- recolours: (hue 0..360, saturation, value) -> new colour, or None to keep it ------------------------------------

def rue_cloth(h, s, v):
    return ramp(v * 1.15, RED) if 65 < h < 175 and s > .15 else None


def rue_trim(h, s, v):
    if (h < 22 or h > 345) and s > .62 and v > .45:
        return ramp(v * 1.05, WHITE)
    return rue_cloth(h, s, v)


def rue_boot(h, s, v):
    return ramp(v * .85, BLACK) if s > .2 or v < .55 else None


def mint_coat(h, s, v):
    if 200 < h < 290 and s > .18:
        return ramp(v * .86, RED)
    return ramp(.25 + v * 1.5, GOLD) if (h < 60 or h > 330) and v < .5 else None


def mint_band(h, s, v):
    return ramp(v * .86, RED) if 200 < h < 290 and s > .12 else None


def mint_boot(h, s, v):
    return ramp(v * .8, BLACK) if s > .35 else ramp(v, WHITE)


def word(rgb):
    r, g, b = (min(31, round(c * 31 / 255)) for c in rgb)
    return (r | g << 5 | b << 10) or 0x0421  # 0 would be transparent


def recoloured(row, fn):
    out = []
    for w in row:
        r, g, b, a = character_tex.rgba(w)
        h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
        new = fn(h * 360, s, v) if a else None
        out.append(word(new) if new else w)
    return out


# --- new geometry: faces are dicts p (3 or 4 model-space corners, in rim order), tile, uv, rgb, inside --------------
# `inside` is a point behind the face: orient() winds the face away from it.

def ring(c, rx, rz, n=10, tx=0, tz=0):
    out = []
    for i in range(n):
        a = 2 * math.pi * i / n
        x, y, z = rx * math.sin(a), 0, -rz * math.cos(a)
        y, z = y * math.cos(tx) - z * math.sin(tx), y * math.sin(tx) + z * math.cos(tx)
        x, y = x * math.cos(tz) - y * math.sin(tz), x * math.sin(tz) + y * math.cos(tz)
        out.append((c[0] + x, c[1] + y, c[2] + z))
    return out


def mean(points):
    return tuple(sum(p[k] for p in points) / len(points) for k in range(3))


def grey(*shades):
    return [(min(255, int(128 * s)),) * 3 for s in shades]


def loft(rings, tile, shades, tube=None):
    """Quads between consecutive rings. `tube` gives, per column, the point inside a closed band (fur, scarf)."""
    out = []
    for k in range(len(rings) - 1):
        a, b, n = rings[k], rings[k + 1], len(rings[k])
        middle = mean(a + b)
        for i in range(n):
            j = (i + 1) % n
            out.append(dict(p=[a[i], a[j], b[j], b[i]], tile=tile, uv=[(0, 31), (15, 31), (15, 0), (0, 0)],
                            rgb=grey(shades[k], shades[k], shades[k + 1], shades[k + 1]),
                            inside=mean([tube[i], tube[j]]) if tube else middle))
    return out


def band(rings, tile, shades):
    """A closed ring-shaped band: the inside is the middle of its own cross-section, not the head."""
    return loft(rings, tile, shades, [mean([r[i] for r in rings]) for i in range(len(rings[0]))])


def cap(rim, tip, inside, tile):
    return [dict(p=[rim[i], rim[(i + 1) % len(rim)], tip], tile=tile, uv=[(0, 31), (15, 31), (15, 0)], rgb=grey(1, 1, 1),
                 inside=inside) for i in range(len(rim))]


def ball(c, r, tile):
    g = (1 + 5 ** .5) / 2
    v = [(-1, g, 0), (1, g, 0), (-1, -g, 0), (1, -g, 0), (0, -1, g), (0, 1, g), (0, -1, -g), (0, 1, -g), (g, 0, -1),
         (g, 0, 1), (-g, 0, -1), (-g, 0, 1)]
    faces = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6),
             (7, 1, 8), (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10),
             (8, 6, 7), (9, 8, 1)]
    s = r / (1 + g * g) ** .5
    v = [tuple(c[k] + p[k] * s for k in range(3)) for p in v]
    return [dict(p=[v[i] for i in f], tile=tile, uv=[(0, 31), (15, 31), (15, 0)], rgb=grey(1, 1, 1), inside=c) for f in faces]


def fur(c, r, h, tx, b=12):
    def up(y):
        return (c[0], c[1] - y * math.cos(tx), c[2] - y * math.sin(tx))
    return band([ring(up(0), r - b, r - b, tx=tx), ring(up(h * .25), r + b, r + b, tx=tx),
                 ring(up(h * .8), r + b * .8, r + b * .8, tx=tx), ring(up(h), r - b, r - b, tx=tx)],
                'fur', [.8, .95, 1.05, 1.0])


# The floppy tip: per ring (dx, dy, dz, radius factor, extra tilt x, tilt z), then the pompom (dx, dy, dz, radius).
FLOP = [(0, -10, 0, .98, 0, 0), (4, -62, 6, .86, -4, 6), (18, -112, 18, .64, -10, 22), (58, -146, 34, .42, -14, 55),
        (108, -134, 48, .24, -14, 95), (134, -96, 54, .12, -14, 120)]
POM = (140, -66, 56, 34)


def santa_hat(c, r, tilt, side, h):
    """side 1 flops to +x, -1 to -x."""
    tx = RAD(tilt)
    rings = [ring((c[0] + side * dx, c[1] + dy, c[2] + dz), r * k, r * k, tx=tx + RAD(ax), tz=side * RAD(az))
             for dx, dy, dz, k, ax, az in FLOP]
    last = FLOP[-1]
    tip = (c[0] + side * last[0], c[1] + last[1], c[2] + last[2])
    pom = (c[0] + side * POM[0], c[1] + POM[1], c[2] + POM[2])
    return (fur(c, r * 1.02, h, tx) + loft(rings, 'red', [.8] + [1 + .05 * i for i in range(len(rings) - 1)])
            + cap(rings[-1], tip, mean(rings[-2]), 'red') + ball(pom, POM[3], 'fur'))


def hair_locks(c, tilt):
    """White hair below the brim: (degrees from the front, half width, drop, sideways sweep, radius)."""
    out, tx = [], RAD(tilt)
    for deg, w, drop, sweep, r in ((-74, .34, 66, 8, 99), (-50, .24, 40, 16, 103), (-6, .22, 36, 8, 104),
                                   (50, .24, 40, -14, 103), (74, .34, 66, -8, 99)):
        def at(t, rr, dy):
            x, z = rr * math.sin(t), -rr * math.cos(t)
            return (c[0] + x, c[1] + dy - z * math.sin(tx), c[2] + z)
        t = RAD(deg)
        a, b, ridge, tip = at(t - w, r, -16), at(t + w, r, -16), at(t, r + 7, -14), at(t, r + 1, drop)
        tip = (tip[0] + sweep, tip[1], tip[2])
        for p, shades in (((a, ridge, tip), (1.05, 1.1, 1)), ((ridge, b, tip), (.95, .9, .86))):
            rgb = [(int(g[0] * .97), int(g[1] * .96), min(135, int(g[2] * 1.06))) for g in grey(*shades)]
            out.append(dict(p=list(p), tile='fur', uv=[(3, 3)] * 3, rgb=rgb, inside=(c[0], c[1], c[2])))
    return out


def scarf():
    out = band([ring((10, -672, 62), 84, 78), ring((10, -690, 62), 96, 88), ring((10, -716, 62), 92, 84),
                ring((10, -730, 62), 66, 60)], 'knit', [1, 1, 1, 1])
    tail, w = [(-34, -694, -22), (-42, -640, -22), (-48, -570, -16), (-46, -500, -30)], 22
    for a, b in zip(tail, tail[1:]):
        out.append(dict(p=[(a[0] - w, a[1], a[2]), (a[0] + w, a[1], a[2]), (b[0] + w, b[1], b[2]), (b[0] - w, b[1], b[2])],
                        tile='knit', uv=[(0, 0), (15, 0), (15, 31), (0, 31)], rgb=grey(1, 1, 1, 1),
                        inside=(a[0], a[1], a[2] + 100)))
    return out


# --- cloth tiles: one palette row (index 0 transparent) shared by all of them -----------------------------------------

CLOTH = [ramp(k / 8, RED) for k in range(9)] + [ramp(k / 5, WHITE) for k in range(6)]


def tile_rows(name, h):
    """16 pixels wide, h rows of 4-bit values. Deterministic: the same disc bakes the same recipe."""
    rnd = random.Random(name)
    rows = []
    for y in range(h):
        row = []
        for x in range(16):
            n = rnd.random()
            if name == 'fur':
                rgb = ramp(.62 + .3 * ((x * 5 + y * 3 + int(n * 5)) % 7) / 7 + .08 * n, WHITE)
            elif name == 'red':
                fold = (0, .4, .8, 1, .9, .5, .1, -.2)[x // 2]
                rgb = ramp(.62 + .16 * fold + .05 * (n - .5) - .10 * y / (h - 1), RED)
            else:  # knit: two red stripes, then a white one
                rgb = ramp(.55 + .18 * ((x + y % 4) % 4 < 2), WHITE if y // 6 % 3 == 2 else RED)
            row.append(1 + min(range(len(CLOTH)), key=lambda i: sum((CLOTH[i][k] - rgb[k]) ** 2 for k in range(3))))
        rows.append(row)
    return rows


# --- applying a costume to a parsed bundle ----------------------------------------------------------------------------

class Dress:
    def __init__(self, d):
        self.d, self.m, self.tex = d, character.parse(d), character_tex.parse(d)
        self.pose = character_anim.frame_pose(self.m, character_anim.parse(d)['anims'][0], 1)
        self.verts = character.rest_vertices(self.m, self.pose)
        self.entries, self.tiles = {}, {}

    def bones(self, pi, f):
        """Per corner, the bone that moves the vertex most."""
        out = []
        for ix in f['idx']:
            v = self.m['parts'][pi]['verts'][ix]
            out.append(max(v[1], key=lambda s: s[2])[0] if v[0] == 'w' else v[0])
        return out

    def heights(self, pi, f):
        return [self.verts[pi][ix][1] for ix in f['idx']]

    def recolour(self, wanted):
        """wanted: [(face, fn)]. A palette row nothing else uses is recoloured in place, so rows go as far as they can."""
        fns = {}
        for p in self.m['parts']:
            for f in p['faces']:
                if 'tex' in f:
                    fns.setdefault(self.tex['entries'][f['tex']]['clut'], {})[id(f)] = None
        for f, fn in wanted:
            fns[self.tex['entries'][f['tex']]['clut']][id(f)] = fn
        faces = {id(f): f for f, _fn in wanted}
        for clut, users in sorted(fns.items()):
            row = self.tex['palette'][clut:clut + 16]
            looks = {}
            for key, fn in users.items():
                looks.setdefault(tuple(recoloured(row, fn)) if fn else tuple(row), []).append(key)
            if tuple(row) not in looks:
                first = next(iter(looks))
                self.tex['palette'][clut:clut + 16] = first
                del looks[first]
            for look, keys in looks.items():
                if look == tuple(row):
                    continue
                new = self.add_palette(look)
                for key in keys:
                    faces[key]['tex'] = self.entry(self.tex['entries'][faces[key]['tex']], new)

    def pool_palette(self, texs, fn):
        """Recolour whole textures onto one shared palette row by rewriting their pixels: the nearest colours merge
        until 15 are left. Only for textures every face of which takes `fn`."""
        rows = {}
        for i in texs:
            e = self.tex['entries'][i]
            rec = self.tex['records'][character_tex.record_of(self.tex, e)]
            rows[i] = e, rec, recoloured(self.tex['palette'][e['clut']:e['clut'] + 16], fn)
        merged = {}
        for _e, rec, look in rows.values():
            for px in rec['rows']:
                for v in px:
                    if look[v]:
                        merged[look[v]] = merged.get(look[v], 0) + 1
        colours = [(w, {w}, n) for w, n in sorted(merged.items())]

        def gap(a, b):
            return sum((x - y) ** 2 for x, y in zip(character_tex.rgba(a[0]), character_tex.rgba(b[0])))
        while len(colours) > 15:
            i, j = min(((i, j) for i in range(len(colours)) for j in range(i)), key=lambda q: (gap(colours[q[0]], colours[q[1]]), q))
            a, b = colours[i], colours[j]
            colours[j] = (a if a[2] > b[2] else b)[0], a[1] | b[1], a[2] + b[2]
            del colours[i]
        clut = self.add_palette([0] + [c[0] for c in colours] + [0] * (15 - len(colours)))
        slot = {w: k + 1 for k, c in enumerate(colours) for w in c[1]}
        for e, rec, look in rows.values():
            rec['rows'] = [[slot[look[v]] if look[v] else 0 for v in px] for px in rec['rows']]
            e['clut'] = clut

    def add_palette(self, row):
        at = len(self.tex['palette'])
        self.tex['palette'] += row
        return at

    def entry(self, src, clut):
        key = (src['x'], src['y'], clut)
        if key not in self.entries:
            self.tex['entries'].append(dict(src, clut=clut))
            self.entries[key] = len(self.tex['entries']) - 1
        return self.entries[key]

    def add_tiles(self, places):
        """places: {tile: (x, y, rows)}. A tile over an existing record replaces its pixels."""
        clut = self.add_palette([0] + [word(c) for c in CLOTH])
        for name, (x, y, h) in places.items():
            rec = {'x': x, 'y': y, 'w': 16, 'h': h, 'rows': tile_rows(name, h)}
            old = [r for r in self.tex['records'] if r['x'] < x + 16 and x < r['x'] + r['w'] and r['y'] < y + h and y < r['y'] + r['h']]
            if old and [(r['x'], r['y'], r['w'], r['h']) for r in old] != [(x, y, 16, h)]:
                raise ValueError('tile %s at (%d, %d) overlaps other textures' % (name, x, y))
            if old:
                old[0].update(rec)
            else:
                self.tex['records'].append(rec)
            self.tiles[name] = (self.entry({'kind': 0, 'x': x, 'y': y, 'depth': 0}, clut), h)

    def attach(self, pi, bone, faces):
        """Add faces to part pi as rigid geometry on `bone`; corners at the same place share a vertex."""
        r, t = self.pose[bone]
        inv = inverse(r)
        part, pool = self.m['parts'][pi], {}
        for q in faces:
            n = len(q['p'])
            order = wind(q['p'], q['inside'])
            idx = []
            for k in order:
                key = tuple(round(v, 2) for v in q['p'][k])
                if key not in pool:
                    local = character.mat_vec(inv, tuple(key[i] - t[i] for i in range(3)))
                    pool[key] = bundle.add_vertex(part, bone, local)
                idx.append(pool[key])
            tex, h = self.tiles[q['tile']]
            uv = [(q['uv'][k][0], q['uv'][k][1] * (h - 1) // 31) for k in order]
            rgb = [q['rgb'][k] for k in order]
            if n == 4:  # the disc stores a quad as a strip: corners 0, 1, 3, 2 go round the rim
                idx, uv, rgb = ([s[0], s[1], s[3], s[2]] for s in (idx, uv, rgb))
            part['faces'].append({'type': QUAD if n == 4 else TRI, 'idx': tuple(idx), 'tex': tex, 'uv': uv, 'rgb': rgb})

    def finish(self):
        for p in self.m['parts']:
            p['faces'].sort(key=lambda f: f['type'])  # one group per type, as on the disc
        out = bundle.rebuild(self.d, bundle.mesh_section(self.d, self.m), bundle.tex_section(self.d, self.tex))
        bundle.check(out)
        return out


def inverse(a):
    (p, q, r), (s, t, u), (v, w, x) = a
    det = p * (t * x - u * w) - q * (s * x - u * v) + r * (s * w - t * v)
    return tuple(tuple(c / det for c in row) for row in (
        (t * x - u * w, r * w - q * x, q * u - r * t), (u * v - s * x, p * x - r * v, r * s - p * u),
        (s * w - t * v, q * v - p * w, p * t - q * s)))


FRONT = -1  # sign of (normal . outward) on the disc's own faces, tests/test_festive.py


def wind(p, inside):
    """Corner order that turns the face's front away from `inside`."""
    a, b, c = p[0], p[1], p[2]
    u, v = [b[k] - a[k] for k in range(3)], [c[k] - a[k] for k in range(3)]
    n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
    m = mean(p)
    out = sum(n[k] * (m[k] - inside[k]) for k in range(3))
    order = list(range(len(p)))
    return order if out * FRONT > 0 else [0] + order[:0:-1]


# --- the costumes -----------------------------------------------------------------------------------------------------

RUE_HEAD, RUE_POUCH, RUE_RIBBON, RUE_RIBBON_TIPS = 16, 36, {17, 19, 20, 21}, {20, 21}
RUE_HAT_TEX, RUE_TRIM_TEX = {13, 15, 16}, {0, 1, 4}
RUE_BOOT_TEX = (5, 6, 8, 9)  # every face of these is boot


def rue(d):
    s = Dress(d)
    head = s.m['parts'][3]
    head['faces'] = [f for f in head['faces']
                     if f.get('tex') not in RUE_HAT_TEX and (max(s.heights(3, f)) >= -880 or set(s.bones(3, f)) & RUE_RIBBON)]
    for f in head['faces']:
        bones = s.bones(3, f)
        if 'tex' not in f and set(bones) & RUE_RIBBON:
            f['rgb'] = [RIBBON_TIP if b in RUE_RIBBON_TIPS else RIBBON_LIGHT if max(c) > 180 else RIBBON_DARK
                        for b, c in zip(bones, f['rgb'])]
            f['type'] |= 1  # flat -> gouraud
    wanted = []
    for pi in (0, 1, 2):
        for f in s.m['parts'][pi]['faces']:
            if 'tex' not in f or f['tex'] in RUE_BOOT_TEX or RUE_POUCH in s.bones(pi, f):
                continue
            boot = pi and max(s.heights(pi, f)) > -190
            wanted.append((f, rue_boot if boot else rue_trim if f['tex'] in RUE_TRIM_TEX else rue_cloth))
    s.pool_palette(RUE_BOOT_TEX, rue_boot)
    s.recolour(wanted)
    s.add_tiles({'fur': (144, 0, 32), 'red': (160, 0, 32), 'knit': (176, 0, 32)})
    c = (18, -801, 64)
    s.attach(3, RUE_HEAD, santa_hat(c, 108, -6, -1, 48) + hair_locks(c, -6))
    s.attach(0, RUE_CHEST, scarf())
    return s.finish()


RUE_CHEST = 14
MINT_HEAD = 34
MINT_COAT_TEX, MINT_BAND_TEX, MINT_BOOT_TEX = {3, 4, 6, 7, 8, 11, 12}, {19, 21}, {1, 2}


def mint(d):
    s = Dress(d)
    wanted = []
    for p in s.m['parts']:
        for f in p['faces']:
            for tex, fn in ((MINT_COAT_TEX, mint_coat), (MINT_BAND_TEX, mint_band), (MINT_BOOT_TEX, mint_boot)):
                if f.get('tex') in tex:
                    wanted.append((f, fn))
    s.recolour(wanted)
    s.add_tiles({'red': (240, 80, 32), 'fur': (240, 112, 16)})
    s.attach(6, MINT_HEAD, santa_hat((4, -792, 50), 104, -20, 1, 46))
    return s.finish()


COSTUMES = {'rue': (RUE_FILE, rue), 'mint': (MINT_FILE, mint)}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out')
    ap.add_argument('--disc', help='disc image (default: $TOF_DISC)')
    ap.add_argument('--files', help='directory with the extracted files, instead of the disc')
    ap.add_argument('--bundles', action='store_true', help='also write the finished bundles')
    a = ap.parse_args(argv)
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    for name, (index, dress) in COSTUMES.items():
        orig = (Path(a.files) / ('%04d.bin' % index)).read_bytes() if a.files else override.read_original(override._disc(a.disc), index)
        new = dress(orig)
        text = '%s\n%s' % (override.MAGIC, override.make_recipe(index, orig, new))
        (out / ('xmas-%s.tofovr' % name)).write_text(text, encoding='ascii', newline='\n')
        if a.bundles:
            (out / ('xmas-%s.bin' % name)).write_bytes(new)
        faces = sum(len(p['faces']) for p in character.parse(new)['parts'])
        print('xmas-%s: file %d, %d faces, %d -> %d bytes' % (name, index, faces, len(orig), len(new)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
