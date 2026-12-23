"""Stage model: a map's room geometry, the LZ-packed second file of resource list 5 (see tools/scene/mapcatalog.py).

  py -3.14 -m tof.formats.stage FILE...          print the layout of each (LZ-packed or decoded) stage model
  py -3.14 -m tof.formats.stage FILE --obj OUT   also write the geometry as an OBJ (vertex colours, no textures)

Read from the decoded bytes of all 134 stages on the USA disc (2026-12-16); every field below holds on each of them
(tests/test_stage.py walks them all when a disc is given). The engine's stage loader (8001d5c8 type 3) is not traced
yet, so the meanings are structural, not read from code, except where noted. All values are little-endian.

  LZ              the file is packed with the decoder at 0x800483a0 (tof.formats.character_tex.lz_decode).
  header (0x2c)   u32 0; u8 nparts, 0, u8 0x67, 0; u16 nmeshes, u16 1; u32 0, 0; u32 off_parts (always 0x2c),
                  off_pool (= 0x2c + 32 * nparts), off_meshes, off_tail; two more u32 that look like RAM addresses
                  of the loader and are not used here. The tail is 8 to 13 bytes, not decoded.
  part (32)       u8 id, u8 id, u16 0, u16 flag (0 or 1), u16 0 x 4, u16 0x67, u32 ?, u32 0x670000-ish, u16 4096 x 3,
                  u16 0x41. The three 4096 read as a 4.12 scale of 1 and every rotation/translation field is 0 on
                  every stage, so mesh vertices are already in world units. Parts are kept for the record only.
  mesh (48)       u16 ?, u16 nfaces, u16 nverts, u16 ngroups; u32 off_groups, off_faces, off_verts, off_attrs, 0, 0;
                  s16 x 8: two bounding corners as (x, y, z, 0). The layout of the first 28 bytes is the character
                  bundle's part (tof.formats.character), but faces hold u16 indices, and several meshes share one
                  vertex pool: off_verts names the pool's start, and indices count from there. nverts is not a bound
                  on the indices; the pool runs up to the next group table. Offsets are from the start of the
                  decoded model.
  group (4)       u16 count, u8 0x77, u8 type: bit 3 quad, low 3 bits the face mode as in character bundles
                  (0 flat, 1 gouraud, 3 flat textured, 4 and 5 gouraud textured). Bits 0x20 and 0x40 are not
                  understood (0x20 is set on almost every group). Mode 2 occurs on 15 faces of the whole disc;
                  its attribute size is taken from the gap to the next attribute block (see parse).
  face (8)        u16 x 4 pool indices (a triangle repeats its last).
  attributes      per face in group order, unaligned, as in character bundles (character.attr_size): colour(s),
                  then for textured faces a u8 texture id and (u, v) per corner.
  pool vertex (8) s16 x, y, z, u16 0.
  bare meshes     off_attrs 0: no attribute block at all. Found on some stages as one flat-triangle group (type 0x20)
                  with a bounding box far larger than the room (stage 223: +-30720). They have no colour, so
                  they are taken for collision or culling volumes and are not drawn by tools that use this module;
                  reading attributes from offset 0 painted thumbnails with header bytes as colours.

World axes are the game's: y grows downward (floors have the smallest -y), as in tools/rip/topdown.py.
"""
import struct
import sys
from pathlib import Path

from tof.formats.character import attr_size
from tof.formats.character_tex import lz_decode

HEADER = struct.Struct('<I4BHH2I4I2I')
MESH = struct.Struct('<4H6I8h')


def decode(packed):
    """Decode an LZ-packed stage model file. Raises ValueError if it is not one."""
    if len(packed) < 8:
        raise ValueError('too short for an LZ stream')
    raw, _end = lz_decode(packed, 0)
    if len(raw) < HEADER.size or struct.unpack_from('<I', raw, 0)[0] != 0:
        raise ValueError('not a stage model')
    return bytes(raw)


def _mode2_size(start, count, end):
    """Attribute size of a mode-2 face: the bytes the mesh's other groups leave before the next block (end),
    shared out over its mode-2 faces. end is already reduced by the other groups' attributes."""
    if end is None or end <= start or (end - start) % count:
        raise ValueError('mode-2 faces at %#x: attribute size not determined' % start)
    return (end - start) // count


