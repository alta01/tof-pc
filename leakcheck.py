"""Refuse a folder that holds anything from the game, or anything personal, before it leaves this PC.

    py -3.14 tools/pcbuild/leakcheck.py text FOLDER            no disc needed: file list, types, instruction text, names, byte tables
    py -3.14 tools/pcbuild/leakcheck.py disc FOLDER DISC.bin   every file against the disc and its unpacked files (numpy)

Exit 0 clean, 1 findings, 2 could not check. FOLDER is a bundle (assemble.py) or a tof-pc checkout.
The disc layer finds every shared run of MIN_RUN bytes or more with at least DISTINCT different values, in the raw bytes of each file
and in what its text decodes to: number tables as 8, 16 and 32 bit, hex and base64 strings, C and Python string escapes.
What it cannot see: data that was encrypted, compressed or re-ordered. A match is reported by place and length; the bytes are never printed."""
import base64, binascii, concurrent.futures as cf, fnmatch, hashlib, os, re, struct, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
MIN_RUN, DISTINCT = 16, 6
THIRD_RUN = 32  # other people's programs share standard tables (CRC, AES, MPEG) and code idioms with everything
THIRD = ("python/*", "toolchain/*", "upscaler/*", "runtime/lib/*", "runtime/sdl/*", "game/python/*")
TEXT = {".py", ".c", ".h", ".md", ".txt", ".csv", ".json", ".toml", ".cmd", ".ps1", ".yml", ".yaml", ".hlsl", ".iss", ".html", ".svg", ".gitignore", ".gitattributes", ""}
OURS = TEXT | {".o", ".lib", ".dll", ".png"}
BAD_TYPES = {".bin", ".cue", ".iso", ".img", ".chd", ".mcd", ".mcr", ".state", ".sav", ".tofovr", ".dmp", ".ppm", ".bmp", ".wav", ".xa", ".str", ".tim", ".vag", ".glb", ".obj", ".log", ".map", ".ini", ".pdb", ".env", ".pem", ".key"}
NAMED = [l.encode() for f in [HERE / "leak-names.txt"] if f.is_file() for l in f.read_text().split()]  # line 1: names to refuse anywhere; line 2: in our own files too. Not exported
PERSONAL = re.compile(rb"(?i)" + b"".join(n + b"|" for n in NAMED) + rb"[a-z]:[\\/]+users[\\/]+(?!public\b|name\b|you\b)\w+|[a-z]:[\\/]+(?:repos|games|tools|backups)[\\/]")
MINE = re.compile(rb"(?i)" + NAMED[0]) if NAMED else re.compile(rb"(?!)")  # in other people's programs, only what could come from this PC
SECRET = re.compile(rb"gh[pousr]_[A-Za-z0-9]{30,}|github_pat_\w{30,}|sk-[A-Za-z0-9_-]{24,}|AKIA[0-9A-Z]{16}|-----BEGIN [A-Z ]*PRIVATE KEY")
REG = r"\$?(?:zero|at|v[01]|a[0-3]|t[0-9]|s[0-8]|k[01]|gp|sp|fp|ra)"
OPS = r"(?:addiu|addu|subu|lui|ori|andi|xori|sltiu?|sltu|sllv?|srlv?|srav?|l[bhw]u?|s[bhw]|[ls]w[lr]|beqz?|bnez?|bgtz|blez|bltz|bgez|jalr?|multu?|divu?|mf(?:lo|hi)|mt[ch][02]|mfc[02]|[ls]wc2|nor|move|li)"
INSTR = re.compile(r"\b%s\s+%s\s*,\s*(?:%s|-?(?:0x)?[0-9a-fA-F]+(?:\(%s\))?)" % (OPS, REG, REG, REG))
NUM = r"-?(?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*"
RUN = re.compile(r"%s(?:[\s,{}()\[\]]+%s){3,}" % (NUM, NUM))
NAMES = re.compile(r"\b(?:FUN|DAT|LAB|PTR|SUB)_[0-9a-f]{8}\b")


