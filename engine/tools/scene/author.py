"""Authored scenes (plan 010 D10, first used by M-001): an editor-level `tof-scene 0` document with `"kind": "authored"` -> a patched
map script file and a `tofovr 1` recipe.

  py -3.14 -m tools.scene.author AUTHORED.json [--disc BIN] [-o OUT.bin] [--recipe OUT.tofovr] [--doc OUT.scene.json]

An authored document never holds `base`, `tracks` or game bytes. It names a map and describes new actors and what
they say; this module extracts the map's own script from the user's disc, applies the actors, and hands the
resulting full document to tools/scene/compile.py.

  {"format": "tof-scene 0", "kind": "authored", "map": "0x6c", "title": "...",
   "actors": {"wait_purrel": {"like": "E13", "place": [300, 290, -5000], "palette": {"hue": 220}}},
   "on_talk": {"wait_purrel": [ ...ops... ]}}

Actors, in document order, become entities E<N>, E<N+1>, ... (N = the base entity count).
- `like` En: the new record has as many slots as En's; every non-zero slot shares En's handler, except slot 4
  (talk), which is a new track built from `on_talk[actor]` (shared when the actor has no on_talk).
- Mirroring: after each base `native` step whose first argument is En, the same step for the new actor follows,
  for n06/n0a/n3d/n0b/n05 with that single argument, n68 [En,0,0,0], n69 [En,0], and n68 [En,x,y,z] with a
  non-zero position (the new actor gets `place`, default that base position). More than one distinct non-zero
  placement of En in the base is an error (ambiguous). Nothing else is mirrored.
- `palette` {hue 0-359} becomes a recipe line `palette <map> <entity> hue <n>` (tools/override.py); script bytes
  are unchanged.
- on_talk track = TALK_PREAMBLE + the compiled ops + TALK_EPILOGUE.

Ops (`say` and `choice` add messages, in order of first appearance):
  {"op": "say", "text": "\\"Line one|line two\\""}       `"` -> {52}, `|` -> {0d}; other {xx} pass through
  {"op": "choice", "var": "S[9]", "options": [{"text": "No", "steps": []}, {"text": "Yes", "steps": [...]}]}
        2..4 options; var is [LSGC][n] and, for S, must not occur in the base map's source
  {"op": "set", "var": "G[28]", "value": 28}
  {"op": "fade", "dir": "out"|"in", "time": 16}          n70[0|2, 255, 255, 255, time] then n74[]
  {"op": "reload"}  /  {"op": "map", "id": 108, "entry": 0}   n19[id, entry] then yield
"""
import argparse
import copy
import json
import math
import re
import sys

from tof.formats import mapscript as M
from tof.formats.mapscript_asm import _msg_bytes, to_source
from tools import override
from tools.scene import compile as C
from tools.scene import extract as X

# Copied from the Purrel talk handler (E13.4 at 0x1d48): stop, control off, face each other. Not individually verified.
TALK_PREAMBLE = ["n79[]", "n1e[0]", "n04[]", "n61[E65533, 0]", "nbb[E2, self, 0]", "wait 1", "n77[self, E65533, 0]"]
TALK_EPILOGUE = ["n03[]", "n78[]", "x1f"]

_VAR = re.compile(r"[LSGC]\[\d+\]\Z")
_ESC = re.compile(r"\{[^}]*\}")
_LIKE = re.compile(r"E(\d+)\Z")
MIRROR_IDS = ("n06", "n0a", "n3d", "n0b", "n05")


class AuthorError(C.SceneError):
    pass


def _script(lines):
    return [{"op": "label", "name": ln[:-1]} if ln.endswith(":") else {"op": "script", "src": ln} for ln in lines]


def _chars(line):
    return len(_ESC.sub("x", line))


def _encode(text):
    return text.replace('"', "{52}").replace("|", "{0d}")


