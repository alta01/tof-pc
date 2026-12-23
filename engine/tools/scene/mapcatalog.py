"""Map catalog (research/map-catalog): which of the disc's 322 map ids load the same room, how the variants of a room
differ, and which script state routes the player to each variant. Reads the user's own disc; writes metadata only,
under ignored out/ (default out/catalog/maps.json). Findings and method: docs/MAP-CATALOG.md.

  py -3.14 -m tools.scene.mapcatalog build [--disc BIN] [--sheet MAPS.json] [-o OUT] [--threshold 0.18]
  py -3.14 -m tools.scene.mapcatalog show 0x003 [--catalog OUT]     one map's row
  py -3.14 -m tools.scene.mapcatalog rooms [--catalog OUT]          one block per room

Facts the grouping rests on (listing reads of 2026-12-13, out/ghidra/listing.csv):

  scripts loaded   80070e98(map, entry) reads the map table slot (0x8009A8C0 + 4 * map): low 16 bits `first`, top
                   byte k. It loads section 5 files first+1 .. first+k (k capped at 2; map 0 loads 1) as the map's
                   scripts; 800713f0 makes the first one's resource header current (gp+0x7f0). n019 stores its map
                   argument unchanged (80070e6c -> 0x800A7CA0); no table sits between an exit and the load.
  resource header  each script's header table (u32 at 16 + 4 * entity_count): u16 x, u16 nlists (18), u16 total,
                   u16 count[nlists], then 8-byte entries (s16 id, s16 off, s16 nfiles, s16 0). File numbers are
                   section 5 rel indices relative to base = (map table word x & 0xffff) + 1, so a map can borrow
                   another map's files through x. 80071258(code) returns list remap[code] (table 0x800959d0:
                   0,6,5,1,8,7,2,3,4,17,9,...; a code with 0x20 set loses 0x17 first).
  stage            list 5 (code 2). The map loader 8001bd6c -> 8001bc8c calls 8001d5c8(3, list5[0].id) when the
                   list is not empty. One entry, two files: a texture pack (u32 0, u32 image count, image rects)
                   and an LZ-packed model (decoder 0x800483a0). Every stage id has the same bytes wherever it is
                   listed (checked by build), so the stage id names the room geometry exactly.
  other lists      6 (code 1) character bundles, each 8001d5c8(1, id): entry id = character id; 2 area song and
                   14 script songs (docs/AUDIO.md); 4 sound-effect packs; 3 SPU ADPCM samples; 7 and 13
                   standalone animation sections (tof.formats.character_anim layout); 10 extra stages (only 0x1cc
                   and 0x263); 0, 1 and 8 not identified (docs/MAP-CATALOG.md has the checks).
  exits            native n019(map, entry) (docs/SCRIPTS.md). The map argument is a literal or a variable; the
                   variables that route are saved block words (scope 0x60, "C[n]") written elsewhere with a map id.
                   n019 sets the pending map; the script tick 80053f90 loads it (gp+0x6a8 -> 80070e98).
                   `guards` are the conditions around the exit read from the handler's forward jumps
                   (guards_at); an exit through a local lists the values assigned to it as `candidates`.
  two scripts      80070e98 keeps every loaded script (table 0x800a7df0, count gp+0x804); 800710d8 starts each in
                   its own context (80053af8, two slots at 0x800c05e0) and only slot 0 is made active. Node 0x17
                   (interpreter case 0x80054c40) sets gp+0x6c4 and suspends its entity; the next tick calls
                   80056728, which activates the other slot. `switches` counts 0x17 nodes per script.
  story step       C[1] = saved block word +0x04 (docs/SCRIPT-STATE.md); the developers' debug strings call it
                   "sinario".

Rooms (union-find over stages). Scores are Jaccard overlaps of 8-byte shingles sampled every 2 bytes.
  1. Candidate pairs: texture packs overlap >= 0.2 (CANDIDATE). Unrelated places score under 0.05, but rooms of one
     area that share a tileset reach 0.87 (Ghost Temple), so texture overlap alone cannot say "same room".
  2. Same room: the decoded models (tof.formats.character_tex.lz_decode) overlap >= `threshold` (0.18). Re-lights
     score 0.19 to 0.66 (vertex colours differ); different rooms of one area at most 0.137 (2026-12-13, all 168
     candidate pairs, spot-checked on the contact sheets in assets/maps).
  The packed model stream is useless here (0.01 to 0.16 for re-lights). The model's placement records are kept as a
  third score (`placement_overlap`) but not used: most objects sit at the origin with their geometry baked in.
"""
import argparse
import collections
import hashlib
import json
import os
import pathlib
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT))
from tof.formats import mapscript as M  # noqa: E402
from tof.formats.character_tex import lz_decode  # noqa: E402

