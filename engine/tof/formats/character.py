"""Character bundle: skeleton, rest pose and skinned mesh.

The animation section is in tof.formats.character_anim and the texture section in
tof.formats.character_tex. tools.model.export writes a textured, posed OBJ.

  py -3.14 -m tof.formats.character FILE...            print the layout of each bundle
  py -3.14 -m tof.formats.character FILE --obj OUT     also write the rest-pose mesh as an OBJ

A character bundle is a disc file with u32 0x12345678 at offset 0x20 (959 files, 123 distinct). Rue's is
assets/disc/files/4586.bin. docs/learn/19-character-models.md explains how each field was established and
what is still open. All values are little-endian.

  bundle header  10 x u32: [1] low 16 bits = pose entry count, [2] pose table, [3] mesh section,
                 [4] animations, [5] textures, [6] and [7] not decoded, [8] magic, [9] SFXPACK
  pose table     n x (u8 bone, u8 channel, s16 value). Channels 0..2 rotation x, y, z (4096 = one turn),
                 3..5 translation x, y, z, 6..8 scale x, y, z (4096 = 1). Unlisted channels keep their
                 defaults: no rotation, no translation, scale 1.
  mesh section   u32 0; u8 nparts, nskin, nbones, 0; u32 off_parts, off_skin, off_parents
                 (offsets are relative to the section)
  parents        u8 per bone; a root names itself
  part (28)      u16 bone, nfaces, nverts, ngroups; u32 off_groups, off_faces, off_verts, off_attrs, 0
  group (4)      u16 count, u8 0, u8 type. Type bit 3 = quad; low 3 bits: 0 flat, 1 gouraud,
                 3 flat textured, 4 and 5 gouraud textured. Bit 0x80 = byte-sized face indices.
                 Bit 0x40 is not understood.
  face (4 or 8)  four indices into the part's vertex pool (a triangle repeats its last index): u8 in a
                 group with type bit 0x80, u16 without it. Only pools of more than 256 use u16
  attributes     per face in group order, unaligned: flat = RGB; gouraud = n x RGB;
                 flat textured = RGB, u8 texture id, n x (u, v);
                 gouraud textured = n x RGB, u8 texture id, n x (u, v)
  vertices       a part with skin entries: u32 n, then n x (s16 x, y, z, u16 pool index), in the part's
                 bone space. A part without skin entries: nverts x (s16 x, y, z, 0).
  skin (8)       u8 bone, u8 part bone, u16 part index, u32 offset. The block holds pool vertices of that
                 part in `bone` space, as lists ended by u32 0xffffffff. Each list is a u32 head (low 24
                 bits count, high byte kind) and count x 8 bytes. The first list is rigid:
                 (s16 x, y, z, u16 pool index). Later lists are shares of blended vertices:
                 (s16 x, y, z, u8 weight, u8 index), pool index = kind << 8 | index. A blended vertex has
                 1 to 4 shares in different bones' blocks; its weights sum to 253..255.

Rest pose, as the game builds it (pose loader 0x8002d994, bone update 0x80014a24):
  local rotation  R = Rz * Ry * Rx, then column j scaled by scale[j]
  world           R_world = R_parent * R,  t_world = R_parent * t + t_parent
"""
import math
import struct
import sys
from collections import Counter
from pathlib import Path

MAGIC = 0x12345678
IDENTITY = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


def is_bundle(head):
    """True if the first 0x28 bytes of a file carry the bundle magic."""
    return len(head) >= 0x28 and struct.unpack_from('<I', head, 0x20)[0] == MAGIC


def face_format(t):
    """struct format of one face's four pool indices for group type t."""
    return '<4B' if t & 0x80 else '<4H'


def attr_size(t):
    """Bytes of one face's attributes for group type t."""
    n = 4 if t & 8 else 3
    mode = t & 7
    if mode == 0:
        return 3
    if mode == 1:
        return 3 * n
    if mode == 3:
        return 3 + 1 + 2 * n
    if mode in (4, 5):
        return 3 * n + 1 + 2 * n
    raise ValueError('unknown face mode %#x' % t)


