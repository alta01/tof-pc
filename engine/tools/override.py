"""Override recipes (`tofovr 1`): a patched archive file as copy ranges from the user's disc plus our own bytes.

A recipe never holds game bytes that the disc already has: matching runs of at least MIN_COPY bytes become
`copy` lines (offsets into the original file) and only differing bytes are `put`. The C runtime parses the
same format, so the grammar here is a contract (see the module-level FORMAT text).

    tofovr 1
    # comment
    file <index> size <size> crc <crc> out <outlen>
    copy <out> <from> <len>
    put <out> <hex>

A `palette` line may follow the magic (and comments) but must come BEFORE the first `file` line:

    palette <map as 0x lowercase hex> <entity decimal> hue <0..359 decimal>     e.g. palette 0x6c 31 hue 220

It asks the renderer to hue-shift that map entity's palette; it never changes file bytes. `parse_recipe` validates
it (and returns the same value as without it); `palette_rules` returns [(map_id, entity, hue)].

CLI (from the repo root):
    py -3.14 -m tools.override make --file N --patched X.bin -o R.tofovr [--disc BIN]
    py -3.14 -m tools.override apply R.tofovr --file N -o OUT.bin [--disc BIN]
    py -3.14 -m tools.override stats R.tofovr
"""
import argparse
import os
import re
import sys
import zlib

MAGIC = "tofovr 1"
MIN_COPY = 8
MAX_PUT = 64

_DEC = re.compile(r"[0-9]+\Z")
_CRC = re.compile(r"[0-9a-f]{8}\Z")
_HEX = re.compile(r"(?:[0-9a-f]{2})+\Z")
_MAPHEX = re.compile(r"0x[0-9a-f]+\Z")


def _crc(b):
    return "%08x" % (zlib.crc32(b) & 0xFFFFFFFF)


MAX_CANDIDATES = 32  # anchor positions tried per MIN_COPY-byte key (zero runs repeat a key thousands of times)


def _matches(orig, patched):
    """[(out, from, len)] copy runs of at least MIN_COPY bytes, greedy left to right over `patched`.

    Linear-time anchor matching (difflib.SequenceMatcher with autojunk=False is near-quadratic on byte data: it ran
    over 14 CPU minutes on the 347 script files). At each position the copy that continues the previous one is tried
    first, which is how an edited script reads (runs shifted by an insertion), then up to MAX_CANDIDATES positions
    holding the same MIN_COPY bytes; the longest extension wins. Bytes with no run become puts."""
    index = {}
    for a in range(len(orig) - MIN_COPY + 1):
        lst = index.setdefault(orig[a:a + MIN_COPY], [])
        if len(lst) < MAX_CANDIDATES:
            lst.append(a)
    runs, j, cont = [], 0, None
    while j + MIN_COPY <= len(patched):
        key = patched[j:j + MIN_COPY]
        cands = index.get(key, ())
        if cont is not None and orig[cont:cont + MIN_COPY] == key:
            cands = [cont] + [a for a in cands if a != cont]
        best_a, best_n = None, 0
        for a in cands:
            n = MIN_COPY
            while a + n < len(orig) and j + n < len(patched) and orig[a + n] == patched[j + n]:
                n += 1
            if n > best_n:
                best_a, best_n = a, n
        if best_n >= MIN_COPY:
            runs.append((j, best_a, best_n))
            j += best_n
            cont = best_a + best_n
        else:
            j += 1
    return runs


def make_recipe(index, orig, patched):
    """One `file` block turning `orig` (the TOC-sized original bytes) into `patched`."""
    orig, patched = bytes(orig), bytes(patched)
    ops = []  # ("copy", out, from, len) | ("put", out, bytes), sorted by out
    pos = 0

    def put(lo, hi):
        for k in range(lo, hi, MAX_PUT):
            ops.append(("put", k, patched[k:min(hi, k + MAX_PUT)]))

    for b, a, n in _matches(orig, patched):
        put(pos, b)
        ops.append(("copy", b, a, n))
        pos = b + n
    put(pos, len(patched))
    lines = ["file %d size %d crc %s out %d" % (index, len(orig), _crc(orig), len(patched))]
    for op in ops:
        if op[0] == "copy":
            lines.append("copy %d %d %d" % op[1:])
        else:
            lines.append("put %d %s" % (op[1], op[2].hex()))
    return "\n".join(lines) + "\n"


