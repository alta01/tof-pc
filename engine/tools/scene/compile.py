"""Scene compiler (plan 010 S1/S2): a `tof-scene 0` document -> the map's patched script file and a `tofovr 1` recipe.

  py -3.14 -m tools.scene.compile SCENE.json [--disc BIN] [-o OUT.bin] [--recipe OUT.tofovr]

The base is the user's own script file (the document's `base`: section 5 rel index, size and crc, checked so a
document extracted from another disc or region is refused). Its source text (`to_source`) keeps every record,
data block, text pool and map header; each handler region named by the document (`entry` + `steps`, and every key
of `tracks`) is replaced by the lines its steps emit (tools/scene/steps.py), and the text is assembled with label
relocation (tof/formats/mapscript_asm.py). Regions the document does not name are kept as they are.

Two additions (plan 010 D9) grow the file without moving any existing index:
- `entities_add`: [{"fields": [int...], "slots": 8, "events": {"k": "En.k"}}]. Each is a new entity record after
  the last existing one, so it is entity N, N+1, ... (N = the base file's count). An event value names an existing
  handler (shared, as E11-E13 share theirs) or a key of `tracks` that has no region in the base file: that track
  becomes a new handler region, placed before the text pool.
- `messages`: {"label": "text"} or {"label": {"tail": "text"}}, appended to the end of the text pool as `.msg`
  (0x02-terminated) or `.tail` (a choice ends `{08}{05}` with no terminator). A step references one as
  `x15 LEN label 0` / `x16 LEN label [...]`; LEN is checked against the encoded length.
Zero padding keeps the text pool and the zeros table 4-aligned, as in the game's files.

The recipe (`--recipe`) is tools/override.make_recipe over the TOC-sized original: the compiled file plus the
original's bytes past the script, as copy ranges from the user's file and `put`s for what differs. A document
extracted and compiled unchanged gives the original file and a recipe with no `put` line.
"""
import argparse
import json
import re
import sys
import zlib

from tof.formats import mapscript as M
from tof.formats.mapscript_asm import _msg_bytes, assemble, to_source
from tools import override
from tools.scene import steps as S


class SceneError(ValueError):
    pass


def _crc(b):
    return "%08x" % (zlib.crc32(b) & 0xFFFFFFFF)


def tracks_of(doc):
    out = dict(doc.get("tracks") or {})
    if doc.get("entry"):
        out[doc["entry"]] = doc.get("steps", [])
    return out


def compile_source(doc, data):
    """(source text, names of the replaced regions) for `data`, the user's original script file."""
    base = doc.get("base") or {}
    if base.get("size") != len(data) or base.get("crc") != _crc(data):
        raise SceneError("the scene was extracted from a script file of %s bytes crc %s; this disc's file is %d "
                         "bytes crc %s (another disc or region)" % (base.get("size"), base.get("crc"), len(data),
                                                                    _crc(data)))
    want = tracks_of(doc)
    text, _stats = to_source(data)
    items = S.split_regions(text)
    done = []
    for k, it in enumerate(items):
        if it[0] != "handler":
            continue
        key = S.region_key(it[1])[0]
        if key in want:
            items[k] = ("handler", it[1], S.lines_from_steps(want[key]))
            done.append(key)
    text = S.join_regions(items)
    if doc.get("entities_add") or doc.get("messages"):
        text, added = _add(doc, text, want, set(done), data)
        done += added
    missing = sorted(set(want) - set(done))
    if missing:
        raise SceneError("tracks with no handler region in the base file and no added entity event: %s"
                         % ", ".join(missing))
    return text, done


_REF = re.compile(r"E(\d+)\.(\d+)\Z")
_MSGREF = re.compile(r"\bx1([56]) (\d+) ([A-Za-z_]\w*)\b")


def _zero(n):
    return [".zero %d" % n] if n else []


def _label(key):
    return "hadd_" + key.replace(".", "_")


