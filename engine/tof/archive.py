"""The disc archive: file table at LBA 23..34, files from LBA 35 (see docs/ARCHIVE.md)."""
import json
import os
import struct
import sys
from collections import Counter, namedtuple

from . import SECTOR_USER
from .disc import Disc

HEADER_LBA = 23
ENTRIES_LBA = 24
ENTRIES_BYTES = 20000
SECTIONS_LBA = 34
SECTIONS_BYTES = 34
HEADER_BYTES = 41

Entry = namedtuple("Entry", "index lba sectors size pad empty")


def parse_toc(entry_bytes, num_sectors):
    """Decode the entry table; return every used Entry up to and including the sentinel."""
    words = struct.unpack("<%dI" % (len(entry_bytes) // 4), entry_bytes)
    used = 0
    for i, w in enumerate(words):
        if w:
            used = i + 1  # the last non-zero word is the end sentinel
    if not used:
        raise ValueError("entry table is empty")
    lbas = [w & 0x7FFFFF for w in words[:used]]
    for i, lba in enumerate(lbas):
        if lba > num_sectors:
            raise ValueError("entry %d: LBA %d beyond disc (%d sectors)" % (i, lba, num_sectors))
        if i and lba < lbas[i - 1]:
            raise ValueError("entry %d: LBA %d decreases from %d" % (i, lba, lbas[i - 1]))
    if not words[used - 1] & 0x800000:
        raise ValueError("last used entry %d is not an empty sentinel" % (used - 1))
    out = []
    for i, w in enumerate(words[:used]):
        empty = bool(w & 0x800000)
        pad = w >> 24
        sectors = lbas[i + 1] - lbas[i] if i + 1 < used else 0
        size = 0 if empty else sectors * SECTOR_USER - pad * 8
        if not empty and not 0 < size <= sectors * SECTOR_USER:
            raise ValueError("entry %d: bad size %d (%d sectors, pad %d)" % (i, size, sectors, pad))
        out.append(Entry(i, lbas[i], sectors, size, pad, empty))
    return out


def parse_sections(section_bytes):
    """17 first-entry indices; None where the section is unused (0xFFFF)."""
    vals = struct.unpack("<%dH" % (len(section_bytes) // 2), section_bytes)
    return [None if v == 0xFFFF else v for v in vals]


def check_header(header_bytes):
    """LBA 23: u16 format, then (lba, size) of header, entries and sections. Fail closed
    unless it describes exactly the format-2 layout this module hard-codes."""
    want = (1, 2, HEADER_LBA, HEADER_BYTES, ENTRIES_LBA, ENTRIES_BYTES, SECTIONS_LBA, SECTIONS_BYTES)
    got = struct.unpack_from("<8H", header_bytes)
    if got != want:
        raise ValueError("TOC header %s != expected %s" % (got, want))


def read_toc(disc):
    """Return (entries, sections) read from the disc."""
    check_header(disc.read_form1(HEADER_LBA))
    ent = disc.read_form1(ENTRIES_LBA, (ENTRIES_BYTES + SECTOR_USER - 1) // SECTOR_USER)[:ENTRIES_BYTES]
    sec = disc.read_form1(SECTIONS_LBA)[:SECTIONS_BYTES]
    return parse_toc(ent, disc.num_sectors), parse_sections(sec)


def _eof_ok(disc, e):
    return bool(disc.sector_info(e.lba + e.sectors - 1).submode & 0x80)


def build_manifest(disc):
    entries, sections = read_toc(disc)
    firsts = sorted((first, s) for s, first in enumerate(sections) if first is not None)
    files = []
    for e in entries:
        if e.empty:
            continue
        first, sec = max(fs for fs in firsts if fs[0] <= e.index)
        files.append({
            "index": e.index, "lba": e.lba, "sectors": e.sectors, "size": e.size,
            "section": sec, "rel_index": e.index - first, "eof_ok": _eof_ok(disc, e),
        })
    # Tile LBA 0..N: system area, TOC, files in LBA order, and explicit unclaimed gaps.
    regions = [{"start": 0, "end": HEADER_LBA, "kind": "system"},
               {"start": HEADER_LBA, "end": SECTIONS_LBA + 1, "kind": "toc"}]
    pos = SECTIONS_LBA + 1
    for f in sorted(files, key=lambda f: f["lba"]):
        if f["lba"] < pos:
            raise ValueError("file %d overlaps previous region" % f["index"])
        if f["lba"] > pos:
            regions.append({"start": pos, "end": f["lba"], "kind": "unclaimed"})
        pos = f["lba"] + f["sectors"]
        regions.append({"start": f["lba"], "end": pos, "kind": "file", "index": f["index"]})
    if pos < disc.num_sectors:
        regions.append({"start": pos, "end": disc.num_sectors, "kind": "unclaimed"})
    return {
        "disc_sectors": disc.num_sectors,
        "toc": {"entries": len(entries), "lbas": [e.lba for e in entries],
                "sizes": [e.size for e in entries], "empty": [e.index for e in entries if e.empty]},
        "sections": sections,
        "files": files,
        "regions": regions,
    }


def read_entry(disc, f):
    """Exactly f['size'] bytes of a manifest file entry."""
    return disc.read_form1(f["lba"], f["sectors"])[:f["size"]]


def extract(disc, manifest, out_dir):
    d = os.path.join(out_dir, "files")
    os.makedirs(d, exist_ok=True)
    for f in manifest["files"]:
        with open(os.path.join(d, "%04d.bin" % f["index"]), "wb") as fh:
            fh.write(read_entry(disc, f))


def main(argv):
    if len(argv) != 3:
        print("usage: python -m tof.archive <bin> <out_dir>")
        return 2
    os.makedirs(argv[2], exist_ok=True)
    with Disc(argv[1]) as d:
        m = build_manifest(d)
        with open(os.path.join(argv[2], "manifest.json"), "w") as fh:
            json.dump(m, fh, indent=1, sort_keys=True)
        extract(d, m, argv[2])
    files = m["files"]
    print("files: %d, total bytes: %d" % (len(files), sum(f["size"] for f in files)))
    for s, n in sorted(Counter(f["section"] for f in files).items()):
        print("  section %d: %d files" % (s, n))
    for r in m["regions"]:
        if r["kind"] == "unclaimed":
            print("unclaimed: LBA %d..%d (%d sectors)" % (r["start"], r["end"] - 1, r["end"] - r["start"]))
    print("eof_ok failures: %d" % sum(not f["eof_ok"] for f in files))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
