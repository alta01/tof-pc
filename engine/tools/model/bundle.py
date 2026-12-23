"""Write character bundles: the inverse of tof.formats.character (mesh) and tof.formats.character_tex (textures).

`rebuild(d, mesh, tex)` returns bundle bytes `d` with its mesh section and texture section replaced. The skeleton, pose
table, animations and sounds are copied as they are; the header offsets move with the mesh section's size.

`mesh_section(d, m)` serialises a parsed model (character.parse). Vertices keep the disc's own skin blocks: an edit adds
rigid vertices with `add_vertex` and may drop or replace faces. `tex_section(d, tex)` adds textures, palette rows and
pixel records. Unedited, mesh_section returns the disc's bytes (tests/test_festive.py).
"""
import struct

from tof.formats import character, character_tex

MAX_POOL = 256     # a face names its corners with u8 pool indices
MAX_PALETTE = 256  # one palette row per bundle, 256 colours wide
LZ_WINDOW, LZ_MIN, LZ_MAX = 4095, 3, 18


def _pad4(b):
    return bytes(b) + bytes(-len(b) % 4)


def add_vertex(part, bone, xyz):
    """Add a rigid vertex to a part, in `bone` space. Returns its pool index."""
    ix = part['nverts']
    if ix >= MAX_POOL:
        raise ValueError('part has no free pool index (%d vertices)' % ix)
    p = tuple(round(v) for v in xyz)
    if any(not -32768 <= v <= 32767 for v in p):
        raise ValueError('vertex %r does not fit s16' % (xyz,))
    part['verts'][ix] = (bone, p)
    part['nverts'] += 1
    part.setdefault('added', []).append((bone, p, ix))
    return ix


def _attrs(f):
    mode, n = f['type'] & 7, len(f['idx'])
    out = b''.join(bytes(c) for c in f['rgb'][:n if mode in (1, 4, 5) else 1])
    if mode in (3, 4, 5):
        out += bytes([f['tex']]) + b''.join(bytes(c) for c in f['uv'])
    if len(out) != character.attr_size(f['type']):
        raise ValueError('face of type %#x has %d attribute bytes' % (f['type'], len(out)))
    return out


def _rigid(block, added):
    """A rigid vertex list (u32 count, 8-byte entries) with the added vertices at its end."""
    n = struct.unpack_from('<I', block, 0)[0]
    new = b''.join(struct.pack('<3hH', *xyz, ix) for _b, xyz, ix in added)
    return struct.pack('<I', n + len(added)) + block[4:4 + 8 * n] + new + block[4 + 8 * n:]


def mesh_section(d, m):
    """The mesh section of parsed model `m`, whose vertex blocks are read from the bundle bytes `d` it came from."""
    ms = m['ms']
    o_parts, o_skin, o_par = struct.unpack_from('<3I', d, ms + 8)
    out = bytearray(d[ms:m['parts'][0]['span']['groups']])
    for pi, p in enumerate(m['parts']):
        groups = []
        for f in p['faces']:
            if groups and groups[-1][1] == f['type']:
                groups[-1][0] += 1
            else:
                groups.append([1, f['type']])
        off_groups = len(out)
        out += b''.join(struct.pack('<HBB', n, 0, t) for n, t in groups)
        off_faces = len(out)
        for f in p['faces']:
            idx = tuple(f['idx'])
            out += struct.pack(character.face_format(f['type']), *(idx if len(idx) == 4 else idx + idx[-1:]))
        off_attrs = len(out)
        out += _pad4(b''.join(_attrs(f) for f in p['faces']))
        todo = {}
        for v in p.get('added', ()):
            todo.setdefault(v[0], []).append(v)
        skins = [(k, s) for k, s in enumerate(m['skins']) if s['part'] == pi]
        for k, s in skins:
            block = d[s['off']:s['end']]
            if s['bone'] in todo:
                block = _rigid(block, todo.pop(s['bone']))
            struct.pack_into('<I', out, o_skin + 8 * k + 4, len(out))
            out += block
        off_verts = len(out)
        block = d[p['span']['verts']:p['span']['verts_end']]
        own = todo.pop(p['bone'], [])
        if todo:
            raise ValueError('part %d has no skin block for bones %s' % (pi, sorted(todo)))
        if skins:
            block = _rigid(block, own)
        else:
            block += b''.join(struct.pack('<3hH', *xyz, 0) for _b, xyz, _ix in own)
        out += block
        struct.pack_into('<4H4I', out, o_parts + 28 * pi, p['bone'], len(p['faces']), p['nverts'], len(groups), off_groups,
                         off_faces, off_verts, off_attrs)
    return bytes(out)


