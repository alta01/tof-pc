"""Recorded scene from the user's disc (plan 010 S0): a map's event script as a `tof-scene 0` document.

  py -3.14 -m tools.scene.extract --map 0x113 [--disc BIN] [--s5 N] [--trace NTRACE] -o OUT.scene.json

Every handler region of the map's script file becomes a track of steps (tools/scene/steps.py), so the document
holds the whole script logic and compiles back to the same bytes (tools/scene/compile.py). It is generated on the
user's machine from their own disc and kept under ignored out/: numbers, native ids and labels only, never text
from the text pool (0x15/0x16 message nodes stay `script` steps that point at pool labels).

With --trace (a native-call trace: `frame map ctx id flags ra w0..w7`, w1 the address of the native node, args
from w4, argc = flags & 0x1f, at most 4 logged, a call identical to the previous one from the same context not
logged), each step that a traced call landed on gets `game: {at, calls}`: the first video frame and the number of
logged calls. The script's RAM base is fitted from the calls (the most common address minus node offset), and the
checks printed at the end are S0's oracle:
  - unknown nodes 0, every region round-trips through steps, one indented line per decoded node;
  - every traced call lands on a native node of the same id; every traced n38/n36 lands on a `cut` step with that
    eye/look and the same arguments.
Exit status 1 if a check fails.
"""
import argparse
import collections
import json
import sys
import zlib

from tof.formats import mapscript as M
from tof.formats.mapscript_asm import to_source
from tools.scene import steps as S


def read_trace(path, map_hex):
    """[(frame, ctx, id, node address, args)] of the calls on one map (map_hex like '113')."""
    out = []
    with open(path) as f:
        for line in f:
            if line.startswith("#"):
                continue
            p = line.split()
            if p[1] != map_hex:
                continue
            argc = int(p[4], 16) & 0x1F
            w = [int(x, 16) for x in p[6:14]]
            args = [x - (1 << 32) if x >= 1 << 31 else x for x in w[4:4 + min(argc, 4)]]
            out.append((int(p[0]), p[2], int(p[3], 16), w[1], args))
    return out


def native_nodes(sc):
    """{node offset: (native id, node)} for every native node, nested ones included."""
    out = {}
    for h in sc.handlers():
        for nd in h.nodes:
            for x in M._walk(nd):
                if x.op == 0x06:
                    out[x.off] = (x.vals[1], x)
    return out


def fit_base(calls, nat):
    by_id = collections.defaultdict(list)
    for off, (nid, _) in nat.items():
        by_id[nid].append(off)
    votes = collections.Counter()
    for _f, _c, nid, w2, _a in calls:
        for off in by_id.get(nid, ()):
            votes[w2 - off] += 1
    return votes.most_common(1)[0][0] if votes else None