class _Talk:
    """Emits the lines of one actor's talk track and collects its messages."""

    def __init__(self, actor, messages, base_text, map_id):
        self.actor, self.messages, self.base_text, self.map_id = actor, messages, base_text, map_id
        self.n = 0

    def _label(self, kind):
        self.n += 1
        return "%s_%s%d" % (self.actor, kind, self.n)

    def lines(self, ops):
        out = []
        for op in ops:
            k = op.get("op")
            if k == "say":
                out += self._say(op)
            elif k == "choice":
                out += self._choice(op)
            elif k == "set":
                if not _VAR.match(str(op.get("var"))) or not isinstance(op.get("value"), int):
                    raise AuthorError("set: bad var/value %r" % (op,))
                out.append("%s = %d" % (op["var"], op["value"]))
            elif k == "fade":
                if op.get("dir") not in ("out", "in") or not isinstance(op.get("time"), int):
                    raise AuthorError("fade: bad dir/time %r" % (op,))
                out += ["n70[%d, 255, 255, 255, %d]" % (0 if op["dir"] == "out" else 2, op["time"]), "n74[]"]
            elif k == "reload":
                out += ["n19[%d, 0]" % self.map_id, "yield"]
            elif k == "map":
                out += ["n19[%d, %d]" % (op["id"], op["entry"]), "yield"]
            else:
                raise AuthorError("unknown op %r" % (op,))
        return out

    def _add(self, text, tail=False):
        lab = self._label("m")
        self.messages[lab] = {"tail": text} if tail else text
        return lab

    def _say(self, op):
        body = _encode(op["text"])
        lines = body.split("{0d}")
        width = math.ceil(max(_chars(ln) for ln in lines) / 2)
        lab = self._add(body)
        length = len(_msg_bytes(body, 0)) + 1
        return ["n13[1, %d, %d, 2, 1]" % (width, len(lines)), "x15 %d %s 0" % (length, lab), "n0f[0, -64]", "n0e[]"]

    def _choice(self, op):
        var, opts = op.get("var"), op.get("options") or []
        if not _VAR.match(str(var)):
            raise AuthorError("choice: bad var %r" % (var,))
        if var.startswith("S[") and re.search(re.escape(var), self.base_text):
            raise AuthorError("choice: %s is used in the base map's script" % var)
        if not 2 <= len(opts) <= 4:
            raise AuthorError("choice: %d options, need 2..4" % len(opts))
        width = math.ceil(max(2 + _chars(o["text"]) for o in opts) / 2)
        body = "{0d}".join("  " + o["text"] for o in opts) + "{08}{05}"
        lab = self._add(body, tail=True)
        out = ["%s = 0" % var, "n13[1, %d, %d, 2, 1]" % (width, len(opts)),
               "x16 %d %s [0, &%s, 1, 2, 1]" % (len(_msg_bytes(body, 0)), lab, var), "n0f[0, -64]", "n0e[]"]
        for i, o in enumerate(opts, 1):
            if o.get("steps"):
                lbl = self._label("c")
                out += ["ifnot (%s == %d) goto %s" % (var, i, lbl)] + self.lines(o["steps"]) + [lbl + ":"]
        return out


def _mirror(steps, like, new, place):
    res = []
    for st in steps:
        res.append(st)
        a = st.get("args") or []
        if st.get("op") != "native" or not a or a[0] != like:
            continue
        nid = st["id"]
        if nid in MIRROR_IDS and len(a) == 1 or nid == "n68" and a == [like, 0, 0, 0] or nid == "n69" and a == [like, 0]:
            new_args = [new] + a[1:]
        elif nid == "n68" and len(a) == 4 and all(isinstance(v, int) for v in a[1:]):
            new_args = [new] + list(place)
        else:
            continue
        res.append(dict(copy.deepcopy(st), args=new_args))
    return res


def _placements(doc, like):
    found = set()
    for steps in [doc.get("steps", [])] + list(doc.get("tracks", {}).values()):
        for st in steps:
            a = st.get("args") or []
            if st.get("op") == "native" and st["id"] == "n68" and len(a) == 4 and a[0] == like \
                    and any(a[1:]) and all(isinstance(v, int) for v in a[1:]):
                found.add(tuple(a[1:]))
    return sorted(found)


def build(authored, disc):
    """-> (compiled document, script bytes, recipe text)."""
    if authored.get("format") != "tof-scene 0" or authored.get("kind") != "authored":
        raise AuthorError('not an authored scene: need "format": "tof-scene 0", "kind": "authored"')
    for bad in ("base", "tracks", "steps"):
        if bad in authored:
            raise AuthorError("an authored scene must not carry %r" % bad)
    map_id = int(str(authored["map"]), 0)
    mi = M.MapIndex(disc)
    rel, data = M.map_script_file(mi, map_id)
    data = bytes(data)
    doc, report, ok = X.build(data, map_id, rel, mi.by[(5, rel)]["index"])
    if not ok:
        raise AuthorError("base map %#x does not extract: %s" % (map_id, "; ".join(report)))
    sc = M.parse(data)
    base_text = to_source(data)[0]
    doc["map"] = authored["map"]
    doc["title"] = authored.get("title", doc.get("title", "?"))
    entities, messages = [], {}
    palettes = add_actors(doc, sc, base_text, map_id, authored.get("actors", {}), authored.get("on_talk") or {},
                          entities, messages)
    if entities:
        doc["entities_add"] = entities
    if messages:
        doc["messages"] = messages
    out, recipe, _orig = C.build(doc, disc)
    return doc, out, with_palettes(recipe, palettes)