def parse(raw):
    """Parse a decoded stage model. Returns a dict: nparts, parts [bytes], meshes [dict], tail_len, notes.

    A mesh dict holds groups [(count, b2, type)], bbox ((x0, y0, z0), (x1, y1, z1)) and faces. A face is a dict:
    type, idx (3 or 4 pool indices), xyz (one world point per corner), rgb (one per corner), and for textured
    faces tex and uv. notes lists structural surprises (empty on every disc stage).
    """
    if len(raw) < HEADER.size:
        raise ValueError('header truncated')
    (zero, nparts, _b5, tag, _b7, nmeshes, _one, _z1, _z2, o_parts, o_pool, o_meshes, o_tail,
     _r1, _r2) = HEADER.unpack_from(raw, 0)
    if zero != 0 or o_parts != 0x2c or o_pool != 0x2c + 32 * nparts:
        raise ValueError('not a stage model header (parts %#x, pool %#x, nparts %d)' % (o_parts, o_pool, nparts))
    if not o_pool <= o_meshes <= o_tail <= len(raw) or o_meshes + MESH.size * nmeshes > len(raw):
        raise ValueError('section offsets out of range')
    m = {'nparts': nparts, 'tag': tag, 'parts': [raw[o_parts + 32 * i:o_parts + 32 * i + 32] for i in range(nparts)],
         'meshes': [], 'tail_len': len(raw) - o_tail, 'notes': []}
    descs = [MESH.unpack_from(raw, o_meshes + MESH.size * i) for i in range(nmeshes)]
    group_starts = sorted({d[4] for d in descs})
    attr_starts = sorted({d[7] for d in descs})
    for i, d in enumerate(descs):
        _w0, nf, _nv, ng, og, of, ov, oa = d[:8]
        bbox = (tuple(d[10:13]), tuple(d[14:17]))
        later = [g for g in group_starts if g > ov]
        if not later:
            raise ValueError('mesh %d: no group table after its pool at %#x' % (i, ov))
        pool = (later[0] - ov) // 8
        groups = [struct.unpack_from('<HBB', raw, og + 4 * k) for k in range(ng)]
        if sum(g[0] for g in groups) != nf:
            m['notes'].append('mesh %d: group counts %d != nfaces %d' % (i, sum(g[0] for g in groups), nf))
        bare = oa == 0    # no attribute block: see the docstring (bare meshes)
        nxt = [x for x in attr_starts + group_starts + [o_meshes] if x > oa]
        attrs_end = None if bare else (min(nxt) if nxt else None)
        known = sum(c * attr_size(t) for c, _b, t in groups if t & 7 != 2)
        n2 = sum(c for c, _b, t in groups if t & 7 == 2)
        size2 = _mode2_size(oa, n2, None if attrs_end is None else attrs_end - known) if n2 and not bare else 0
        faces, a, fi = [], oa, 0
        for cnt, _b2, t in groups:
            n = 4 if t & 8 else 3
            mode = t & 7
            size = size2 if mode == 2 else attr_size(t)
            nc = n if mode in (1, 4, 5) else 1
            for _ in range(cnt):
                idx = struct.unpack_from('<4H', raw, of + 8 * fi)[:n]
                if max(idx) >= pool:
                    raise ValueError('mesh %d face %d: index %d outside pool of %d' % (i, fi, max(idx), pool))
                f = {'type': t, 'idx': idx,
                     'xyz': [struct.unpack_from('<3h', raw, ov + 8 * k) for k in idx]}
                if bare:
                    f['rgb'] = None
                elif mode != 2:
                    rgb = [tuple(raw[a + 3 * k:a + 3 * k + 3]) for k in range(nc)]
                    f['rgb'] = rgb if nc == n else rgb * n
                    if mode in (3, 4, 5):
                        b = a + 3 * nc
                        f['tex'] = raw[b]
                        f['uv'] = [tuple(raw[b + 1 + 2 * k:b + 3 + 2 * k]) for k in range(n)]
                else:
                    f['rgb'] = [(128, 128, 128)] * n
                faces.append(f)
                a += 0 if bare else size
                fi += 1
        # The next block starts on a 4-byte boundary (up to 3 bytes of padding). Some meshes are followed by a
        # larger gap (0x20 to 0x90 bytes, not decoded; kept in span['gap']). Running past the next block would
        # mean a wrong attribute size, so that is a note.
        if attrs_end is not None and a > attrs_end:
            m['notes'].append('mesh %d: attributes end at %#x, past the next block at %#x' % (i, a, attrs_end))
        m['meshes'].append({'groups': groups, 'bbox': bbox, 'pool': (ov, pool), 'faces': faces, 'bare': bare,
                            'span': {'groups': og, 'faces': of, 'attrs': oa, 'attrs_end': a,
                                     'gap': None if attrs_end is None else attrs_end - a}})
    return m


def triangles(m, bare=False):
    """Every face as triangles: [(xyz0, xyz1, xyz2, rgb0, rgb1, rgb2, face, corners)], corners being the face
    corner numbers used. Quads split 0-1-2 and 1-3-2, the PS1's order for a 4-point primitive. Bare meshes (no
    attributes, so no colour) are left out unless bare is true; their rgb entries are None."""
    out = []
    for mesh in m['meshes']:
        if mesh['bare'] and not bare:
            continue
        for f in mesh['faces']:
            p, c = f['xyz'], f['rgb'] or [None] * 4
            out.append((p[0], p[1], p[2], c[0], c[1], c[2], f, (0, 1, 2)))
            if len(p) == 4:
                out.append((p[1], p[3], p[2], c[1], c[3], c[2], f, (1, 3, 2)))
    return out


