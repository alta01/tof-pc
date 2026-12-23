"""Character bundle: the texture section.

  py -3.14 -m tof.formats.character_tex FILE...        list the textures of each bundle
  (tools.model.export writes the atlas as a PNG)

Bundle header word [5] points to the section. Offsets are relative to the section unless noted.

  section header  u32 0; u16 ntex, u16 nrec; u8 0, 0, 0, npal; u32 off_tex, off_pixels, off_pal,
                  off_face, off_frames
  texture (8)     u8 kind, 0, u8 x, u8 y, u8 depth, 0, u8 clut, 0. A face's texture id indexes this
                  table. Kind 0 is a texture in the bundle's own page: its origin is (4 * x, y) in
                  pixels, a face's (u, v) are added to it, and `clut` is the index of its first colour
                  in the palette row. Depth 0 = 4 bits per pixel (the only one used). Kind 3 is the
                  face image. Kinds 1, 2 and 4 name VRAM areas that are not filled from the bundle.
  palette (8)     u8 colours - 1, 0, u16 ?, u32 offset of colours x u16 (15-bit BGR; 0 = transparent).
                  One row per bundle.
  pixels          off_pixels has bit 0 set; the block at (off_pixels & ~3) is LZ-compressed. Decoded it
                  holds nrec records and then their pixel data.
  record (16)     u8 kind (0 on the disc), u8 slot, u16 0, u16 x, y, w, h, u32 offset of the pixels in
                  the decoded block. x and w are in 16-bit VRAM words (4 pixels each), y and h in rows;
                  the position is inside the bundle's page.
  face (off_face) present in about half the bundles: 6 bytes ?, u8 w (words), u8 h, u32 offset of raw
                  4-bit pixels. The game keeps this image in its own VRAM area for texture kind 3.
  frames          6 x 16 bytes with an offset to raw pixels at +8 (off_frames). These look like the
                  eye and mouth images drawn into the face; the code that uses them is not traced.

LZ (decoder 0x800483a0): u32 output size, then groups of a flag byte and eight items, low bit first.
Flag 0: one literal byte. Flag 1: two bytes b0, b1; copy (b1 >> 4) + 3 bytes from
(b0 | (b1 & 15) << 8) bytes back in the output. The declared size can exceed what the stream holds by a
few bytes; every record's pixels are complete before the input ends.

How the game places it (loader 0x8002b1a8, table builder 0x8002b534): each loaded character gets a slot
with a 256-pixel-wide VRAM page; a record is uploaded at the page origin + (x & 63, y & 255) and the
palette row at (0 or 256, 255 - slot / 2). So the page and the palette row here are VRAM contents, and
a face's texture coordinates need no further translation.
"""
import struct
import sys
from pathlib import Path

from tof.formats import character

PAGE_W = 256


def lz_decode(d, o):
    """Decode the LZ block at offset o. Returns (bytes, end offset). Stops early at the end of d."""
    size = struct.unpack_from('<I', d, o)[0]
    o += 4
    out = bytearray()
    while len(out) < size and o < len(d):
        flags = d[o]
        o += 1
        for _ in range(8):
            if len(out) >= size or o >= len(d):
                break
            if flags & 1:
                if o + 1 >= len(d):
                    return bytes(out), len(d)
                off = d[o] | (d[o + 1] & 0xf) << 8
                n = (d[o + 1] >> 4) + 3
                o += 2
                if not 0 < off <= len(out):
                    raise ValueError('LZ copy from outside the output at %#x' % (o - 2))
                for _ in range(n):
                    out.append(out[-off])
            else:
                out.append(d[o])
                o += 1
            flags >>= 1
    return bytes(out), o


def _nibbles(data, w, h):
    """Rows of 4-bit pixel values from w words x h rows of raw data (low nibble first)."""
    rows = []
    for r in range(h):
        row = []
        for b in data[r * w * 2:(r + 1) * w * 2]:
            row += (b & 15, b >> 4)
        rows.append(row)
    return rows