def files(root): return sorted((p.relative_to(root).as_posix(), p) for p in root.rglob("*") if p.is_file() and ".git" not in p.relative_to(root).parts)
def third(rel): return any(fnmatch.fnmatch(rel, t) for t in THIRD)


def exceptions():
    """leak-exceptions.txt: 'layer path-pattern hash reason'. The hash is of the one table, run or phrase that was looked at, so anything
    else in the same file still counts. A finding prints its hash as [..]."""
    f = HERE / "leak-exceptions.txt"
    return [l.split(None, 3) for l in f.read_text(encoding="utf-8").splitlines() if l.strip() and l[0] != "#"] if f.is_file() else []


def sign(data): return hashlib.sha256(data).hexdigest()[:12]
def allowed(layer, rel, data, rows): return any(r[0] == layer and fnmatch.fnmatch(rel, r[1]) and r[2] == sign(data) for r in rows)


def counting(run):
    """12, 13, 14, ... in 8 or 16 bits: every program has such tables, and so does the game."""
    for b in (run, run[1:]):
        for width, order in ((1, "little"), (2, "little"), (2, "big")):
            v = [int.from_bytes(b[i:i + width], order) for i in range(0, len(b) - width + 1, width)]
            if len({y - x for x, y in zip(v, v[1:])}) == 1: return True
    return False


def numbers(text):
    """Every run of 4 or more plain numbers (16 bytes when they are 32-bit) -> (offset, values)."""
    for m in RUN.finditer(text):
        yield m.start(), [int(n.rstrip("uUlL"), 0) if not re.fullmatch(r"-?0\d+[uUlL]*", n) else int(n.rstrip("uUlL")) for n in re.findall(NUM, m[0])]


def text_file(job):
    (rel, p), bad, rows = job, [], exceptions()
    data, ext, other = p.read_bytes(), p.suffix.lower(), third(rel)
    def add(kind, what, found=None):
        found = what.encode() if found is None else found
        if not allowed(kind, rel, found, rows): bad.append((kind, rel, "%s [%s]" % (what, sign(found))))
    if ext in BAD_TYPES and not other or data[:12] == b"\0" + b"\xff" * 10 + b"\0" or data[:8] == b"PS-X EXE": add("type", "file type %s" % (ext or "disc data"))
    elif not other and ext not in OURS: add("type", "unexpected file type %s" % ext)
    for m in SECRET.finditer(data): add("secret", "looks like a key at byte %d" % m.start()); break
    hits = {m[0].decode("latin-1") for m in (MINE if other else PERSONAL).finditer(data)}
    if hits: add("personal", ", ".join(sorted(hits)[:4]))
    if other or ext not in TEXT: return bad
    t = data.decode("utf-8", "replace")
    n = [t.count("\n", 0, m.start()) + 1 for m in INSTR.finditer(t)]
    if n: add("instruction", "%d quoted instructions, first on line %d" % (len(n), n[0]))
    n = NAMES.findall(t)
    if n: add("symbol", "%d disassembler names, first %s" % (len(n), n[0]))
    for at, v in numbers(t):
        if len(v) >= 256 and len(set(v)) > 16: add("table", "%d numbers from line %d" % (len(v), t.count("\n", 0, at) + 1), repr(v).encode())
    return bad


def text_layer(root):
    with cf.ProcessPoolExecutor(4) as ex: return [b for got in ex.map(text_file, files(root), chunksize=16) for b in got]


# ---- the disc layer ----
def unpack(job):
    from tof.formats.character_tex import lz_decode
    data, out = job, []
    tries = [0]
    if len(data) >= 64:  # packed blocks inside a bundle start where one of its header words points
        tries += sorted({w & ~3 for w in struct.unpack_from("<16I", data) if 4 <= w < len(data) - 8})
    for o in tries:
        size = struct.unpack_from("<I", data, o)[0] if len(data) >= o + 8 else 0
        if not 256 <= size <= 4 << 20: continue
        try: raw, _ = lz_decode(data, o)
        except ValueError: continue
        if len(raw) == size: out.append(raw)
    return out


