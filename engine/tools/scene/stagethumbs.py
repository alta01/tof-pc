"""Low-poly thumbnails of every stage (room geometry) for the Scene Studio scene picker, straight from the disc.

  py -3.14 -m tools.scene.stagethumbs [--disc BIN] [--catalog out/catalog/maps.json] [-o out/stages]
                                      [--stage ID ...] [--max-tris 2000] [--size 320x180]

Needs the map catalog first (`py -3.14 -m tools.scene.mapcatalog build --disc BIN`), which lists the 134 stages and
the files each one loads. For every stage it writes, under ignored out/ (disc-derived: never commit or publish):
  <out>/<id>.glb          full geometry, y up (glTF Y = -world y, Z = -world z, as tools/rip/gltf.py), one colour
                          per corner: the face's mean texel times its corner colour / 128, or the corner colour
                          for an untextured face. No texture images, so the file stays small.
  <out>/thumbs/<id>.png   320 x 180 orthographic view, 35 degrees down at 45 degrees around, faces turned away
                          from the camera left out (so ceilings do not hide the room), textured per pixel the way
                          the PS1 shades it (texel * colour / 128). Only the --max-tris faces that cover the most
                          screen area are drawn: the low-poly look the picker wants, and a bounded render time.
  <out>/index.json        per stage: id, the map ids that load it, room, triangle counts, files (repo-relative),
                          ok or error.
-o assets/stages writes straight into the private asset repo's layout (assets/README.md); the default is out/.
Bare meshes (no colour attributes; tof/formats/stage.py) are left out of both files and counted in index.json.
One stage failing is recorded in index.json and never stops the batch. Format: tof/formats/stage.py.
"""
import argparse
import json
import math
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tof.formats import stage as S  # noqa: E402
from tools.scene import mapcatalog as MC  # noqa: E402
from tools.vram_texture import png  # noqa: E402

AZIMUTH, ELEVATION = 45.0, 35.0
FRAME_PCT = 0.02          # framing ignores the outermost 2% of points on each side (stray far-off planes)
SUPERSAMPLE = 2
BACKGROUND = (24, 26, 30)


def camera(az=AZIMUTH, el=ELEVATION):
    """Project a world point (game axes, y down) to (screen x, screen y up, depth: larger is farther)."""
    a, e = math.radians(az), math.radians(el)
    ca, sa, ce, se = math.cos(a), math.sin(a), math.cos(e), math.sin(e)

    def proj(p):
        x, y, z = p[0], -p[1], p[2]
        xr, zr = x * ca - z * sa, x * sa + z * ca
        return (xr, y * ce + zr * se, -y * se + zr * ce)
    return proj, (0.0, -se, ce)


def face_normal_up(t):
    """Normal of a triangle in (x, -y, z) axes, the winding in which floors face up on the disc's stages."""
    a, b, c = [(p[0], -p[1], p[2]) for p in t[:3]]
    u = [b[i] - a[i] for i in range(3)]
    v = [c[i] - a[i] for i in range(3)]
    return (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])