def parse(d):
    """Parse the texture section of bundle bytes `d`.

    Returns a dict: entries [dict kind, x, y (pixels), depth, clut], palette [u16], records
    [dict x, y, w, h (pixels), rows (4-bit values)], height (rows of the page in use), face (dict w, h,
    rows) or None, off_frames (file offset or 0) and notes (structural problems).
    """
    hdr = struct.unpack_from('<10I', d, 0)
    if hdr[8] != character.MAGIC:
        raise ValueError('no magic')
    ts = hdr[5]
    _z, ntex, nrec, _b8, _b9, _ba, npal, o_tex, o_pix, o_pal, o_face, o_frames = struct.unpack_from('<IHH4B5I', d, ts)
    t = {'entries': [], 'palette': [], 'records': [], 'face': None, 'notes': [], 'height': 0,
         'off_frames': ts + o_frames if o_frames else 0}
    for i in range(ntex):
        kind, _b1, x, y, depth, _b5, clut, _b7 = d[ts + o_tex + 8 * i:ts + o_tex + 8 * i + 8]
        t['entries'].append({'kind': kind, 'x': 4 * (x & 0x3f), 'y': y, 'depth': depth, 'clut': clut})
        if kind == 0 and depth:
            t['notes'].append('texture %d: depth %d' % (i, depth))
    if npal != 1:
        t['notes'].append('%d palette rows' % npal)
    if npal:
        n, _b1, _n2, po = struct.unpack_from('<BBHI', d, ts + o_pal)
        t['palette'] = list(struct.unpack_from('<%dH' % (n + 1), d, ts + po))
    if not o_pix & 1:
        t['notes'].append('pixel block is not compressed')
        return t
    raw, _end = lz_decode(d, ts + (o_pix & ~3))
    for i in range(nrec):
        kind, slot, _pad, x, y, w, h, po = struct.unpack_from('<BBH4HI', raw, 16 * i)
        if kind or slot or x + w > 64 or y + h > 256:
            t['notes'].append('record %d: kind %d slot %d at (%d, %d) size %d x %d' % (i, kind, slot, x, y, w, h))
            continue
        if po + 2 * w * h > len(raw):
            t['notes'].append('record %d: pixels run past the decoded block' % i)
            continue
        t['records'].append({'x': 4 * x, 'y': y, 'w': 4 * w, 'h': h, 'rows': _nibbles(raw[po:po + 2 * w * h], w, h)})
        t['height'] = max(t['height'], y + h)
    if o_face:
        w, h, po = struct.unpack_from('<6xBBI', d, ts + o_face)
        t['face'] = {'w': 4 * w, 'h': h, 'rows': _nibbles(d[ts + po:ts + po + 2 * w * h], w, h)}
    for i, e in enumerate(t['entries']):
        if e['kind'] == 0 and record_of(t, e) is None:
            t['notes'].append('texture %d: no pixel record at its origin' % i)
        if e['kind'] in (0, 3) and e['clut'] + 16 > len(t['palette']):
            t['notes'].append('texture %d: clut %d is outside the palette' % (i, e['clut']))
    return t


def record_of(t, e):
    """Index of the pixel record that holds a kind-0 texture's origin, or None."""
    for k, r in enumerate(t['records']):
        if r['x'] <= e['x'] < r['x'] + r['w'] and r['y'] <= e['y'] < r['y'] + r['h']:
            return k
    return None


def rgba(word):
    """A 15-bit colour as (r, g, b, a). Word 0 is transparent."""
    return ((word & 31) * 255 // 31, (word >> 5 & 31) * 255 // 31, (word >> 10 & 31) * 255 // 31, 255 if word else 0)


def atlas(t):
    """Lay the textures out as one true-colour image.

    Returns (width, height, pixels, origins): pixels is a list of rows of (r, g, b, a); origins maps a
    texture id to the pixel that its (u, v) = (0, 0) falls on, for the ids whose pixels are in the bundle.

    The image is the bundle's page with each record coloured by the clut of the texture that starts in
    it. A record used with several cluts gets one more copy of the page per extra clut, to the right.
    The face image, if any, is placed below the first page.
    """
    cluts = [[] for _ in t['records']]      # distinct cluts per record, in texture order
    column = {}
    for i, e in enumerate(t['entries']):
        k = record_of(t, e) if e['kind'] == 0 else None
        if k is not None:
            if e['clut'] not in cluts[k]:
                cluts[k].append(e['clut'])
            column[i] = cluts[k].index(e['clut'])
    ncol = max([len(c) for c in cluts] + [1])
    face_ids = [i for i, e in enumerate(t['entries']) if e['kind'] == 3] if t['face'] else []
    width = PAGE_W * ncol
    height = t['height'] + (t['face']['h'] * len(face_ids) if t['face'] else 0)
    img = [[(0, 0, 0, 0)] * width for _ in range(height)]
    pal = [rgba(w) for w in t['palette']]
    for k, r in enumerate(t['records']):
        own = cluts[k] or [0]
        for col in range(ncol):
            clut = own[min(col, len(own) - 1)]
            if clut + 16 > len(pal):
                continue
            for y, row in enumerate(r['rows']):
                dst = img[r['y'] + y]
                for x, v in enumerate(row):
                    dst[PAGE_W * col + r['x'] + x] = pal[clut + v]
    origins = {i: (PAGE_W * column[i] + t['entries'][i]['x'], t['entries'][i]['y']) for i in column}
    for n, i in enumerate(face_ids):
        clut = t['entries'][i]['clut']
        y0 = t['height'] + n * t['face']['h']
        if clut + 16 <= len(pal):
            for y, row in enumerate(t['face']['rows']):
                for x, v in enumerate(row):
                    img[y0 + y][x] = pal[clut + v]
            origins[i] = (0, y0)
    return width, height, img, origins


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    for name in argv:
        t = parse(Path(name).read_bytes())
        print(name, 'textures', len(t['entries']), 'records', len(t['records']), 'palette colours', len(t['palette']),
              'page rows', t['height'], 'face', (t['face']['w'], t['face']['h']) if t['face'] else None)
        for i, e in enumerate(t['entries']):
            print(' texture %2d kind %d origin (%3d, %3d) clut %3d record %s' % (
                i, e['kind'], e['x'], e['y'], e['clut'], record_of(t, e) if e['kind'] == 0 else '-'))
        print(' notes', t['notes'] or 'none')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