def parse(d):
    """Parse a bundle's pose table and mesh section.

    Returns a dict: hdr, ms (mesh section offset), nbones, parents, pose [(bone, channel, value)],
    parts, skins, notes (structural problems; empty for every bundle on the disc), and the tallies
    wsum (weight sum per blended vertex) and wn (shares per blended vertex).
    A part is a dict: bone, nverts, groups [(count, 0, type)], faces, verts, span.
    A face is a dict: type, idx (3 or 4 pool indices), raw_idx, rgb (one per corner), and for textured
    faces tex and uv.
    verts maps pool index to (bone, (x, y, z)) for a rigid vertex or
    ('w', [(bone, (x, y, z), weight), ...]) for a blended one.
    """
    hdr = struct.unpack_from('<10I', d, 0)
    if hdr[8] != MAGIC:
        raise ValueError('no magic')
    ms = hdr[3]
    _zero, nparts, nskin, nbones, _pad, o_parts, o_skin, o_par = struct.unpack_from('<I4B3I', d, ms)
    m = {'hdr': hdr, 'ms': ms, 'nbones': nbones, 'parts': [], 'skins': [], 'notes': [],
         'wsum': Counter(), 'wn': Counter()}
    m['parents'] = list(d[ms + o_par:ms + o_par + nbones])
    m['pose'] = [struct.unpack_from('<BBh', d, hdr[2] + 4 * i) for i in range(hdr[1] & 0xffff)]
    starts = []
    for i in range(nparts):
        bone, nf, nv, ng, og, of, ov, oa, _z = struct.unpack_from('<4H5I', d, ms + o_parts + 28 * i)
        p = {'bone': bone, 'nverts': nv, 'faces': [], 'verts': {}, 'weighted': {}}
        groups = [struct.unpack_from('<HBB', d, ms + og + 4 * k) for k in range(ng)]
        if sum(g[0] for g in groups) != nf:
            m['notes'].append('part %d: group counts %d != nfaces %d' % (i, sum(g[0] for g in groups), nf))
        a = ms + oa
        fo = ms + of
        for cnt, _gz, t in groups:
            n = 4 if t & 8 else 3
            mode = t & 7
            nc = n if mode in (1, 4, 5) else 1
            index = face_format(t)
            for _ in range(cnt):
                idx = struct.unpack_from(index, d, fo)
                fo += struct.calcsize(index)
                f = {'type': t, 'idx': idx[:n], 'raw_idx': idx}
                rgb = [tuple(d[a + 3 * k:a + 3 * k + 3]) for k in range(nc)]
                f['rgb'] = rgb if nc == n else rgb * n
                if mode in (3, 4, 5):
                    b = a + 3 * nc
                    f['tex'] = d[b]
                    f['uv'] = [tuple(d[b + 1 + 2 * k:b + 3 + 2 * k]) for k in range(n)]
                a += attr_size(t)
                p['faces'].append(f)
        starts.append(ms + ov)
        p['span'] = {'groups': ms + og, 'faces': ms + of, 'faces_end': fo, 'attrs': ms + oa, 'attrs_end': a, 'verts': ms + ov}
        p['groups'] = groups
        m['parts'].append(p)
    recs = [struct.unpack_from('<BBHI', d, ms + o_skin + 8 * i) for i in range(nskin)]
    skinned = {part for _bone, _pbone, part, _off in recs}
    for i, p in enumerate(m['parts']):
        o = starts[i]
        if i in skinned:      # indexed block with a count
            n = struct.unpack_from('<I', d, o)[0]
            for k in range(n):
                x, y, z, ix = struct.unpack_from('<3hH', d, o + 4 + 8 * k)
                p['verts'][ix] = (p['bone'], (x, y, z))
            end = o + 4 + 8 * n
        else:                 # plain array, pad word 0
            for k in range(p['nverts']):
                x, y, z, pad = struct.unpack_from('<3hH', d, o + 8 * k)
                if pad:
                    m['notes'].append('part %d: plain vertex %d pad %#x' % (i, k, pad))
                p['verts'][k] = (p['bone'], (x, y, z))
            end = o + 8 * p['nverts']
        p['span']['verts_end'] = end
    for i, (bone, pbone, part, off) in enumerate(recs):
        p = m['parts'][part]
        if p['bone'] != pbone:
            m['notes'].append('skin %d: part bone %d != %d' % (i, p['bone'], pbone))
        o = ms + off
        counts = []
        while True:
            head = struct.unpack_from('<I', d, o)[0]
            if head == 0xffffffff:
                break
            o += 4
            n, kind = head & 0xffffff, head >> 24
            counts.append(n if not kind else (kind, n))
            if kind > 3 or len(counts) > 9:
                m['notes'].append('skin %d: list head %#x at %#x' % (i, head, o - 4))
                break
            for _ in range(n):
                if len(counts) == 1:
                    x, y, z, ix = struct.unpack_from('<3hH', d, o)
                    if ix in p['verts']:
                        m['notes'].append('skin %d: vertex %d of part %d defined twice' % (i, ix, part))
                    p['verts'][ix] = (bone, (x, y, z))
                else:
                    x, y, z, w, ix = struct.unpack_from('<3hBB', d, o)
                    p['weighted'].setdefault((kind << 8) | ix, []).append((bone, (x, y, z), w))
                o += 8
        m['skins'].append({'bone': bone, 'pbone': pbone, 'part': part, 'off': ms + off, 'n': counts,
                           'end': o + 4})
    for i, p in enumerate(m['parts']):
        for ix, ws in p.pop('weighted').items():
            if ix in p['verts']:
                m['notes'].append('part %d: vertex %d both rigid and weighted' % (i, ix))
            m['wsum'][sum(w for _, _, w in ws)] += 1
            m['wn'][len(ws)] += 1
            p['verts'][ix] = ('w', ws)
        if sorted(p['verts']) != list(range(p['nverts'])):
            m['notes'].append('part %d: vertex pool has %d of %d' % (i, len(p['verts']), p['nverts']))
        top = max(max(f['raw_idx']) for f in p['faces'])
        if top >= p['nverts']:
            m['notes'].append('part %d: face index %d >= nverts %d' % (i, top, p['nverts']))
    return m