def _add(doc, text, want, done, data):
    """Apply `entities_add` and `messages` to the source text -> (text, track keys that became new regions)."""
    base = M.parse(data)
    base_n = base.n
    lines = text.split("\n")
    slots_of = {}                                   # record label -> handler slot labels
    cur = None
    for ln in lines:
        if ln.endswith(":") and not ln.startswith(" "):
            cur = ln[:-1]
        elif ln.startswith(".record") and cur:
            slots_of[cur] = ln.split("->", 1)[1].split()
    added, records, new_regions = [], [], []
    for i, ent in enumerate(doc.get("entities_add") or []):
        idx = base_n + i
        events = {int(k): v for k, v in (ent.get("events") or {}).items()}
        nslots = ent.get("slots", max([8] + [k + 1 for k in events]))
        if any(k < 0 or k >= nslots for k in events):
            raise SceneError("added entity E%d: event slot out of 0..%d" % (idx, nslots - 1))
        slots = ["0"] * nslots
        for k, ref in sorted(events.items()):
            m = _REF.match(str(ref))
            if not m:
                raise SceneError("added entity E%d event %d: %r is not a handler key like E13.0" % (idx, k, ref))
            e, s = int(m.group(1)), int(m.group(2))
            if ref in want and ref not in done:
                if ref != "E%d.%d" % (idx, k):
                    raise SceneError("added entity E%d event %d: new track %s must be keyed E%d.%d"
                                     % (idx, k, ref, idx, k))
                slots[k] = _label(ref)
                new_regions += ["; added handler %s" % ref, _label(ref) + ":"] + S.lines_from_steps(want[ref])
                added.append(ref)
            elif e < base_n and s < len(slots_of.get("r%d" % e, [])) and slots_of["r%d" % e][s] != "0":
                slots[k] = slots_of["r%d" % e][s]
            else:
                raise SceneError("added entity E%d event %d: %s is neither a base handler nor a new track"
                                 % (idx, k, ref))
        words = ["%08x" % (w & 0xFFFFFFFF) for w in ent.get("fields", [])]
        records += ["r%d:" % idx, " ".join([".record"] + words + ["->"] + slots)]
    n_add = len(records) // 2
    msgs, msg_len = [], {}
    for lab, val in (doc.get("messages") or {}).items():
        tail = isinstance(val, dict)
        body = val["tail"] if tail else val
        msgs += ["%s:" % lab, '%s "%s"' % (".tail" if tail else ".msg", body)]
        msg_len[lab] = len(_msg_bytes(body, 0)) + (0 if tail else 1)
    for ref in added:
        for ln in S.lines_from_steps(want[ref]):
            for m in _MSGREF.finditer(ln):
                if m.group(3) in msg_len and int(m.group(2)) != msg_len[m.group(3)]:
                    raise SceneError("%s: x1%s length %s for message %s, which encodes to %d bytes"
                                     % (ref, m.group(1), m.group(2), m.group(3), msg_len[m.group(3)]))

    def build(pad_code, pad_pool):
        out = []
        for ln in lines:
            if ln.startswith(".script entities="):
                ln = re.sub(r"entities=\d+", "entities=%d" % (base_n + n_add), ln)
            elif ln.startswith(".table ") and n_add:
                ln = ln.replace(" text ", " %s text " % " ".join("r%d" % (base_n + j) for j in range(n_add)), 1)
            if ln == "text:":
                out += new_regions + _zero(pad_code)
            if ln == "zeros:":
                out += msgs + _zero(pad_pool)
            out.append(ln)
            if ln.startswith(".record") and out[-2] == "r%d:" % (base_n - 1):
                out += records
        return "\n".join(out)

    # Pad so the text pool, then the zeros table, keep the base file's alignment mod 4.
    pad_code = (base.text_off - M.parse(assemble(build(0, 0))).text_off) % 4
    pad_pool = (base.zeros_off - M.parse(assemble(build(pad_code, 0))).zeros_off) % 4
    return build(pad_code, pad_pool), added


def load_base(doc, disc):
    """(script bytes, archive index) of the document's base file on `disc`."""
    mi = M.MapIndex(disc)
    rel = doc["base"]["s5"]
    return bytes(mi.read(5, rel)), mi.by[(5, rel)]["index"]


def build(doc, disc):
    """-> (compiled script bytes, recipe text, original script bytes)."""
    data, index = load_base(doc, disc)
    src, _done = compile_source(doc, data)
    out = assemble(src)
    toc = override.read_original(disc, index)
    if toc[:len(data)] != data:
        raise SceneError("archive file %d does not start with the script file read through the map table" % index)
    recipe = "tofovr 1\n# scene %s, map %s\n" % (doc.get("title", "?"), doc.get("map", "?")) \
        + override.make_recipe(index, toc, out + toc[len(data):])
    return out, recipe, data


def main(argv=None):
    ap = argparse.ArgumentParser(prog="tools.scene.compile", description=__doc__.split("\n")[0])
    ap.add_argument("scene")
    ap.add_argument("--disc")
    ap.add_argument("-o", "--out")
    ap.add_argument("--recipe")
    a = ap.parse_args(argv)
    with open(a.scene, encoding="utf-8") as f:
        doc = json.load(f)
    try:
        out, recipe, data = build(doc, M.disc_path(a.disc))
    except (SceneError, M.ScriptError) as e:
        print("compile: %s" % e, file=sys.stderr)
        return 1
    if a.out:
        with open(a.out, "wb") as f:
            f.write(out)
    if a.recipe:
        with open(a.recipe, "w", encoding="utf-8", newline="\n") as f:
            f.write(recipe)
    st = override.stats(recipe)[0]
    print("map %s: %d bytes (original %d, %s), recipe: %d copies (%d bytes), %d puts (%d bytes)"
          % (doc.get("map"), len(out), len(data), "identical" if out == data else "changed", st[1], st[2], st[3],
             st[4]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
