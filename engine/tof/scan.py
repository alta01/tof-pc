"""First-pass classifier for the 4930 archive files, and a scan for embedded signatures.

The classes are structural guesses, each with a strict check. See docs/ARCHIVE.md for the file table.
"""
import json
import math
import os
import struct
import sys
from collections import Counter

from .archive import build_manifest, read_entry
from .disc import Disc

KINDS = ("bgmpack", "sfxpack", "text", "compressed_candidate", "offset_pack", "spu_adpcm", "zero", "unknown")

# compressed_candidate: u32 n, u16 flags, u16 1, with n / file size inside this window.
COMP_FLAGS = (0x02, 0xA2, 0x0A, 0x4A)
COMP_RATIO = (0.94, 3.1)

# offset_pack: u32 0, u32 count, count ascending u32 offsets. The first offset is the end of the
# header, which is a few words past the count-sized table. A larger gap is not accepted.
PACK_MAX_SLACK = 64

# spu_adpcm: share of 16-byte frames that must be valid, the filter/shift/flag limits, and a minimum
# size (a few frames can pass by chance; the smallest real sample is 1072 bytes).
ADPCM_MIN_FRAMES = 16
ADPCM_MIN_VALID = 0.95
ADPCM_MAX_FILTER = 4
ADPCM_MAX_SHIFT = 12
ADPCM_FLAGS = frozenset((0, 1, 2, 3, 4, 6, 7))

# text: share of bytes that are printable ASCII, CR, LF or TAB, measured after dropping trailing
# NULs (the archive pads small files, e.g. a short word, CRLF, NUL) and on at least TEXT_MIN_LEN bytes.
TEXT_MIN = 0.95
TEXT_MIN_LEN = 4
_TEXT_BYTES = frozenset(range(0x20, 0x7F)) | {0x09, 0x0A, 0x0D}

TIM_FLAGS = (0, 1, 2, 3, 8, 9)
ENTROPY_BYTES = 4096


def entropy(data):
    """Shannon entropy in bits per byte."""
    if not data:
        return 0.0
    n = len(data)
    return -sum(c / n * math.log2(c / n) for c in Counter(data).values())


def _text_fraction(data):
    """Printable share of data without its trailing NULs; 0.0 if too little is left."""
    body = data.rstrip(b"\x00")
    if len(body) < TEXT_MIN_LEN:
        return 0.0
    return sum(b in _TEXT_BYTES for b in body) / len(body)


def _offset_pack(data):
    """Return the entry count if data is u32 0, u32 n, n ascending offsets, else None."""
    if len(data) < 12 or data[:4] != b"\0\0\0\0":
        return None
    n = struct.unpack_from("<I", data, 4)[0]
    table_end = 8 + 4 * n
    if n < 1 or table_end > len(data):
        return None
    offs = struct.unpack_from("<%dI" % n, data, 8)
    if any(a > b for a, b in zip(offs, offs[1:])):
        return None
    if offs[-1] > len(data):
        return None
    if not table_end <= offs[0] <= table_end + PACK_MAX_SLACK:
        return None
    return n


def _adpcm_frame_ok(frame):
    return (frame[0] >> 4) <= ADPCM_MAX_FILTER and (frame[0] & 15) <= ADPCM_MAX_SHIFT and frame[1] in ADPCM_FLAGS


def _adpcm_valid_fraction(data):
    frames = len(data) // 16
    if not frames:
        return 0.0
    return sum(_adpcm_frame_ok(data[i:i + 16]) for i in range(0, frames * 16, 16)) / frames


def classify(data):
    """Return (kind, info). The checks run in a fixed order, strictest structure first."""
    if not data:
        return "unknown", {"entropy": 0.0}
    if not any(data):
        return "zero", {}
    if data.startswith(b"BGMPACK "):
        return "bgmpack", {}
    if data.startswith(b"SFXPACK "):
        return "sfxpack", {}
    frac = _text_fraction(data)
    if frac >= TEXT_MIN:
        return "text", {"printable": round(frac, 4)}
    if len(data) >= 8:
        n, flags, one = struct.unpack_from("<IHH", data)
        ratio = n / len(data)
        if flags in COMP_FLAGS and one == 1 and COMP_RATIO[0] <= ratio <= COMP_RATIO[1]:
            return "compressed_candidate", {"n": n, "flags": flags, "ratio": round(ratio, 3)}
    count = _offset_pack(data)
    if count is not None:
        return "offset_pack", {"count": count}
    if len(data) % 16 == 0 and len(data) >= 16 * ADPCM_MIN_FRAMES:
        valid = _adpcm_valid_fraction(data)
        if valid >= ADPCM_MIN_VALID:
            return "spu_adpcm", {"valid": round(valid, 4)}
    return "unknown", {"entropy": round(entropy(data[:ENTROPY_BYTES]), 3)}