def build(data, map_id, rel, index, calls=None):
    """-> (doc, report lines, ok)."""
    sc = M.parse(data)
    text, _stats = to_source(data)
    items = S.split_regions(text)
    hs = {h.start: h for h in sc.handlers()}
    report, ok = [], True

    def fail(msg):
        nonlocal ok
        ok = False
        report.append("FAIL " + msg)

    if sc.unknown_nodes():
        fail("%d unknown nodes" % sc.unknown_nodes())

    # node offset of each step: indented lines of a region are its handler's top-level nodes, in order
    tracks, step_off = collections.OrderedDict(), {}
    for it in items:
        if it[0] != "handler":
            continue
        key, _refs, start, _end = S.region_key(it[1])
        body = S.strip(it[2])
        st, spans = S.steps_from_lines(body)
        if S.lines_from_steps(st) != it[2]:
            fail("region %s does not round-trip" % key)
        node_lines = [k for k, ln in enumerate(body) if not S.is_label(ln)]
        nodes = hs[start].nodes
        if len(node_lines) != len(nodes):
            fail("region %s: %d node lines, %d decoded nodes" % (key, len(node_lines), len(nodes)))
            continue
        line_node = dict(zip(node_lines, nodes))
        for k, s in enumerate(st):
            if s["op"] == "label":
                continue
            first = spans[k]
            last = spans[k + 1] if k + 1 < len(st) else len(body)
            for ln in range(first, last):
                nd = line_node.get(ln)
                if nd is not None:
                    for x in M._walk(nd):
                        step_off[x.off] = (key, k)
        tracks[key] = st

    if calls:
        nat = native_nodes(sc)
        base = fit_base(calls, nat)
        miss = wrong = 0
        hits = collections.defaultdict(list)
        cam = collections.Counter()
        for frame, _ctx, nid, w2, args in calls:
            off = w2 - base
            if off not in nat:
                miss += 1
                continue
            if nat[off][0] != nid:
                wrong += 1
                continue
            loc = step_off.get(off)
            if loc is None:
                miss += 1
                continue
            hits[loc].append(frame)
            if nid in (0x36, 0x38):
                key, k = loc
                s = tracks[key][k]
                field = "eye" if nid == 0x38 else "look"
                if s["op"] != "cut" or field not in s:
                    fail("n%02x at %d (offset %04x) is not on a cut %s step" % (nid, frame, off, field))
                elif s[field][:len(args)] != args:
                    fail("n%02x at %d: traced %s, step %s" % (nid, frame, args, s[field]))
                else:
                    cam[field] += 1
        report.append("trace: %d calls, base %08x, %d off-node, %d wrong id; camera calls on cut steps: eye %d, "
                      "look %d" % (len(calls), base & 0xFFFFFFFF, miss, wrong, cam["eye"], cam["look"]))
        if miss or wrong:
            fail("%d traced calls do not land on a native node of the same id" % (miss + wrong))
        for (key, k), frames in hits.items():
            tracks[key][k]["game"] = {"at": min(frames), "calls": len(frames)}

    keys = list(tracks)
    entry = keys[0] if keys else None
    ops = collections.Counter(s["op"] for st in tracks.values() for s in st)
    report.insert(0, "map %#x: s5 %d (archive file %d), %d bytes, %d tracks, steps %s"
                  % (map_id, rel, index, len(data), len(tracks), dict(sorted(ops.items()))))
    doc = collections.OrderedDict([
        ("format", "tof-scene 0"),
        ("title", "Map %#x (recorded from your disc)" % map_id),
        ("map", "%#x" % map_id),
        ("hook", None),
        ("readonly", False),
        ("source", "extracted from the user's disc by tools/scene/extract.py; timing from a native-call trace"
         if calls else "extracted from the user's disc by tools/scene/extract.py"),
        ("base", {"s5": rel, "file": index, "size": len(data), "crc": "%08x" % (zlib.crc32(data) & 0xFFFFFFFF)}),
        ("entry", entry),
        ("steps", tracks.pop(entry) if entry else []),
        ("tracks", tracks),
    ])
    return doc, report, ok


def load(disc, map_id, s5=None):
    """(data, s5 rel, archive index) of a map's script file on the disc."""
    mi = M.MapIndex(disc)
    rel, data = M.map_script_file(mi, map_id, s5)
    return bytes(data), rel, mi.by[(5, rel)]["index"]


def main(argv=None):
    ap = argparse.ArgumentParser(prog="tools.scene.extract", description=__doc__.split("\n")[0])
    ap.add_argument("--map", required=True, type=lambda s: int(s, 16))
    ap.add_argument("--disc")
    ap.add_argument("--s5", type=int, help="section 5 rel index, when the map has several script files")
    ap.add_argument("--trace")
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args(argv)
    data, rel, index = load(M.disc_path(a.disc), a.map, a.s5)
    calls = read_trace(a.trace, "%x" % a.map) if a.trace else None
    doc, report, ok = build(data, a.map, rel, index, calls)
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, indent=1)
        f.write("\n")
    for ln in report:
        print(ln)
    print("wrote %s" % a.out)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