def with_palettes(recipe, palettes):
    """The recipe with its `palette` lines before the first `file` line (checked by parsing)."""
    if palettes:
        head, sep, rest = recipe.partition("\nfile ")
        recipe = head + "\n" + "\n".join(palettes) + sep + rest
        override.parse_recipe(recipe)
    return recipe


def add_actors(doc, sc, base_text, map_id, actors, on_talk, entities, messages, prefix="", labels=None):
    """Add `actors` (with their `on_talk`) to the extracted document `doc` of the parsed base file `sc`.

    New entities are numbered after the base's and after any already in `entities` (composition adds several
    projects' actors in turn); their records are appended to `entities`, their messages to `messages`. `prefix` is
    put before every new label and message name (plan 011 D13: project-local names cannot clash). Returns the
    recipe palette lines."""
    doc.setdefault("tracks", {})
    palettes, labels = [], set() if labels is None else labels
    for name, actor in actors.items():
        idx = sc.n + len(entities)
        new = "E%d" % idx
        m = _LIKE.match(actor.get("like", ""))
        if not m or int(m.group(1)) >= sc.n:
            raise AuthorError("actor %s: like %r is not a base entity" % (name, actor.get("like")))
        like, slots = actor["like"], sc.entities[int(m.group(1))].handlers
        places = _placements(doc, like)
        if len(places) > 1:
            raise AuthorError("actor %s: %s has several base placements %s; ambiguous" % (name, like, places))
        place = actor.get("place") or (list(places[0]) if places else [0, 0, 0])
        doc["steps"] = _mirror(doc["steps"], like, new, place)
        for key in list(doc["tracks"]):
            doc["tracks"][key] = _mirror(doc["tracks"][key], like, new, place)
        events = {str(k): "%s.%d" % (like, k) for k, h in enumerate(slots) if h}
        talk = on_talk.get(name)
        if talk is not None:
            t = _Talk(prefix + name, messages, base_text, map_id)
            lines = TALK_PREAMBLE + t.lines(talk) + TALK_EPILOGUE
            doc["tracks"]["%s.4" % new] = _script(lines)
            events["4"] = "%s.4" % new
            for ln in lines:
                if ln.endswith(":"):
                    if ln in labels:
                        raise AuthorError("duplicate label %s" % ln)
                    labels.add(ln)
        entities.append({"fields": [], "slots": len(slots), "events": events})
        if "palette" in actor:
            hue = actor["palette"].get("hue")
            if not isinstance(hue, int) or not 0 <= hue <= 359:
                raise AuthorError("actor %s: palette hue %r out of 0..359" % (name, hue))
            palettes.append("palette 0x%x %d hue %d" % (map_id, idx, hue))
    return palettes


def main(argv=None):
    ap = argparse.ArgumentParser(prog="tools.scene.author", description=__doc__.split("\n")[0])
    ap.add_argument("authored")
    ap.add_argument("--disc")
    ap.add_argument("-o", "--out")
    ap.add_argument("--recipe")
    ap.add_argument("--doc")
    a = ap.parse_args(argv)
    with open(a.authored, encoding="utf-8") as f:
        authored = json.load(f)
    try:
        doc, out, recipe = build(authored, M.disc_path(a.disc))
    except (C.SceneError, M.ScriptError) as e:
        print("author: %s" % e, file=sys.stderr)
        return 1
    if a.out:
        with open(a.out, "wb") as f:
            f.write(out)
    if a.recipe:
        with open(a.recipe, "w", encoding="utf-8", newline="\n") as f:
            f.write(recipe)
    if a.doc:
        with open(a.doc, "w", encoding="utf-8", newline="\n") as f:
            json.dump(doc, f, indent=1)
    st = override.stats(recipe)[0]
    print("map %s: %d bytes, recipe: %d copies (%d bytes), %d puts (%d bytes), %d palette rules"
          % (doc.get("map"), len(out), st[1], st[2], st[3], st[4], len(override.palette_rules(recipe))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
