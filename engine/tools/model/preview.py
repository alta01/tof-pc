"""Render a character bundle to a PNG: front and side views, textured.

  py -3.14 -m tools.model.preview BUNDLE OUT.png [--size 480] [--anim N [--frame F]] [--flat]

Without --anim the pose is the bundle's pose table. With it, frame F (default 1) of animation N.
--frame all writes a strip of every frame, front view only. --flat ignores the textures.

A small z-buffer rasteriser with no dependencies. It is a check that the skeleton, the animation and the
texture coordinates put things where they belong; lighting and semi-transparency are not modelled.
"""
import sys
from pathlib import Path

from tof.formats import character, character_anim, character_tex
from tools import vram_texture as vt

BACKGROUND = (40, 44, 52)


def triangles(m, verts=None, origins=None):
    """[(p0, p1, p2, rgb, uvs)] in model space. A quad is a strip of two triangles.

    verts: one {pool index: position} per part; the rest pose if omitted.
    origins: texture id -> atlas pixel (character_tex.atlas). uvs is three atlas pixels for a face
    whose texture is in it, else None."""
    verts = verts or character.rest_vertices(m)
    out = []
    for pi, p in enumerate(m['parts']):
        for f in p['faces']:
            pts = [verts[pi][i] for i in f['idx']]
            rgb = tuple(sum(c[k] for c in f['rgb']) // len(f['rgb']) for k in range(3))
            uv = None
            if 'uv' in f:
                # textured faces modulate a texture; 128 is neutral, so show them twice as bright
                rgb = tuple(min(255, 2 * c) for c in rgb)
                o = (origins or {}).get(f['tex'])
                if o:
                    uv = [(o[0] + u, o[1] + v) for u, v in f['uv']]
            out.append((pts[0], pts[1], pts[2], rgb, uv and uv[:3]))
            if len(pts) == 4:
                out.append((pts[1], pts[3], pts[2], rgb, uv and [uv[1], uv[3], uv[2]]))
    return out


def draw(buf, zbuf, size, x0, tris, view, scale, centre, img=None, stride=None):
    """view maps a model point to (right, up, depth); larger depth is nearer the viewer.

    img: atlas rows of (r, g, b, a) for triangles that carry uvs. stride: row length of buf."""
    half = size / 2
    stride = stride or 2 * size
    for a, b, c, rgb, uv in tris:
        pts = []
        for p in (a, b, c):
            r, u, dep = view(p)
            pts.append((half + (r - centre[0]) * scale, half - (u - centre[1]) * scale, dep))
        (ax, ay, az), (bx, by, bz), (cx, cy, cz) = pts
        area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
        if abs(area) < 1e-9:
            continue
        # shade by how much the face turns toward the viewer
        nx = (by - ay) * (cz - az) - (bz - az) * (cy - ay)
        ny = (bz - az) * (cx - ax) - (bx - ax) * (cz - az)
        norm = (nx * nx + ny * ny + area * area) ** 0.5
        shade = 0.45 + 0.55 * abs(area) / norm
        col = tuple(int(ch * shade) for ch in rgb)
        for y in range(max(0, int(min(ay, by, cy))), min(size - 1, int(max(ay, by, cy)) + 1) + 1):
            for x in range(max(0, int(min(ax, bx, cx))), min(size - 1, int(max(ax, bx, cx)) + 1) + 1):
                px, py = x + 0.5, y + 0.5
                w0 = ((bx - px) * (cy - py) - (by - py) * (cx - px)) / area
                w1 = ((cx - px) * (ay - py) - (cy - py) * (ax - px)) / area
                w2 = 1 - w0 - w1
                if w0 < 0 or w1 < 0 or w2 < 0:
                    continue
                z = w0 * az + w1 * bz + w2 * cz
                k = y * stride + x0 + x
                if z <= zbuf[k]:
                    continue
                if uv and img:
                    tu = int(w0 * uv[0][0] + w1 * uv[1][0] + w2 * uv[2][0])
                    tv = int(w0 * uv[0][1] + w1 * uv[1][1] + w2 * uv[2][1])
                    texel = img[min(max(tv, 0), len(img) - 1)][min(max(tu, 0), len(img[0]) - 1)]
                    if not texel[3]:
                        continue        # colour 0 is transparent
                    zbuf[k] = z
                    buf[k] = tuple(min(255, int(texel[i] * rgb[i] / 255 * shade)) for i in range(3))
                else:
                    zbuf[k] = z
                    buf[k] = col


def _bounds(tris):
    pts = [p for t in tris for p in t[:3]]
    lo = [min(p[k] for p in pts) for k in range(3)]
    hi = [max(p[k] for p in pts) for k in range(3)]
    return lo, hi


def _png(buf, width, height):
    rgba = bytearray()
    for r, g, b in buf:
        rgba += bytes((r, g, b, 255))
    return vt.png(width, height, bytes(rgba))


def _atlas(tex):
    """(atlas rows, origins), or (None, None) without textures."""
    return character_tex.atlas(tex)[2:] if tex else (None, None)


def render(m, size=480, verts=None, tex=None):
    """PNG bytes: front and side views. tex is a character_tex.parse result, or None for flat colours."""
    img, origins = _atlas(tex)
    tris = triangles(m, verts, origins)
    lo, hi = _bounds(tris)
    mid = [(lo[k] + hi[k]) / 2 for k in range(3)]
    scale = (size - 24) / max(hi[k] - lo[k] for k in range(3))
    buf = [BACKGROUND] * (2 * size * size)
    zbuf = [float('-inf')] * (2 * size * size)
    # PlayStation model space: x right, y down, z away from a viewer in front of the model
    draw(buf, zbuf, size, 0, tris, lambda p: (p[0], -p[1], -p[2]), scale, (mid[0], -mid[1]), img)
    draw(buf, zbuf, size, size, tris, lambda p: (p[2], -p[1], p[0]), scale, (mid[2], -mid[1]), img)
    return _png(buf, 2 * size, size)


def render_strip(m, an, size=200, tex=None):
    """PNG bytes: every frame of an animation side by side, front view, one scale for all frames."""
    img, origins = _atlas(tex)
    frames = []
    for f in range(1, an['frames'] + 1):
        verts = character.rest_vertices(m, character_anim.frame_pose(m, an, f))
        frames.append(triangles(m, verts, origins))
    lo, hi = _bounds([t for tris in frames for t in tris])
    mid = [(lo[k] + hi[k]) / 2 for k in range(3)]
    scale = (size - 12) / max(hi[k] - lo[k] for k in range(3))
    width = size * len(frames)
    buf = [BACKGROUND] * (width * size)
    zbuf = [float('-inf')] * (width * size)
    for i, tris in enumerate(frames):
        draw(buf, zbuf, size, i * size, tris, lambda p: (p[0], -p[1], -p[2]), scale, (mid[0], -mid[1]), img, width)
    return _png(buf, width, size)


def main(argv):
    opts = {'--size': '480', '--anim': None, '--frame': '1'}
    for flag in opts:
        if flag in argv:
            k = argv.index(flag)
            opts[flag] = argv[k + 1]
            argv = argv[:k] + argv[k + 2:]
    flat = '--flat' in argv
    argv = [a for a in argv if a != '--flat']
    if len(argv) != 2:
        print(__doc__)
        return 2
    d = Path(argv[0]).read_bytes()
    m = character.parse(d)
    tex = None if flat else character_tex.parse(d)
    size = int(opts['--size'])
    if opts['--anim'] is None:
        data = render(m, size, tex=tex)
    else:
        an = character_anim.parse(d)['anims'][int(opts['--anim'])]
        if an is None:
            print('the bundle has no animation', opts['--anim'])
            return 1
        if opts['--frame'] == 'all':
            data = render_strip(m, an, size, tex)
        else:
            verts = character.rest_vertices(m, character_anim.frame_pose(m, an, int(opts['--frame'])))
            data = render(m, size, verts, tex)
    Path(argv[1]).write_bytes(data)
    print('wrote', argv[1])
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
