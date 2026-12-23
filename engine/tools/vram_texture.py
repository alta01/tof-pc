"""Export an explicitly selected PS1 texture page from a raw VRAM snapshot.

Example: python -m tools.vram_texture out/run/vram_2500.bin out/assets/page.png
  --page-x 576 --page-y 0 --depth 8 --clut-x 0 --clut-y 500

Coordinates are VRAM halfwords, not texels. A snapshot is a moment in time;
the caller must establish the page and palette from the relevant draw commands.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib

W, H = 1024, 512


def _chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)


def png(width, height, rgba):
    if len(rgba) != width * height * 4:
        raise ValueError('incorrect pixel buffer length')
    scanlines = b''.join(b'\0' + rgba[y * width * 4:(y + 1) * width * 4] for y in range(height))
    return (b'\x89PNG\r\n\x1a\n' + _chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0))
            + _chunk(b'IDAT', zlib.compress(scanlines)) + _chunk(b'IEND', b''))


def decode(data, page_x, page_y, depth, clut_x=None, clut_y=None):
    if len(data) != W * H * 2:
        raise ValueError('raw VRAM must be exactly 1024 x 512 little-endian words')
    if depth not in (4, 8, 16):
        raise ValueError('depth must be 4, 8 or 16')
    if page_x not in range(0, 1024, 64) or page_y not in (0, 256):
        raise ValueError('invalid texture page origin')
    if depth != 16:
        if clut_x is None or clut_y is None or clut_x not in range(0, 1024, 16) or clut_y not in range(512):
            raise ValueError('indexed textures require valid CLUT coordinates')
        if clut_x + (1 << depth) > W:
            raise ValueError('CLUT extends past VRAM edge')
    elif clut_x is not None or clut_y is not None:
        raise ValueError('direct-color texture does not use a CLUT')
    # The GPU wraps texture page addressing at VRAM boundaries.
    def word(x, y):
        i = ((y % H) * W + x % W) * 2
        return data[i] | data[i + 1] << 8
    pixels, masks = bytearray(), bytearray()
    for v in range(256):
        for u in range(256):
            packed = word(page_x + u // (16 // depth), page_y + v)
            if depth < 16:
                index = (packed >> ((u % (16 // depth)) * depth)) & ((1 << depth) - 1)
                color = word(clut_x + index, clut_y)
            else:
                color = packed
            channels = [(color >> shift) & 31 for shift in (0, 5, 10)]
            pixels.extend(((c << 3) | (c >> 2)) for c in channels)
            pixels.append(0 if color == 0 else 255)
            # STP is a rendering flag, not ordinary alpha; preserve it separately.
            flag = 255 if color & 0x8000 else 0
            masks.extend((flag, flag, flag, 255))
    return bytes(pixels), bytes(masks)


def destination_paths(source, output):
    """Refuse overwrites and keep disc-derived exports under the ignored out tree."""
    source, output = Path(source).resolve(), Path(output).resolve()
    out_root = (Path(__file__).resolve().parents[1] / 'out').resolve()
    if not output.is_relative_to(out_root) or output == out_root:
        raise ValueError('output must be within the repository out directory')
    if output.suffix.lower() != '.png':
        raise ValueError('output must have a .png extension')
    paths = (output, output.with_name(output.stem + '.stp.png'),
             output.with_name(output.stem + '.json'))
    if len(set(paths)) != 3 or source in paths:
        raise ValueError('output paths collide with each other or the source')
    if any(p.exists() for p in paths):
        raise FileExistsError('output already exists; choose a new output name')
    return paths


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vram', type=Path)
    parser.add_argument('output', type=Path, help='output PNG path')
    parser.add_argument('--page-x', type=int, required=True)
    parser.add_argument('--page-y', type=int, required=True)
    parser.add_argument('--depth', type=int, choices=(4, 8, 16), required=True)
    parser.add_argument('--clut-x', type=int)
    parser.add_argument('--clut-y', type=int)
    parser.add_argument('--evidence', help='local draw-list path or other source for page/CLUT selection')
    args = parser.parse_args()
    data = args.vram.read_bytes()
    pixels, masks = decode(data, args.page_x, args.page_y, args.depth, args.clut_x, args.clut_y)
    output, mask_path, meta_path = destination_paths(args.vram, args.output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open('xb') as f:
        f.write(png(256, 256, pixels))
    with mask_path.open('xb') as f:
        f.write(png(256, 256, masks))
    metadata = json.dumps({
        'source_vram': str(args.vram.resolve()), 'source_sha256': hashlib.sha256(data).hexdigest(),
        'page_x_words': args.page_x, 'page_y': args.page_y, 'depth_bits': args.depth,
        'clut_x_words': args.clut_x, 'clut_y': args.clut_y, 'width': 256, 'height': 256,
        'selection_evidence': args.evidence,
        'stp_mask': mask_path.name, 'note': 'Snapshot interpretation; verify page and CLUT against draw commands at the same time. STP is not alpha.'
    }, indent=2) + '\n'
    with meta_path.open('x', encoding='utf-8') as f:
        f.write(metadata)
    print('Wrote', output, mask_path, meta_path)


if __name__ == '__main__':
    main()