FORMAT = "tof-map-catalog 0"
DEFAULT_OUT = ROOT / "out" / "catalog" / "maps.json"
NAMES = pathlib.Path(__file__).with_name("map_names.json")
STAGE_LIST, AREA_SONG_LIST, SFX_LIST, CHAR_LIST, SONG_LIST = 5, 2, 4, 6, 14
N_EXIT, N_SETCHAR = 0x19, 0x07
STORY_STEP = "C[1]"
SHINGLE = 8
CANDIDATE = 0.2       # texture-pack overlap that makes a stage pair worth comparing
THRESHOLD = 0.18      # decoded-model overlap at and above which two stages are one room


def sha1(b):
    return hashlib.sha1(b).hexdigest()


def is_state_native(nd, nid):
    return nd.op == 0x06 and nd.vals[1] == nid and (nd.vals[0] & 0xE0) == 0x80


def args_of(nd):
    a = nd.kids[0]
    return list(a.kids) if a.op == 0x0A else [a]


def val(nd):
    """An int for a literal node, else the listing text (a variable such as C[7], or an expression)."""
    return nd.vals[0] if 1 <= nd.op <= 4 else M.node_text(nd)


def loaded_scripts(mid, word, first):
    """Section 5 rel indices of the scripts the game loads for a map (80070e98): files first+1 .. first+k, k the
    slot's top byte capped at 2 (map 0 loads 1). Other script-shaped files in the run are never loaded as this
    map's script: 0x07d's run starts with a copy of 0x06a's second script, and 0x07d loads only first+1."""
    k = 1 if mid == 0 else min(word >> 24, 2)
    return [first + 1 + i for i in range(k)]


def resource_lists(b, words):
    n = struct.unpack_from("<I", b, 4)[0]
    to = struct.unpack_from("<I", b, 16 + 4 * n)[0]
    x, nl, total = struct.unpack_from("<HHH", b, to)
    counts = struct.unpack_from("<%dH" % nl, b, to + 6)
    base = (words[x] & 0xFFFF) + 1
    p, lists = to + 6 + 2 * nl, []
    for c in counts:
        lists.append([dict(zip(("id", "off", "n"), struct.unpack_from("<hhh", b, p + 8 * k))) for k in range(c)])
        p += 8 * c
    for ents in lists:
        for e in ents:
            e["rels"] = [base + e["off"] + j for j in range(max(e["n"], 0))]
    return x, base, total, lists


def is_exit(nd):
    return any(is_state_native(x, N_EXIT) for x in M._walk(nd))


def guards_at(nodes, o):
    """The conditions that hold when top-level node `o` of a handler runs, from its forward jumps: inside
    `if !c goto T` (o before T) c holds; in an else part (the node before T is `goto E`, o in [T, E)) !c holds;
    after `if c { ... n019(..); yield }` !c holds up to the end of the innermost if around it. Loops (backward
    jumps) and node 0x10's own meaning are not modelled: 0x10 conditions are kept with a "(10)" prefix."""
    ends = {n.end: n for n in nodes}
    exit_ends = {n.end for n in nodes if is_exit(n)}
    out = []
    for t in nodes:
        if t.op not in (0x0E, 0x10) or t.off >= o or t.vals[0] <= t.off:
            continue
        target, c = t.vals[0], ("" if t.op == 0x0E else "(10)") + M.node_text(t.kids[0])
        if o < target:
            out.append(c)
            continue
        prev = ends.get(target)
        if prev is not None and prev.op == 0x0C and prev.vals[0] > target and o < prev.vals[0]:
            out.append("!" + c)
        elif prev is not None and prev.op == 0x13 and prev.off in exit_ends:
            lim = min((x.vals[0] for x in nodes if x.op in (0x0E, 0x10) and x.off < t.off < x.vals[0]),
                      default=1 << 30)
            if o < lim:
                out.append("!" + c)
    return out


