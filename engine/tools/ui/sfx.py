"""Render one of the game's sound effects from an r3 --spu-log capture -> a 16-bit stereo 44.1 kHz WAV.

Method (docs/learn/08-input-sound.md, "Finding a sound effect in the log"): every register write and DMA before the
clip is applied without rendering and the key-ons before it are dropped; inside the clip only the listed
(sample:voice) key-ons are kept, so only that effect plays. The clip is cut at the last audible sample (or at --max-ms)
and faded out over its last --fade-ms.

    py -3.14 -m tools.ui.sfx LOG_DIR OUT.wav T0 SAMPLES t:voice[,t:voice...] [--max-ms N] [--fade-ms N]

The effects kept in assets/ui (captured 2026-11-29 from playtest/rue-opening.txt with START, cursor moves and the
title screen's confirm; SPU RAM start addresses in learn/08):
    sfx_open.wav    the Start menu opening        (06d050 / 06d070)
    sfx_move.wav    the cursor tick               (06d010)
    sfx_select.wav  the title screen's confirm    (076610)
"""
import argparse
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tests"))
import spu_oracle as so  # noqa: E402


def render(log_dir, t0, maxn, keep):
    events = []
    for ln in (log_dir / "spu.log").read_text().splitlines():
        p = ln.split()
        if p and p[0] == "W":
            events.append((int(p[1]), "W", int(p[2], 16), int(p[3], 16)))
        elif p and p[0] == "D":
            events.append((int(p[1]), "D", int(p[2], 16), (log_dir / p[4]).read_bytes()[:int(p[3])]))
    spu = so.SPU()
    out, ei = [], 0
    while ei < len(events) and events[ei][0] < t0:
        _, kind, a, b = events[ei]
        if kind == "D":
            spu.dma(a, b)
        else:
            spu.write(a, 0 if a in (0x188, 0x18A) else b)
        ei += 1
    for t in range(t0, t0 + maxn):
        while ei < len(events) and events[ei][0] <= t:
            et, kind, a, b = events[ei]
            if kind == "D":
                spu.dma(a, b)
            elif a in (0x188, 0x18A):
                mask = 0
                for v in keep.get(et, ()):
                    if (v < 16) == (a == 0x188):
                        mask |= 1 << (v % 16)
                spu.write(a, b & mask)
            else:
                spu.write(a, b)
            ei += 1
        spu.render(1, out)
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m tools.ui.sfx", description=__doc__.split("\n")[0])
    ap.add_argument("log_dir")
    ap.add_argument("out")
    ap.add_argument("t0", type=int)
    ap.add_argument("samples", type=int)
    ap.add_argument("keys")
    ap.add_argument("--max-ms", type=int, default=0)
    ap.add_argument("--fade-ms", type=int, default=40)
    a = ap.parse_args(argv)
    keep = {}
    for item in a.keys.split(","):
        t, v = item.split(":")
        keep.setdefault(int(t), set()).add(int(v))
    out = render(pathlib.Path(a.log_dir), a.t0, a.samples, keep)
    n = len(out) // 2
    last = max((i for i in range(n) if abs(out[2 * i]) > 16 or abs(out[2 * i + 1]) > 16), default=0)
    n = min(n, last + 441)
    if a.max_ms:
        n = min(n, a.max_ms * 441 // 10)
    fade = min(n, a.fade_ms * 441 // 10)
    for i in range(n - fade, n):
        k = (n - i) / fade
        out[2 * i] = int(out[2 * i] * k)
        out[2 * i + 1] = int(out[2 * i + 1] * k)
    data = struct.pack("<%dh" % (2 * n), *out[:2 * n])
    hdr = (b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVEfmt " +
           struct.pack("<IHHIIHH", 16, 1, 2, 44100, 44100 * 4, 4, 16) + b"data" + struct.pack("<I", len(data)))
    pathlib.Path(a.out).write_bytes(hdr + data)
    print(a.out, "samples", n, "ms", round(n / 44.1), "peak", max((abs(x) for x in out[:2 * n]), default=0))


if __name__ == "__main__":
    main()