def lz_encode(raw):
    """Compress for the game's decoder (800483a0). It tests for the end only between groups of 8 tokens, and by
    equality, so the last group must be full: zero bytes after the data fill it, and the stored size counts them."""
    tokens, seen, at = [], {}, 0
    while at < len(raw):
        best, src = 0, 0
        for j in reversed(seen.get(raw[at:at + LZ_MIN], ())):
            if at - j > LZ_WINDOW:
                break
            n = LZ_MIN
            while n < LZ_MAX and at + n < len(raw) and raw[j + n] == raw[at + n]:
                n += 1
            if n > best:
                best, src = n, j
                if n == LZ_MAX:
                    break
        if best:
            back = at - src
            tokens.append(bytes([back & 0xff, (best - LZ_MIN) << 4 | back >> 8]))
        else:
            tokens.append(raw[at:at + 1])
        step = best or 1
        for k in range(at, min(at + step, len(raw) - LZ_MIN + 1)):
            seen.setdefault(raw[k:k + LZ_MIN], []).append(k)
        at += step
    fill = -len(tokens) % 8
    tokens += [b'\0'] * fill
    out = bytearray(struct.pack('<I', len(raw) + fill))
    for g in range(0, len(tokens), 8):
        group = tokens[g:g + 8]
        out.append(sum(1 << bit for bit, t in enumerate(group) if len(t) == 2))
        out += b''.join(group)
    return bytes(out)


def _pixels(rows):
    return b''.join(bytes(r[i] | r[i + 1] << 4 for i in range(0, len(r), 2)) for r in rows)


def tex_section(d, tex):
    """The texture section of bundle bytes `d` with `tex` (character_tex.parse of it, then edited) in place of its
    textures, palette and pixels. The face images and eye frames stay where they are: the new tables and the pixel
    block go after them (the pixel block is the last thing in a bundle)."""
    ts = struct.unpack_from('<10I', d, 0)[5]
    ntex, _nrec = struct.unpack_from('<2H', d, ts + 4)
    o_tex, o_pix, o_pal = struct.unpack_from('<3I', d, ts + 12)
    if not o_pix & 1 or len(tex['palette']) > MAX_PALETTE:
        raise ValueError('texture section: uncompressed pixels, or %d colours' % len(tex['palette']))
    out = bytearray(d[ts:ts + (o_pix & ~3)])
    entries = bytearray(d[ts + o_tex:ts + o_tex + 8 * ntex])
    for i, e in enumerate(tex['entries']):
        if i >= ntex:
            entries += bytes([0, 0, e['x'] // 4, e['y'], 0, 0, 0, 0])
        entries[8 * i + 6] = e['clut']
    new_tex = len(out)
    out += entries
    new_pal = len(out)
    pal = bytearray(d[ts + o_pal:ts + o_pal + 8])
    pal[0] = len(tex['palette']) - 1
    struct.pack_into('<I', pal, 4, new_pal + 8)
    out += pal + struct.pack('<%dH' % len(tex['palette']), *tex['palette'])
    out = bytearray(_pad4(out))
    recs, data = b'', b''
    for r in tex['records']:
        recs += struct.pack('<BBH4HI', 0, 0, 0, r['x'] // 4, r['y'], r['w'] // 4, r['h'], 16 * len(tex['records']) + len(data))
        data += _pixels(r['rows'])
    new_pix = len(out)
    out += _pad4(lz_encode(recs + data))
    struct.pack_into('<2H', out, 4, len(tex['entries']), len(tex['records']))
    struct.pack_into('<3I', out, 12, new_tex, new_pix | 1, new_pal)
    return bytes(out)


def rebuild(d, mesh, tex):
    """Bundle bytes `d` with mesh section `mesh` and texture section `tex` in place of its own."""
    hdr = list(struct.unpack_from('<10I', d, 0))
    ms, ts = hdr[3], hdr[5]
    end = min(o for o in (hdr[4], hdr[5], hdr[6], hdr[7], hdr[9]) if o > ms)
    if max(hdr[4], hdr[6], hdr[7], hdr[9]) > ts:
        raise ValueError('the texture section is not the last one')
    mesh = _pad4(mesh)
    move = len(mesh) - (end - ms)
    for k in (4, 5, 6, 7, 9):
        if hdr[k] > ms:
            hdr[k] += move
    out = bytearray(d[:ms]) + mesh + d[end:ts] + tex
    struct.pack_into('<10I', out, 0, *hdr)
    return bytes(out)


def check(d):
    """Parse bundle bytes and raise if anything in them is inconsistent."""
    notes = character.parse(d)['notes'] + character_tex.parse(d)['notes']
    if notes:
        raise ValueError('; '.join(notes))
