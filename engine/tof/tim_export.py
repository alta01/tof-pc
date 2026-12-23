"""Export structurally valid embedded TIM candidates, retaining source provenance.

PNG alpha marks the PS1 zero colour transparent. STP is preserved separately as
a greyscale mask: its blending effect depends on the drawing primitive.
"""
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

from .archive import build_manifest, read_entry
from .disc import Disc
from .scan import find_embedded


def parse(data, offset=0):
    def block(pos):
        if pos + 12 > len(data):
            raise ValueError('truncated block header')
        size, x, y, w, h = struct.unpack_from('<IHHHH', data, pos)
        if not w or not h or x + w > 1024 or y + h > 512:
            raise ValueError('invalid VRAM rectangle')
        if size != 12 + w * h * 2 or pos + size > len(data):
            raise ValueError('invalid or truncated block')
        return dict(x=x, y=y, width_words=w, height=h), data[pos + 12:pos + size], pos + size

    if offset < 0 or offset + 8 > len(data):
        raise ValueError('truncated TIM header')
    magic, flags = struct.unpack_from('<II', data, offset)
    if magic != 0x10 or flags not in (2, 8, 9):
        raise ValueError('unsupported TIM magic or mode')
    mode = flags & 7
    pos = offset + 8
    clut, colors = None, None
    if flags & 8:
        clut, raw, pos = block(pos)
        n = 16 if mode == 0 else 256
        if clut['width_words'] % n:
            raise ValueError('incomplete palette row')
        words = struct.unpack('<%dH' % (len(raw) // 2), raw)
        colors = [words[i:i+n] for i in range(0, len(words), n)]
    image, raw, end = block(pos)
    width = image['width_words'] * (4 if mode == 0 else 2 if mode == 1 else 1)
    return dict(mode=mode, clut=clut, palettes=colors, image=image,
                pixels=raw, width=width, end=end)


def decode(tim, palette=0):
    mode, raw = tim['mode'], tim['pixels']
    if mode == 2:
        if palette != 0:
            raise ValueError('direct-color image has no palettes')
        values = struct.unpack('<%dH' % (len(raw) // 2), raw)
    else:
        if not 0 <= palette < len(tim['palettes']):
            raise ValueError('invalid palette')
        indices = ([i for b in raw for i in (b & 15, b >> 4)] if mode == 0 else raw)
        values = [tim['palettes'][palette][i] for i in indices]
    rgba, stp = bytearray(), bytearray()
    for c in values:
        r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
        rgba.extend(((r << 3) | (r >> 2), (g << 3) | (g >> 2),
                     (b << 3) | (b >> 2), 0 if c == 0 else 255))
        stp.append(255 if c & 0x8000 else 0)
    return bytes(rgba), bytes(stp)


def png(width, height, pixels, color_type):
    channels = {0: 1, 6: 4}[color_type]
    if width <= 0 or height <= 0 or len(pixels) != width * height * channels:
        raise ValueError('invalid PNG dimensions')
    def chunk(kind, payload):
        return struct.pack('>I', len(payload)) + kind + payload + struct.pack('>I', zlib.crc32(kind + payload))
    stride = width * channels
    rows = b''.join(b'\0' + pixels[y*stride:(y+1)*stride] for y in range(height))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, color_type, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


def export(disc_path, out_path):
    out = Path(out_path).resolve()
    out_root = (Path(__file__).resolve().parents[1] / 'out').resolve()
    if not out.is_relative_to(out_root) or out == out_root:
        raise ValueError('output must be within the repository out directory')
    out.mkdir(parents=True, exist_ok=False)
    results, refusals = [], []
    with Disc(disc_path) as disc:
        for entry in build_manifest(disc)['files']:
            data = read_entry(disc, entry)
            for offset, kind in find_embedded(data):
                if kind != 'tim':
                    continue
                label = '%04d_%08x' % (entry['index'], offset)
                try:
                    tim = parse(data, offset)
                except ValueError as exc:
                    refusals.append(dict(entry=entry['index'], offset=offset, reason=str(exc)))
                    continue
                source = data[offset:tim['end']]
                (out / (label + '.tim')).write_bytes(source)
                count = len(tim['palettes']) if tim['palettes'] else 1
                files = []
                for p in range(count):
                    rgba, stp = decode(tim, p)
                    name, mask = label + '_p%03d.png' % p, label + '_p%03d_stp.png' % p
                    (out / name).write_bytes(png(tim['width'], tim['image']['height'], rgba, 6))
                    (out / mask).write_bytes(png(tim['width'], tim['image']['height'], stp, 0))
                    files.append(dict(palette=p, image=name, stp_mask=mask))
                results.append(dict(entry=entry['index'], section=entry['section'], lba=entry['lba'],
                    offset=offset, size=len(source), sha256=hashlib.sha256(source).hexdigest(),
                    source=label+'.tim', mode=tim['mode'], width=tim['width'],
                    image=tim['image'], clut=tim['clut'], exports=files))
    (out / 'manifest.json').write_text(json.dumps(dict(candidates=results, refusals=refusals), indent=2) + '\n', encoding='utf-8')
    return len(results), len(refusals)


def main():
    if len(sys.argv) != 3:
        print('usage: python -m tof.tim_export DISC NEW_OUTPUT_DIRECTORY', file=sys.stderr)
        return 2
    found, refused = export(sys.argv[1], sys.argv[2])
    print('%d TIM candidates exported; %d refused' % (found, refused))
    return 0


if __name__ == '__main__':
    sys.exit(main())