def local_writes(nodes, var):
    """Values assigned with `=` to `var` in these nodes: ints for literals, else the expression text."""
    vals = {w.kids[0].vals[0] if 1 <= w.kids[0].op <= 4 else M.node_text(w.kids[0])
            for t in nodes for w in M._walk(t)
            if w.op == 0x0B and w.vals[0] == 0 and M.var_name(w.vals[1], w.vals[2]) == var}
    return sorted(vals, key=str)


def scan_script(sc):
    """Exits, literal variable writes, story-step tests and writes, literal character placements, message count,
    and the number of node 0x17 script switches."""
    exits, writes, step_tests, step_sets, placed, msgs, switches = [], [], set(), set(), set(), 0, 0
    for h in sc.handlers():
        ref = "E%d.%d" % h.refs[0] if h.refs else "?"
        for top in h.nodes:
            for nd in M._walk(top):
                if nd.op == 0x15:
                    msgs += 1
                elif nd.op == 0x17:
                    switches += 1
                elif is_state_native(nd, N_EXIT):
                    a = args_of(nd)
                    e = {"handler": ref, "node": nd.off, "target": val(a[0]),
                         "entry": val(a[1]) if len(a) > 1 else None, "guards": guards_at(h.nodes, top.off)}
                    if isinstance(e["target"], str) and e["target"][:2] in ("L[", "S["):
                        # a local target: what this handler assigns to it before the exit; if nothing, what any
                        # handler of the script assigns to it (candidates_from "script": a wider, weaker set)
                        e["candidates"] = local_writes([t2 for t2 in h.nodes if t2.off < top.off], e["target"])
                        e["candidates_from"] = "handler"
                        if not e["candidates"]:
                            e["candidates"] = local_writes([t2 for h2 in sc.handlers() for t2 in h2.nodes], e["target"])
                            e["candidates_from"] = "script"
                    exits.append(e)
                elif is_state_native(nd, N_SETCHAR):
                    a = args_of(nd)
                    if a and 1 <= a[0].op <= 4:
                        placed.add(a[0].vals[0])
                elif nd.op == 0x0B and nd.vals[0] == 0 and 1 <= nd.kids[0].op <= 4:
                    var = M.var_name(nd.vals[1], nd.vals[2])
                    writes.append({"handler": ref, "var": var, "value": nd.kids[0].vals[0]})
                    if var == STORY_STEP:
                        step_sets.add(nd.kids[0].vals[0])
                elif nd.op == 0x07 and len(nd.kids) == 2:
                    left, right = nd.kids
                    for v, o in ((left, right), (right, left)):
                        if v.op == 0x05 and M.var_name(*v.vals) == STORY_STEP and 1 <= o.op <= 4:
                            step_tests.add(o.vals[0])
    return exits, writes, sorted(step_tests), sorted(step_sets), sorted(placed), msgs, switches


def shingles(b):
    return {b[i:i + SHINGLE] for i in range(0, len(b) - SHINGLE, 2)}


def jaccard(x, y):
    return len(x & y) / max(1, len(x | y))


def placements(g):
    """The decoded model's object records (count u16 at +4, 32 bytes each from +0x2c), less byte 0 (a per-file
    index): mesh, rotation, translation at +16, scale 0x1000."""
    n = struct.unpack_from("<H", g, 4)[0]
    return collections.Counter(g[0x2d + 32 * i:0x2c + 32 * i + 32] for i in range(n))


class UF:
    def __init__(self, keys):
        self.p = {k: k for k in keys}

    def find(self, k):
        while self.p[k] != k:
            self.p[k] = self.p[self.p[k]]
            k = self.p[k]
        return k

    def union(self, a, b):
        a, b = self.find(a), self.find(b)
        if a != b:
            self.p[max(a, b)] = min(a, b)


def load_names():
    d = json.loads(NAMES.read_text(encoding="utf-8"))
    return {int(k, 16): v for k, v in d["maps"].items()}


def load_sheet(path):
    if not path:
        return {}
    rows = json.loads(pathlib.Path(path).read_text(encoding="utf-8"))["maps"]
    return {r["id"]: {"class": r.get("class"), "redirect_to": r.get("redirect_to") or [],
                      "final_map": r.get("final_map")} for r in rows}