# --- rest pose ---------------------------------------------------------------------------------------

def mat_mul(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)) for i in range(3))


def mat_vec(a, v):
    return tuple(sum(a[i][k] * v[k] for k in range(3)) for i in range(3))


def rotation(axis, units):
    """Rotation about one axis; 4096 units = one turn. Same sign convention as the game's builder."""
    a = units * 2 * math.pi / 4096
    c, s = math.cos(a), math.sin(a)
    if axis == 0:
        return ((1.0, 0.0, 0.0), (0.0, c, -s), (0.0, s, c))
    if axis == 1:
        return ((c, 0.0, s), (0.0, 1.0, 0.0), (-s, 0.0, c))
    return ((c, -s, 0.0), (s, c, 0.0), (0.0, 0.0, 1.0))


def channels(m):
    """bone -> {channel: value} from the pose table."""
    out = {}
    for b, c, v in m['pose']:
        out.setdefault(b, {})[c] = v
    return out


def local_transform(ch, order=(2, 1, 0)):
    """(R, t) of one bone from its channel dict. `order` is the matrix product order; the game uses z, y, x."""
    r = IDENTITY
    for ax in order:
        if ch.get(ax):
            r = mat_mul(r, rotation(ax, ch[ax]))
    scale = [ch.get(6 + k, 4096) / 4096 for k in range(3)]
    if scale != [1.0, 1.0, 1.0]:
        r = tuple(tuple(r[i][j] * scale[j] for j in range(3)) for i in range(3))
    return r, tuple(float(ch.get(3 + k, 0)) for k in range(3))


def pose_from(m, ch, order=(2, 1, 0)):
    """bone -> (R, t) in model space from a {bone: {channel: value}} dict."""
    out = {}

    def get(b):
        if b not in out:
            r, t = local_transform(ch.get(b, {}), order)
            par = m['parents'][b]
            if par != b:
                pr, pt = get(par)
                q = mat_vec(pr, t)
                r, t = mat_mul(pr, r), tuple(pt[k] + q[k] for k in range(3))
            out[b] = (r, t)
        return out[b]

    for b in range(m['nbones']):
        get(b)
    return out


def rest_pose(m, order=(2, 1, 0)):
    """bone -> (R, t): the bone's rest transform in model space."""
    return pose_from(m, channels(m), order)