def _num(tok, ln, what):
    if not _DEC.match(tok):
        raise ValueError("line %d: %s %r is not a decimal number" % (ln, what, tok))
    return int(tok)


def _palette(t, ln):
    """['palette', map, entity, 'hue', n] -> (map_id, entity, hue) or ValueError naming the line."""
    if len(t) != 5 or t[3] != "hue":
        raise ValueError("line %d: malformed palette line" % ln)
    if not _MAPHEX.match(t[1]):
        raise ValueError("line %d: palette map %r is not 0x lowercase hex" % (ln, t[1]))
    ent, hue = _num(t[2], ln, "entity"), _num(t[4], ln, "hue")
    if hue > 359:
        raise ValueError("line %d: palette hue %d out of 0..359" % (ln, hue))
    return int(t[1], 16), ent, hue


def palette_rules(text):
    """[(map_id, entity, hue)] of the recipe's palette lines (the recipe is validated first)."""
    parse_recipe(text)
    return [_palette(raw.split(" "), ln) for ln, raw in enumerate(text.split(chr(10)), 1) if raw.startswith("palette ")]


def parse_recipe(text):
    """Strictly parse a recipe; return [{"index","size","crc","outlen","ops":[...]}] (ops as in make_recipe).
    Raises ValueError naming the line on any violation."""
    blocks, seen = [], set()
    cur = None
    cursor = 0
    magic = False

    def close(ln):
        if cur is not None and cursor != cur["outlen"]:
            raise ValueError("line %d: file %d covers %d of %d output bytes" % (ln, cur["index"], cursor, cur["outlen"]))

    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    for ln, raw in enumerate(lines, 1):
        if "\r" in raw:
            raise ValueError("line %d: carriage return" % ln)
        if raw.strip() == "" or raw.startswith("#"):
            continue
        if not magic:
            if raw != MAGIC:
                raise ValueError("line %d: bad magic %r, expected %r" % (ln, raw, MAGIC))
            magic = True
            continue
        t = raw.split(" ")
        if t[0] == "palette":
            if cur is not None:
                raise ValueError("line %d: palette line after a file line" % ln)
            _palette(t, ln)
            continue
        if t[0] == "file":
            if len(t) != 8 or (t[2], t[4], t[6]) != ("size", "crc", "out"):
                raise ValueError("line %d: malformed file line" % ln)
            close(ln)
            idx = _num(t[1], ln, "index")
            if idx in seen:
                raise ValueError("line %d: duplicate file %d" % (ln, idx))
            if not _CRC.match(t[5]):
                raise ValueError("line %d: crc %r is not 8 lowercase hex digits" % (ln, t[5]))
            seen.add(idx)
            cur = {"index": idx, "size": _num(t[3], ln, "size"), "crc": t[5], "outlen": _num(t[7], ln, "out"), "ops": []}
            blocks.append(cur)
            cursor = 0
            continue
        if cur is None:
            raise ValueError("line %d: %r before any file line" % (ln, t[0]))
        if t[0] == "copy":
            if len(t) != 4:
                raise ValueError("line %d: malformed copy line" % ln)
            out, frm, n = (_num(t[1], ln, "out"), _num(t[2], ln, "from"), _num(t[3], ln, "len"))
            if n == 0:
                raise ValueError("line %d: empty copy" % ln)
            if frm + n > cur["size"]:
                raise ValueError("line %d: copy %d+%d runs past size %d" % (ln, frm, n, cur["size"]))
            op, width = ("copy", out, frm, n), n
        elif t[0] == "put":
            if len(t) != 3:
                raise ValueError("line %d: malformed put line" % ln)
            out = _num(t[1], ln, "out")
            if not _HEX.match(t[2]):
                raise ValueError("line %d: put data is not lowercase even-length hex" % ln)
            data = bytes.fromhex(t[2])
            if len(data) > MAX_PUT:
                raise ValueError("line %d: put of %d bytes exceeds %d" % (ln, len(data), MAX_PUT))
            op, width = ("put", out, data), len(data)
        else:
            raise ValueError("line %d: unknown directive %r" % (ln, t[0]))
        if out < cursor:
            raise ValueError("line %d: overlap, out %d < %d already covered" % (ln, out, cursor))
        if out > cursor:
            raise ValueError("line %d: gap, out %d > %d covered" % (ln, out, cursor))
        cursor += width
        if cursor > cur["outlen"]:
            raise ValueError("line %d: output runs past outlen %d" % (ln, cur["outlen"]))
        cur["ops"].append(op)
    if not magic:
        raise ValueError("line 1: bad magic (empty recipe)")
    close(len(lines) + 1)
    return blocks