def build(disc, sheet=None, threshold=THRESHOLD, log=print, index=None, names=None):
    """The catalog document. `index` (a MapIndex, or anything with its maps/run/read/script_files) and `names`
    ({map id: name row}) default to the disc's index and map_names.json; the gates pass synthetic ones."""
    mi = index if index is not None else M.MapIndex(disc)
    words = struct.unpack_from("<%dI" % M.MAP_TABLE_WORDS, mi.read(6, 1))
    names = load_names() if names is None else names
    sheet = load_sheet(sheet)
    maps, stages = [], {}
    for mid in mi.maps():
        first, end = mi.run(mid)
        row = {"id": mid, "hex": "0x%03x" % mid, "kind": words[mid] >> 24, "s5": [first, end - 1], "scripts": []}
        if mid in names:
            row["name"] = dict(names[mid])
        if mid in sheet:
            row["sheet"] = sheet[mid]
        loaded = loaded_scripts(mid, words[mid], first)
        row["stray_scripts"] = [s5 for s5, _b in mi.script_files(mid) if s5 not in loaded]
        for s5 in loaded:
            b = mi.read(5, s5)
            try:
                sc = M.parse(b)
            except M.ScriptError:
                if mid != 0 or len(b) != 16:      # only map 0's 16-byte "DummyFile" slot loads no script
                    raise
                row["scripts"].append({"s5": s5, "sha1": sha1(b), "size": len(b), "not_script": True,
                                       "stage": None, "exits": [], "writes": []})
                continue
            x, base, total, lists = resource_lists(b, words)
            exits, writes, st, ss, placed, msgs, switches = scan_script(sc)
            stage = lists[STAGE_LIST][0] if len(lists) > STAGE_LIST and lists[STAGE_LIST] else None
            if stage:
                sb = [mi.read(5, r) for r in stage["rels"]]
                key = [sha1(f) for f in sb]
                st_row = stages.setdefault(stage["id"], {
                    "id": stage["id"], "rels": stage["rels"], "sha1": key, "sizes": [len(f) for f in sb],
                    "images": struct.unpack_from("<I", sb[0], 4)[0], "maps": []})
                if st_row["sha1"] != key:
                    raise SystemExit("stage %d has two different contents (map %03x)" % (stage["id"], mid))
                if mid not in st_row["maps"]:
                    st_row["maps"].append(mid)
            row["scripts"].append({
                "s5": s5, "sha1": sha1(b), "size": len(b), "entities": sc.n, "messages": msgs, "switches": switches,
                "base_map": x, "stage": stage["id"] if stage else None,
                "area_song": [e["id"] for e in lists[AREA_SONG_LIST]],
                "songs": [e["id"] for e in lists[SONG_LIST]],
                "sfx": [e["rels"][-1] for e in lists[SFX_LIST]],
                "characters": [e["id"] for e in lists[CHAR_LIST]],
                "placed": placed,
                "lists": {str(i): [e["id"] for e in ents] for i, ents in enumerate(lists) if ents},
                "exits": exits, "writes": writes, "step_tests": st, "step_sets": ss})
        maps.append(row)
    log("%d maps, %d stages" % (len(maps), len(stages)))

    # rooms: candidate pairs share texture-pack shingles; a pair is one room when their decoded models also overlap
    feats = {sid: shingles(mi.read(5, s["rels"][0])) for sid, s in stages.items()}
    models = {}

    def model(sid):
        if sid not in models:
            g = lz_decode(mi.read(5, stages[sid]["rels"][1]), 0)[0]
            models[sid] = (shingles(g), placements(g))
        return models[sid]

    ids = sorted(stages)
    uf, links = UF(ids), []
    for i, a in enumerate(ids):
        for b_ in ids[i + 1:]:
            tj = jaccard(feats[a], feats[b_])
            if tj < CANDIDATE:
                continue
            (ga, pa), (gb, pb) = model(a), model(b_)
            gj = jaccard(ga, gb)
            pj = sum((pa & pb).values()) / max(1, sum((pa | pb).values()))
            same = gj >= threshold
            links.append({"stages": [a, b_], "texture_jaccard": round(tj, 3), "model_jaccard": round(gj, 3),
                          "placement_overlap": round(pj, 3), "same_room": same})
            if same:
                uf.union(a, b_)
    by_room = collections.defaultdict(list)
    for sid in ids:
        by_room[uf.find(sid)].append(sid)

    # routing variables: the variables n019 jumps through, and every literal written to them (with the map and
    # the story steps set in the same handler)
    route_vars = collections.Counter()
    for r in maps:
        for s in r["scripts"]:
            for e in s["exits"]:
                if isinstance(e["target"], str) and e["target"][:2] in ("C[", "G[", "S[", "L["):
                    route_vars[e["target"]] += 1
    routing = {}
    for v in route_vars:
        vals = collections.defaultdict(list)
        for r in maps:
            for s in r["scripts"]:
                by_h = collections.defaultdict(list)
                for w in s["writes"]:
                    by_h[w["handler"]].append(w)
                for ref, ws in by_h.items():
                    steps = sorted({w["value"] for w in ws if w["var"] == STORY_STEP})
                    for w in ws:
                        if w["var"] == v:
                            vals[w["value"]].append({"map": r["id"], "handler": ref, "steps_set": steps})
        routing[v] = {"saved": v.startswith("C["), "exits_through": route_vars[v],
                      "values": {str(k): w for k, w in sorted(vals.items())}}

    # entrances: who jumps to each map with a literal target
    entered_from = collections.defaultdict(list)
    for r in maps:
        for s in r["scripts"]:
            for e in s["exits"]:
                if isinstance(e["target"], int):
                    entered_from[e["target"]].append({"from": r["id"], "entry": e["entry"], "handler": e["handler"]})
                for c in e.get("candidates", []):
                    if isinstance(c, int):
                        entered_from[c].append({"from": r["id"], "entry": e["entry"], "handler": e["handler"],
                                                "through": e["target"]})
    stage_room = {sid: "r%03d" % uf.find(sid) for sid in ids}
    for r in maps:
        r["entered_from"] = entered_from.get(r["id"], [])
        r["routed_by"] = sorted(v for v, info in routing.items() if info["saved"] and str(r["id"]) in info["values"])
        st = [s["stage"] for s in r["scripts"] if s.get("stage") is not None]
        r["stage"] = st[0] if st else None          # the first loaded script's header is the map's
        r["room"] = stage_room[st[0]] if st else None
        r["other_stages"] = st[1:]
    rooms = []
    for root, sids in sorted(by_room.items()):
        rid = "r%03d" % root
        rooms.append({"room": rid, "stages": sids, "maps": [r["id"] for r in maps if r["room"] == rid]})
    return {"format": FORMAT, "tool": "tools.scene.mapcatalog", "disc": os.path.basename(disc or ""),
            "candidate": CANDIDATE, "threshold": threshold, "maps": maps, "stages": [stages[s] for s in ids],
            "stage_links": links, "rooms": rooms, "routing": routing}