def to_model(pose, bone, xyz):
    r, t = pose[bone]
    q = mat_vec(r, xyz)
    return tuple(q[k] + t[k] for k in range(3))


def rest_vertices(m, pose=None):
    """One dict per part: pool index -> model-space position in the rest pose.

    A blended vertex is the weighted mean of its shares. The game's own blend routine has not been traced.
    """
    pose = pose or rest_pose(m)
    out = []
    for p in m['parts']:
        vs = {}
        for ix, v in p['verts'].items():
            if v[0] == 'w':
                total = sum(w for _, _, w in v[1])
                acc = [0.0, 0.0, 0.0]
                for b, xyz, w in v[1]:
                    q = to_model(pose, b, xyz)
                    for k in range(3):
                        acc[k] += q[k] * w / total
                vs[ix] = tuple(acc)
            else:
                vs[ix] = to_model(pose, v[0], v[1])
        out.append(vs)
    return out


def write_obj(m, path, name='character', verts=None):
    """Write the mesh in the rest pose, or with the per-part positions in `verts` (as rest_vertices returns).

    PlayStation Y points down, so Y and Z are negated (handedness is kept).

    Vertices carry a colour (the mean of the face-corner colours that use them) in the `v x y z r g b`
    form Blender reads. Texture coordinates are not written here; tools.model.export writes them.
    """
    verts = verts or rest_vertices(m)
    lines = ['# tof.formats.character', 'o %s' % name]
    base = 1
    for pi, p in enumerate(m['parts']):
        acc = {}
        for f in p['faces']:
            for ix, rgb in zip(f['idx'], f['rgb']):
                a = acc.setdefault(ix, [0, 0, 0, 0])
                for k in range(3):
                    a[k] += rgb[k]
                a[3] += 1
        for ix in range(p['nverts']):
            x, y, z = verts[pi][ix]
            a = acc.get(ix, [128, 128, 128, 1])
            lines.append('v %.3f %.3f %.3f %.4f %.4f %.4f' % (
                x, -y, -z, a[0] / a[3] / 255, a[1] / a[3] / 255, a[2] / a[3] / 255))
        lines.append('g part%02d_bone%02d' % (pi, p['bone']))
        for f in p['faces']:
            i = [base + ix for ix in f['idx']]
            # a quad is stored as a strip: corners 0, 1, 2, 3 -> polygon 0, 1, 3, 2
            order = (i[0], i[1], i[3], i[2]) if len(i) == 4 else i
            lines.append('f ' + ' '.join(str(k) for k in order))
        base += p['nverts']
    Path(path).write_text('\n'.join(lines) + '\n')


def main(argv):
    obj = None
    if '--obj' in argv:
        k = argv.index('--obj')
        obj = argv[k + 1]
        argv = argv[:k] + argv[k + 2:]
    if not argv or (obj and len(argv) != 1):
        print(__doc__)
        return 2
    for name in argv:
        d = Path(name).read_bytes()
        m = parse(d)
        print(name, 'size', len(d), 'hdr', ['%#x' % h for h in m['hdr']])
        print(' bones', m['nbones'], 'parents', m['parents'])
        ch = channels(m)
        for b in sorted(ch):
            print(' pose bone %2d: %s' % (b, ' '.join('%d=%d' % cv for cv in sorted(ch[b].items()))))
        for i, p in enumerate(m['parts']):
            s = p['span']
            print(' part %d bone %2d verts %3d faces %3d groups %s' % (
                i, p['bone'], p['nverts'], len(p['faces']), [(c, '%02x' % t) for c, _z, t in p['groups']]))
            print('   groups %#x faces %#x attrs %#x..%#x verts %#x..%#x' % (
                s['groups'], s['faces'], s['attrs'], s['attrs_end'], s['verts'], s['verts_end']))
        for s in m['skins']:
            print(' skin bone %2d -> part %d: list sizes %s at %#x..%#x' % (
                s['bone'], s['part'], s['n'], s['off'], s['end']))
        print(' notes', m['notes'] or 'none')
        if obj:
            write_obj(m, obj, Path(name).stem)
            print(' wrote', obj)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