def apply_recipe(text, originals):
    """Apply every block; `originals` maps absolute file index to the original bytes."""
    out = {}
    for blk in parse_recipe(text):
        idx = blk["index"]
        if idx not in originals:
            raise ValueError("file %d: original not supplied" % idx)
        orig = originals[idx]
        if len(orig) != blk["size"]:
            raise ValueError("file %d: original is %d bytes, recipe says %d" % (idx, len(orig), blk["size"]))
        if _crc(orig) != blk["crc"]:
            raise ValueError("file %d: original crc %s, recipe says %s" % (idx, _crc(orig), blk["crc"]))
        buf = bytearray()
        for op in blk["ops"]:
            buf += orig[op[2]:op[2] + op[3]] if op[0] == "copy" else op[2]
        out[idx] = bytes(buf)
    return out


def stats(text):
    """[(index, copies, copy_bytes, puts, put_bytes, outlen)] per file block."""
    res = []
    for blk in parse_recipe(text):
        c = [o for o in blk["ops"] if o[0] == "copy"]
        p = [o for o in blk["ops"] if o[0] == "put"]
        res.append((blk["index"], len(c), sum(o[3] for o in c), len(p), sum(len(o[2]) for o in p), blk["outlen"]))
    return res


# ---------------------------------------------------------------------------------------------------------
# disc access (uses tof.archive / tof.disc; no new reader)

def read_original(disc_path, index):
    """The TOC-sized bytes of absolute archive file `index`."""
    from tof import archive
    from tof.disc import Disc
    with Disc(disc_path) as d:
        entries, _sections = archive.read_toc(d)
        if not 0 <= index < len(entries) or entries[index].empty:
            raise ValueError("archive file %d does not exist" % index)
        e = entries[index]
        return archive.read_entry(d, {"lba": e.lba, "sectors": e.sectors, "size": e.size})


def _disc(arg):
    p = arg or os.environ.get("TOF_DISC")
    if not p:
        raise SystemExit("no disc image: pass --disc or set TOF_DISC")
    return p


def main(argv=None):
    ap = argparse.ArgumentParser(prog="tools.override", description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("make")
    m.add_argument("--file", type=int, required=True)
    m.add_argument("--patched", required=True)
    m.add_argument("-o", "--out", required=True)
    m.add_argument("--disc")
    a = sub.add_parser("apply")
    a.add_argument("recipe")
    a.add_argument("--file", type=int, required=True)
    a.add_argument("-o", "--out", required=True)
    a.add_argument("--disc")
    s = sub.add_parser("stats")
    s.add_argument("recipe")
    args = ap.parse_args(argv)

    if args.cmd == "make":
        orig = read_original(_disc(args.disc), args.file)
        with open(args.patched, "rb") as fh:
            patched = fh.read()
        text = make_recipe(args.file, orig, patched)
        with open(args.out, "w", newline="\n") as fh:
            fh.write(MAGIC + "\n" + text)
        print("wrote %s" % args.out)
    elif args.cmd == "apply":
        with open(args.recipe, newline="") as fh:
            text = fh.read()
        orig = read_original(_disc(args.disc), args.file)
        res = apply_recipe(text, {args.file: orig})
        if args.file not in res:
            raise SystemExit("recipe has no block for file %d" % args.file)
        with open(args.out, "wb") as fh:
            fh.write(res[args.file])
        print("wrote %s (%d bytes)" % (args.out, len(res[args.file])))
    else:
        with open(args.recipe, newline="") as fh:
            text = fh.read()
        for idx, nc, cb, npu, pb, outlen in stats(text):
            print("file %d: out %d, copies %d (%d bytes), puts %d (%d bytes)" % (idx, outlen, nc, cb, npu, pb))


if __name__ == "__main__":
    main()