def cmd_build(a):
    disc = M.disc_path(a.disc)
    doc = build(disc, a.sheet, a.threshold)
    out = pathlib.Path(a.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8")
    multi = [r for r in doc["rooms"] if len(r["maps"]) > 1]
    print("wrote %s: %d maps, %d stages, %d rooms (%d with more than one map), %d routing variables"
          % (out, len(doc["maps"]), len(doc["stages"]), len(doc["rooms"]), len(multi), len(doc["routing"])))
    return 0


def label(r):
    n = r.get("name")
    return "%s (%s)" % (n["area"], n["place"]) if n else "-"


def cmd_rooms(a):
    doc = json.loads(pathlib.Path(a.catalog).read_text(encoding="utf-8"))
    by = {r["id"]: r for r in doc["maps"]}
    for room in doc["rooms"]:
        print("%s stages %s" % (room["room"], room["stages"]))
        for m in room["maps"]:
            print("   0x%03x  %s" % (m, label(by[m])))
    print("no stage: " + ", ".join("0x%03x" % r["id"] for r in doc["maps"] if r["room"] is None))
    return 0


def cmd_show(a):
    doc = json.loads(pathlib.Path(a.catalog).read_text(encoding="utf-8"))
    mid = int(a.map, 16)
    print(json.dumps(next(r for r in doc["maps"] if r["id"] == mid), indent=1))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m tools.scene.mapcatalog", description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("--disc")
    b.add_argument("--sheet", help="a studio sheets/maps.json, to carry each map's warp class and redirects")
    b.add_argument("-o", "--output", default=str(DEFAULT_OUT))
    b.add_argument("--threshold", type=float, default=THRESHOLD)
    b.set_defaults(fn=cmd_build)
    for name, fn in (("rooms", cmd_rooms), ("show", cmd_show)):
        p = sub.add_parser(name)
        if name == "show":
            p.add_argument("map")
        p.add_argument("--catalog", default=str(DEFAULT_OUT))
        p.set_defaults(fn=fn)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