def write_obj(m, path):
    """Geometry as OBJ with per-vertex colour (v x y z r g b), y up (the game's y negated)."""
    lines = ['# tof.formats.stage', 'o stage']
    k = 0
    for tri in triangles(m):
        for p, c in zip(tri[:3], tri[3:6]):
            lines.append('v %d %d %d %.4f %.4f %.4f' % (p[0], -p[1], p[2], c[0] / 255, c[1] / 255, c[2] / 255))
        lines.append('f %d %d %d' % (k + 1, k + 2, k + 3))
        k += 3
    Path(path).write_text('\n'.join(lines) + '\n', encoding='utf-8')


# --- texture pack (first file of the stage entry) ------------------------------------------------------

VRAM_W, VRAM_H = 1024, 512
PACK_REC = struct.Struct('<IHHHHIHHHH')


def texture_pack(data):
    """Parse a stage texture pack (LZ-packed in 11 of 134 stages: then its first u32 is the output size).

      u32 0; u32 n; n x 24-byte records: u32 clut offset (+ 0..2, low bits not understood), u16 clut x, y, w, h;
      u32 pixel offset, u16 x, y, w, h. Rectangles are in VRAM halfwords. The data follows the records with no
      gaps, in record order: each record's palette (w * h halfwords), then its pixels; the pixel offsets equal
      that running position on every stage, which is how the layout was established.

    A face's texture id is a record index (ids span 0..n-1 on 120 of 126 textured stages). A record whose palette
    is 256 wide is 8-bit, 16 wide is 4-bit; its page is the pixel rectangle's 64 x 256 VRAM page, and the face's
    (u, v) are inside that page. Returns {'records': [dict], 'vram': bytearray (1024 x 512 halfwords)}.
    """
    if len(data) >= 4 and struct.unpack_from('<I', data, 0)[0] != 0:
        data, _ = lz_decode(data, 0)
    vram = bytearray(VRAM_W * VRAM_H * 2)
    if len(data) < 8:
        return {'records': [], 'vram': vram}
    n = struct.unpack_from('<I', data, 4)[0]
    if 8 + PACK_REC.size * n > len(data):
        raise ValueError('texture pack: %d records do not fit in %d bytes' % (n, len(data)))
    recs, pos = [], 8 + PACK_REC.size * n
    for i in range(n):
        _co, cx, cy, cw, ch, po, px, py, pw, ph = PACK_REC.unpack_from(data, 8 + PACK_REC.size * i)
        clut_at = pos
        pos += 2 * cw * ch
        if po != pos:
            raise ValueError('texture pack record %d: pixels at %#x, expected %#x' % (i, po, pos))
        pix_at = pos
        pos += 2 * pw * ph
        if pos > len(data):
            raise ValueError('texture pack record %d runs past the end' % i)
        for rect, at in (((cx, cy, cw, ch), clut_at), ((px, py, pw, ph), pix_at)):
            x, y, w, h = rect
            for row in range(h):
                if y + row < VRAM_H and x + w <= VRAM_W:
                    o = 2 * ((y + row) * VRAM_W + x)
                    vram[o:o + 2 * w] = data[at + 2 * w * row:at + 2 * w * (row + 1)]
        recs.append({'clut': (cx, cy, cw, ch), 'rect': (px, py, pw, ph), 'depth': 8 if cw > 16 else 4,
                     'page': (px & ~63, py & ~255)})
    return {'records': recs, 'vram': vram}


def texel(pack, tex, u, v):
    """15-bit colour (as r, g, b 0..255) at (u, v) of texture `tex`, or None for a transparent texel or an id
    outside the pack."""
    if tex >= len(pack['records']):
        return None
    r = pack['records'][tex]
    vram = pack['vram']
    px, py = r['page']
    y = py + (v & 255)
    if r['depth'] == 8:
        hw = struct.unpack_from('<H', vram, 2 * (y * VRAM_W + px + ((u & 255) >> 1)))[0]
        idx = (hw >> (8 * (u & 1))) & 0xff
    else:
        hw = struct.unpack_from('<H', vram, 2 * (y * VRAM_W + px + ((u & 255) >> 2)))[0]
        idx = (hw >> (4 * (u & 3))) & 0xf
    cx, cy = r['clut'][:2]
    c = struct.unpack_from('<H', vram, 2 * (cy * VRAM_W + cx + idx))[0]
    if c == 0:
        return None
    return ((c & 31) * 255 // 31, ((c >> 5) & 31) * 255 // 31, ((c >> 10) & 31) * 255 // 31)


def load(data):
    """Parse an LZ-packed or already decoded stage model."""
    try:
        return parse(data)
    except ValueError:
        return parse(decode(data))


def main(argv):
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    obj = None
    if '--obj' in argv:
        k = argv.index('--obj')
        obj = argv[k + 1]
        argv = argv[:k] + argv[k + 2:]
    for name in argv:
        m = load(Path(name).read_bytes())
        nf = sum(len(x['faces']) for x in m['meshes'])
        print('%s: %d parts, %d meshes, %d faces, %d triangles, tail %d bytes%s' % (
            name, m['nparts'], len(m['meshes']), nf, len(triangles(m)), m['tail_len'],
            ''.join('\n  note: ' + n for n in m['notes'])))
        if obj:
            write_obj(m, obj)
            print('  wrote', obj)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
