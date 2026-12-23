"""Cut the game's feather menu cursor out of a captured frame of its Start menu -> assets/ui/feather.png (RGBA).

The frame is r3 --video-at output with the Start menu open (2026-11-29: playtest/rue-opening.txt cut at video 7180,
START at 7200, frame_v7230.ppm). The feather sits over dark wood at (26, 64) size 40x16 in the 512-wide frame; its
pixels are the bright, unsaturated ones (sum > 3 * 0x70 and not the tan panel's orange), everything else is
transparent.

    py -3.14 -m tools.ui.feather FRAME.ppm OUT.png [--rect X,Y,W,H]
"""
import argparse

from tools import vram_texture as vt


def read_ppm(path):
    b = open(path, "rb").read()
    parts, i = [], 0
    while len(parts) < 4:
        while b[i:i + 1].isspace():
            i += 1
        if b[i:i + 1] == b"#":
            while b[i:i + 1] != b"\n":
                i += 1
            continue
        j = i
        while not b[j:j + 1].isspace():
            j += 1
        parts.append(b[i:j])
        i = j
    w, h = int(parts[1]), int(parts[2])
    return w, h, b[i + 1:i + 1 + w * h * 3]


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m tools.ui.feather", description=__doc__.split("\n")[0])
    ap.add_argument("frame")
    ap.add_argument("out")
    ap.add_argument("--rect", default="26,64,40,16")
    a = ap.parse_args(argv)
    x0, y0, fw, fh = (int(v) for v in a.rect.split(","))
    w, h, px = read_ppm(a.frame)
    out = bytearray(fw * fh * 4)
    for y in range(fh):
        for x in range(fw):
            c = px[((y0 + y) * w + x0 + x) * 3:((y0 + y) * w + x0 + x) * 3 + 3]
            if sum(c) > 3 * 0x70 and not (c[0] > 0xB0 and c[2] < 0x70):
                out[(y * fw + x) * 4:(y * fw + x) * 4 + 4] = bytes(c) + b"\xff"
    open(a.out, "wb").write(vt.png(fw, fh, bytes(out)))
    print(a.out, fw, fh)


if __name__ == "__main__":
    main()