def corpus(disc, cache):
    """All data sectors in order, then every packed file unpacked -> (bytes, sorted 8-byte words, their places), kept in cache."""
    import numpy as np
    st = os.stat(disc); key = hashlib.sha256(("%s %d %d v2" % (disc, st.st_size, st.st_mtime_ns)).encode()).hexdigest()[:12]
    f = [cache / ("%s-%s.npy" % (key, n)) for n in ("data", "words", "at")]
    if not all(x.is_file() for x in f):
        from tof.archive import build_manifest, read_entry
        from tof.disc import Disc
        cache.mkdir(parents=True, exist_ok=True)
        raw = np.fromfile(disc, np.uint8); raw = raw[:len(raw) // 2352 * 2352].reshape(-1, 2352)
        form2 = (raw[:, 18] & 0x20) != 0
        parts = [raw[~form2, 24:2072].reshape(-1), raw[form2, 24:2348].reshape(-1)]; del raw
        with Disc(str(disc)) as d:
            man = build_manifest(d); entries = man["files"] if isinstance(man, dict) else man
            blobs = [bytes(read_entry(d, e)) for e in entries]
        n = 0
        with cf.ProcessPoolExecutor(4) as ex:
            for got in ex.map(unpack, blobs, chunksize=32):
                for b in got: parts.append(np.frombuffer(b + bytes(-len(b) % 8), np.uint8)); n += 1
        data = np.concatenate([np.concatenate([x, np.zeros(-len(x) % 8, np.uint8)]) for x in parts])
        print("corpus: %d MB, %d archive files, %d unpacked blocks" % (len(data) >> 20, len(blobs), n), flush=True)
        assert n > 100, "the unpacker found almost nothing"
        w = data.view("<u8"); keep = np.flatnonzero(varied(data.reshape(-1, 8)))
        order = np.argsort(w[keep], kind="stable")
        for path, x in zip(f, (data, w[keep][order], (keep[order] * 8).astype(np.int64))): np.save(str(path) + ".tmp.npy", x); os.replace(str(path) + ".tmp.npy", path)
    return [np.load(x, mmap_mode=None if i else "r") for i, x in enumerate(f)]


def varied(rows):
    """Rows of 8 bytes with at least 4 different values."""
    import numpy as np
    s = np.sort(rows, axis=1); return (np.count_nonzero(s[:, 1:] != s[:, :-1], axis=1) >= 3)


def runs(blob, C, least):
    """Longest shared runs of a blob with the corpus -> [(offset, length)]. An 8-byte word on an 8-byte corpus grid is inside any run of 15 or more."""
    import numpy as np
    data, words, at = C; b = np.frombuffer(blob, np.uint8); found, step = [], 1 << 22
    for base in range(0, max(0, len(b) - 7), step):
        win = np.lib.stride_tricks.sliding_window_view(b[base:base + step + 7], 8)
        q = win.copy().view("<u8").reshape(-1); i = np.searchsorted(words, q); i[i == len(words)] = 0
        hit = np.flatnonzero(words[i] == q)
        if len(hit): hit = hit[varied(win[hit])]
        end = -1
        for h in hit.tolist():
            o = base + h
            if o + 8 <= end: continue
            j, best = int(i[h]), (0, 0)
            for k in range(j, min(j + 200, len(words))):
                if words[k] != q[h]: break
                c = int(at[k]); s = e = 0
                while o - s > 0 and c - s > 0 and b[o - s - 1] == data[c - s - 1]: s += 1
                while o + 8 + e < len(b) and c + 8 + e < len(data) and b[o + 8 + e] == data[c + 8 + e]: e += 1
                best = max(best, (8 + s + e, s))
            if best[0] >= least and len(set(b[o - best[1]:o - best[1] + best[0]].tolist())) >= DISTINCT:
                found.append((o - best[1], best[0])); end = o - best[1] + best[0]
    return found


def decoded(rel, data):
    """What a file holds: its bytes, and what its text spells out -> (label, bytes)."""
    yield "bytes", data
    if Path(rel).suffix.lower() not in TEXT: return
    t = data.decode("utf-8", "replace")
    for at, v in numbers(t):
        line = t.count("\n", 0, at) + 1
        for name, lo, hi, fmt in (("8-bit", -128, 255, "B"), ("16-bit", -32768, 65535, "H"), ("32-bit", -(1 << 31), (1 << 32) - 1, "I")):
            keep = [x if lo <= x <= hi else 0 for x in v]; mask = (1 << struct.calcsize(fmt) * 8) - 1
            yield "%s table, line %d" % (name, line), struct.pack("<%d%s" % (len(v), fmt), *(x & mask for x in keep))
    for m in re.finditer(r"(?:[0-9a-fA-F]{2}[\s_:]?){16,}", t):
        h = re.sub(r"[\s_:]", "", m[0]); yield "hex, line %d" % (t.count("\n", 0, m.start()) + 1), bytes.fromhex(h[:len(h) // 2 * 2])
    for m in re.finditer(r"[A-Za-z0-9+/]{24,}={0,2}", t):
        try: yield "base64, line %d" % (t.count("\n", 0, m.start()) + 1), base64.b64decode(m[0][:len(m[0]) // 4 * 4])
        except (binascii.Error, ValueError): pass
    for m in re.finditer(r'(?:"(?:[^"\\\n]|\\.)*"\s*)+|(?:\'(?:[^\'\\\n]|\\.)*\'\s*)+', t):
        if "\\" in m[0]:
            s = "".join(x[1:-1] for x in re.findall(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'', m[0]))
            yield "string, line %d" % (t.count("\n", 0, m.start()) + 1), re.sub(rb"\\(x[0-9a-fA-F]{2}|[0-7]{1,3}|.)", lambda k: bytes([int(k[1][1:], 16)]) if k[1][:1] == b"x" and len(k[1]) == 3 else bytes([int(k[1], 8) & 255]) if k[1].isdigit() else {b"n": b"\n", b"t": b"\t", b"r": b"\r"}.get(k[1], k[1]), s.encode("latin-1", "replace"), flags=re.S)


def disc_layer(root, disc, cache=None):
    sys.path.insert(0, str(HERE.parents[1]))
    C = corpus(Path(disc), cache or HERE.parents[1] / "out/leakcheck"); bad, rows, n = [], exceptions(), 0
    # the check must see a planted piece of this disc, or it proves nothing
    assert runs(b"x" * 5 + bytes(C[0][int(C[2][len(C[2]) // 2]):][:64]), C, MIN_RUN), "self test: a planted run was not found"
    for rel, p in files(root):
        data = p.read_bytes(); n += len(data); least = THIRD_RUN if third(rel) else MIN_RUN; seen = {}
        for label, blob in (("bytes", data),) if third(rel) else decoded(rel, data):
            for o, size in runs(blob, C, least):
                run = blob[o:o + size]
                if not counting(run) and not allowed("disc", rel, run, rows): seen[(label, o)] = (size, sign(run))
        top = sorted(seen.items(), key=lambda x: -x[1][0])
        if top: bad.append(("disc", rel, "%d runs, %d bytes in all; longest: %s" % (len(top), sum(s for _, (s, _h) in top), "; ".join("%d bytes (%s, at %d) [%s]" % (s, k[0], k[1], h) for k, (s, h) in top[:int(os.environ.get("LEAK_SHOW", 4))]))))
    print("compared %d MB with the disc" % (n >> 20)); return bad


def main(argv):
    if len(argv) < 2 or argv[0] not in ("text", "disc") or len(argv) != (2 if argv[0] == "text" else 3): print(__doc__); return 2
    root = Path(argv[1]).resolve(); found = files(root)
    if not found: print("nothing to check in %s" % root); return 2
    bad = text_layer(root) if argv[0] == "text" else disc_layer(root, argv[2])
    for kind, rel, what in bad: print("LEAK %-11s %s: %s" % (kind, rel, what))
    print("%s layer: %d files, %d findings" % (argv[0], len(found), len(bad))); return int(bool(bad))


if __name__ == "__main__": sys.exit(main(sys.argv[1:]))