def _tim_at(data, off):
    """True if a plausible TIM starts at off: flags, CLUT block, image block all inside data."""
    if off + 20 > len(data):
        return False
    flags = struct.unpack_from("<I", data, off + 4)[0]
    if flags not in TIM_FLAGS:
        return False
    pos = off + 8
    if flags & 8:
        # CLUT block: u32 length (12 + w*h*2), u16 x, y, w, h in VRAM halfwords.
        blen, x, y, w, h = struct.unpack_from("<IHHHH", data, pos)
        if not (0 < w <= 256 and 0 < h <= 512 and x + w <= 1024 and y + h <= 512):
            return False
        if blen != 12 + w * h * 2 or pos + blen + 12 > len(data):
            return False
        pos += blen
    if pos + 12 > len(data):
        return False
    blen, x, y, w, h = struct.unpack_from("<IHHHH", data, pos)
    if not (0 < w <= 1024 and 0 < h <= 512 and x + w <= 1024 and y + h <= 512):
        return False
    return blen == 12 + w * h * 2 and pos + blen <= len(data)


def find_embedded(data):
    """List of (offset, kind): TIM (4-byte aligned), pBAV, pQES, VAGp (any alignment)."""
    found = []
    pos = data.find(b"\x10\0\0\0")
    while pos >= 0:
        if pos % 4 == 0 and _tim_at(data, pos):
            found.append((pos, "tim"))
        pos = data.find(b"\x10\0\0\0", pos + 1)
    for magic, kind in ((b"pBAV", "vab"), (b"pQES", "seq"), (b"VAGp", "vag")):
        pos = data.find(magic)
        while pos >= 0:
            found.append((pos, kind))
            pos = data.find(magic, pos + 1)
    return sorted(found)


def scan_disc(disc):
    """Classify every archive file; return a JSON-ready dict keyed by file index."""
    out = {}
    for f in build_manifest(disc)["files"]:
        data = read_entry(disc, f)
        kind, info = classify(data)
        out["%04d" % f["index"]] = {
            "section": f["section"], "size": f["size"], "kind": kind, "info": info,
            "embedded": [list(e) for e in find_embedded(data)],
        }
    return out


def summarize(scan):
    lines = []
    kinds = Counter(v["kind"] for v in scan.values())
    lines.append("files: %d" % len(scan))
    for k in KINDS:
        lines.append("  %-22s %5d" % (k, kinds.get(k, 0)))
    sections = sorted(set(v["section"] for v in scan.values()))
    lines.append("kind per section:")
    lines.append("  sec " + " ".join("%6.6s" % k for k in KINDS))
    for s in sections:
        c = Counter(v["kind"] for v in scan.values() if v["section"] == s)
        lines.append("  %3d " % s + " ".join("%6d" % c.get(k, 0) for k in KINDS))
    emb = Counter(e[1] for v in scan.values() for e in v["embedded"])
    nfiles = Counter(k for v in scan.values() for k in set(e[1] for e in v["embedded"]))
    lines.append("embedded signatures (hits / files):")
    for k in ("tim", "vab", "seq", "vag"):
        lines.append("  %-4s %6d / %d" % (k, emb.get(k, 0), nfiles.get(k, 0)))
    unk = sorted((v["size"], i, v) for i, v in scan.items() if v["kind"] == "unknown")[::-1][:20]
    lines.append("largest unknown files (index, section, bytes, entropy of first 4 KB):")
    for size, i, v in unk:
        lines.append("  %s  sec %d  %8d  %.3f" % (i, v["section"], size, v["info"]["entropy"]))
    return "\n".join(lines)


def main(argv):
    if len(argv) != 3:
        print("usage: python -m tof.scan <bin> <out_dir>")
        return 2
    os.makedirs(argv[2], exist_ok=True)
    with Disc(argv[1]) as d:
        scan = scan_disc(d)
    with open(os.path.join(argv[2], "scan.json"), "w") as fh:
        json.dump(scan, fh, indent=1, sort_keys=True)
    print(summarize(scan))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