def shade(texel_rgb, rgb):
    return tuple(min(255, texel_rgb[k] * rgb[k] // 128) for k in range(3))


def mean_texel(pack, f):
    """Mean opaque texel over a face's (u, v) bounding box (sampled 4 x 4), or None."""
    us = [uv[0] for uv in f['uv']]
    vs = [uv[1] for uv in f['uv']]
    acc, n = [0, 0, 0], 0
    for i in range(4):
        for j in range(4):
            u = min(us) + (max(us) - min(us)) * (i + 0.5) / 4
            v = min(vs) + (max(vs) - min(vs)) * (j + 0.5) / 4
            c = S.texel(pack, f['tex'], int(u), int(v))
            if c:
                acc = [acc[k] + c[k] for k in range(3)]
                n += 1
    return tuple(x // n for x in acc) if n else None


def render(tris, pack, size, max_tris):
    """Z-buffered orthographic render. tris from S.triangles. Returns (rgba bytes, triangles drawn)."""
    W, H = size[0] * SUPERSAMPLE, size[1] * SUPERSAMPLE
    proj, fwd = camera()
    toward = tuple(-x for x in fwd)
    items = []
    for t in tris:
        n = face_normal_up(t)
        if n[0] * toward[0] + n[1] * toward[1] + n[2] * toward[2] <= 0:
            continue
        q = [proj(p) for p in t[:3]]
        area = abs((q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) - (q[2][0] - q[0][0]) * (q[1][1] - q[0][1])) / 2
        if area > 0:
            items.append((area, q, t))
    items.sort(key=lambda it: -it[0])
    items = items[:max_tris]
    if not items:
        raise ValueError('no faces turned toward the camera')
    xs = sorted(p[0] for _a, q, _t in items for p in q)
    ys = sorted(p[1] for _a, q, _t in items for p in q)
    k = int(len(xs) * FRAME_PCT)
    x0, x1, y0, y1 = xs[k], xs[-1 - k], ys[k], ys[-1 - k]
    scale = 0.92 * min(W / max(x1 - x0, 1), H / max(y1 - y0, 1))
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    color = [BACKGROUND] * (W * H)
    depth = [math.inf] * (W * H)
    for _area, q, t in items:
        f = t[6]
        pts = [((p[0] - cx) * scale + W / 2, H / 2 - (p[1] - cy) * scale, p[2]) for p in q]
        corner = [tuple(c) for c in t[3:6]]
        uv = [f['uv'][k] for k in t[7]] if 'tex' in f else None
        if uv is not None and f['tex'] >= len(pack['records']):
            uv = None                # texture borrowed from outside the pack: corner colour only
        (ax, ay, az), (bx, by, bz), (qx, qy, qz) = pts
        den = (by - qy) * (ax - qx) + (qx - bx) * (ay - qy)
        if abs(den) < 1e-9:
            continue
        minx, maxx = max(0, int(min(ax, bx, qx))), min(W - 1, int(max(ax, bx, qx)) + 1)
        miny, maxy = max(0, int(min(ay, by, qy))), min(H - 1, int(max(ay, by, qy)) + 1)
        for py in range(miny, maxy + 1):
            sy = py + 0.5
            for px in range(minx, maxx + 1):
                sx = px + 0.5
                w0 = ((by - qy) * (sx - qx) + (qx - bx) * (sy - qy)) / den
                w1 = ((qy - ay) * (sx - qx) + (ax - qx) * (sy - qy)) / den
                w2 = 1 - w0 - w1
                if w0 < 0 or w1 < 0 or w2 < 0:
                    continue
                z = w0 * az + w1 * bz + w2 * qz
                o = py * W + px
                if z >= depth[o]:
                    continue
                rgb = tuple(int(w0 * corner[0][k] + w1 * corner[1][k] + w2 * corner[2][k]) for k in range(3))
                if uv is not None:
                    u = int(w0 * uv[0][0] + w1 * uv[1][0] + w2 * uv[2][0])
                    v = int(w0 * uv[0][1] + w1 * uv[1][1] + w2 * uv[2][1])
                    tx = S.texel(pack, f['tex'], u, v)
                    if tx is None:
                        continue      # transparent texel: a hole
                    rgb = shade(tx, rgb)
                depth[o] = z
                color[o] = rgb
    out = bytearray()
    w, h = size
    s2 = SUPERSAMPLE * SUPERSAMPLE
    for y in range(h):
        for x in range(w):
            acc = [0, 0, 0]
            for dy in range(SUPERSAMPLE):
                row = (y * SUPERSAMPLE + dy) * W + x * SUPERSAMPLE
                for dx in range(SUPERSAMPLE):
                    c = color[row + dx]
                    acc[0] += c[0]
                    acc[1] += c[1]
                    acc[2] += c[2]
            out += bytes((acc[0] // s2, acc[1] // s2, acc[2] // s2, 255))
    return bytes(out), len(items)


def write_glb(tris, pack, path):
    """Positions and per-corner COLOR_0 (unsigned byte, normalized), one primitive, no indices."""
    pos, col = bytearray(), bytearray()
    lo, hi = [math.inf] * 3, [-math.inf] * 3
    cache = {}
    for t in tris:
        f = t[6]
        base = None
        if 'tex' in f and f['tex'] < len(pack['records']):
            key = id(f)
            if key not in cache:
                cache[key] = mean_texel(pack, f)
            base = cache[key]
        for p, c in zip(t[:3], t[3:6]):
            g = (float(p[0]), float(-p[1]), float(-p[2]))
            pos += struct.pack('<3f', *g)
            lo = [min(lo[k], g[k]) for k in range(3)]
            hi = [max(hi[k], g[k]) for k in range(3)]
            rgb = shade(base, c) if base else tuple(c)
            col += bytes((rgb[0], rgb[1], rgb[2], 255))
    n = len(tris) * 3
    gltf = {
        'asset': {'version': '2.0', 'generator': 'tools.scene.stagethumbs'},
        'extensionsUsed': ['KHR_materials_unlit'],
        'scene': 0, 'scenes': [{'nodes': [0]}],
        'nodes': [{'mesh': 0, 'name': 'stage', 'extras': {'axes': 'X = x, Y = -y, Z = -z (game map units)'}}],
        'materials': [{'pbrMetallicRoughness': {'baseColorFactor': [1, 1, 1, 1]}, 'doubleSided': True,
                       'extensions': {'KHR_materials_unlit': {}}}],
        'meshes': [{'primitives': [{'attributes': {'POSITION': 0, 'COLOR_0': 1}, 'material': 0}]}],
        'buffers': [{'byteLength': len(pos) + len(col)}],
        'bufferViews': [{'buffer': 0, 'byteOffset': 0, 'byteLength': len(pos)},
                        {'buffer': 0, 'byteOffset': len(pos), 'byteLength': len(col)}],
        'accessors': [{'bufferView': 0, 'componentType': 5126, 'count': n, 'type': 'VEC3', 'min': lo, 'max': hi},
                      {'bufferView': 1, 'componentType': 5121, 'normalized': True, 'count': n, 'type': 'VEC4'}],
    }
    js = json.dumps(gltf, separators=(',', ':')).encode()
    js += b' ' * (-len(js) % 4)
    binc = bytes(pos + col)
    binc += b'\0' * (-len(binc) % 4)
    body = struct.pack('<II', len(js), 0x4E4F534A) + js + struct.pack('<II', len(binc), 0x004E4942) + binc
    Path(path).write_bytes(struct.pack('<III', 0x46546C67, 2, 12 + len(body)) + body)


def repo_path(p):
    """A path relative to the tof-re root (assets/stages/... or out/stages/...), never absolute: assets/README.md
    wants repo-relative paths in index files."""
    p = Path(p).resolve()
    return p.relative_to(ROOT).as_posix() if p.is_relative_to(ROOT) else p.name


def stage_rows(catalog):
    maps_of, room_of = {}, {}
    for m in catalog['maps']:
        for s in m.get('scripts', [])[:1]:
            if s.get('stage') is not None:
                maps_of.setdefault(s['stage'], []).append(m['hex'])
    for i, r in enumerate(catalog.get('rooms', [])):
        for sid in r.get('stages', []):
            room_of[sid] = r.get('id', i)
    return [(st, maps_of.get(st['id'], []), room_of.get(st['id'])) for st in catalog['stages']]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--disc')
    ap.add_argument('--catalog', default=str(MC.DEFAULT_OUT))
    ap.add_argument('-o', '--out', default=str(ROOT / 'out' / 'stages'))
    ap.add_argument('--stage', type=int, nargs='+', help='only these stage ids')
    ap.add_argument('--max-tris', type=int, default=2000)
    ap.add_argument('--size', default='320x180')
    a = ap.parse_args(argv)
    size = tuple(int(x) for x in a.size.lower().split('x'))
    cat_path = Path(a.catalog)
    if not cat_path.is_file():
        sys.exit('no map catalog at %s: run `py -3.14 -m tools.scene.mapcatalog build --disc BIN` first' % cat_path)
    catalog = json.loads(cat_path.read_text(encoding='utf-8'))
    mi = MC.M.MapIndex(MC.M.disc_path(a.disc))
    out = Path(a.out)
    (out / 'thumbs').mkdir(parents=True, exist_ok=True)
    index = []
    for st, maps, room in stage_rows(catalog):
        sid = st['id']
        if a.stage and sid not in a.stage:
            continue
        row = {'stage': sid, 'maps': maps, 'room': room}
        t0 = time.time()
        try:
            m = S.load(mi.read(5, st['rels'][1]))
            pack = S.texture_pack(mi.read(5, st['rels'][0]))
            tris = S.triangles(m)
            rgba, drawn = render(tris, pack, size, a.max_tris)
            thumb = out / 'thumbs' / ('%d.png' % sid)
            thumb.write_bytes(png(size[0], size[1], rgba))
            glb = out / ('%d.glb' % sid)
            write_glb(tris, pack, glb)
            borrowed = sum(1 for mesh in m['meshes'] for f in mesh['faces']
                           if 'tex' in f and f['tex'] >= len(pack['records']))
            bare = sum(len(x['faces']) for x in m['meshes'] if x['bare'])
            row.update(ok=True, triangles=len(tris), drawn=drawn, bare_faces_skipped=bare,
                       textures=len(pack['records']),
                       faces_tex_outside_pack=borrowed, notes=m['notes'],
                       thumb=repo_path(thumb), glb=repo_path(glb))
        except (ValueError, IndexError, struct.error) as e:
            row.update(ok=False, error='%s: %s' % (type(e).__name__, e))
        secs = time.time() - t0     # console only: index.json must not change when nothing else does
        index.append(row)
        print('stage %3d %s %s' % (sid, 'ok ' if row['ok'] else 'ERR', row.get('error') or
                                   '%d tris, %d drawn, %.1fs' % (row['triangles'], row['drawn'], secs)),
              flush=True)
    doc = {'tool': 'tools.scene.stagethumbs', 'disc': catalog.get('disc'), 'size': list(size),
           'camera': {'azimuth': AZIMUTH, 'elevation': ELEVATION, 'projection': 'orthographic'},
           'max_tris': a.max_tris, 'stages': index}
    (out / 'index.json').write_text(json.dumps(doc, indent=1) + '\n', encoding='utf-8', newline='\n')
    ok = sum(r['ok'] for r in index)
    print('%d of %d stages rendered -> %s' % (ok, len(index), out))
    return 0 if ok == len(index) else 1


if __name__ == '__main__':
    sys.exit(main())
