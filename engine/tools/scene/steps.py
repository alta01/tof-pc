"""Scene steps <-> map-script source lines (plan 010 S0/S1).

A track is the source text of one handler region (`tof.formats.mapscript_asm.to_source`): label lines and one
indented line per top-level node. `steps_from_lines` turns it into `tof-scene 0` steps and `lines_from_steps` turns
steps back into lines. A named step (`cut`, `fade`, `wait`, `start`, `face`, `native`) is chosen only when
emitting it gives back exactly the lines it came from; anything else is a `script` step holding the line as is, so
a track always round-trips. Jump targets stay label names (`l02b8`), shared across the file.

Step forms (all JSON):
  {"op": "label", "name": "l02b8"}
  {"op": "wait", "frames": 20}                                  wait N
  {"op": "cut", "look": [x, y, z], "eye": [x, y, z]}             n36[look] then n38[eye]; either may be absent
  {"op": "fade", "mode": m, "colour": [r, g, b], "time": t, "wait": true}   n70[m, r, g, b, t] (+ n74[])
  {"op": "start", "track": "E4.8", "via": "n00"}                 n00[2, E4.8] or n02[2, E4.8]
  {"op": "face", "who": "E6", "angle": a} / {"op": "face", "who": "E6", "toward": "E9"}   nba / n77[.., 0]
  {"op": "native", "id": "n55", "args": [924, -16200], "flags": "!fa2"}   any other native statement
  {"op": "script", "src": "ifnot (n122[] == 3) goto l02b8"}     any other node, as assembler source
Meanings of n70's mode, n00 vs n02 and the n36/n38 roles are recorded in docs/SCRIPTS.md with their evidence;
this module only names the shapes.
"""
import re

_LABEL = re.compile(r"[A-Za-z_]\w*:\Z")
_NATIVE = re.compile(r"(n[0-9a-f]+)(![fx][0-9a-f]+)?\[(.*)\]\Z")
_INT = re.compile(r"-?\d+\Z")
_REF = re.compile(r"E\d+(?:\.\d+)?\Z")
INDENT = "    "


def split_args(s):
    """Top-level comma split of an argument list ('' -> [])."""
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip() or out:
        out.append(cur.strip())
    return out


def _arg(tok):
    return int(tok) if _INT.match(tok) and str(int(tok)) == tok else tok


def is_label(line):
    return bool(_LABEL.match(line))


def parse_native(src):
    """'n55[924, -16200]' -> (id, flags, [args]) or None."""
    m = _NATIVE.match(src)
    if not m:
        return None
    return m.group(1), m.group(2) or "", [_arg(t) for t in split_args(m.group(3))]


def native_src(nid, args, flags=""):
    return "%s%s[%s]" % (nid, flags, ", ".join(str(a) for a in args))


def _ints(args, n):
    return len(args) == n and all(isinstance(a, int) for a in args)


def emit(step):
    """One step -> its source lines (without indent; labels end with ':')."""
    op = step["op"]
    if op == "label":
        return ["%s:" % step["name"]]
    if op == "script":
        return [step["src"]]
    if op == "wait":
        return ["wait %d" % step["frames"]]
    if op == "cut":
        out = []
        if "look" in step:
            out.append(native_src("n36", step["look"]))
        if "eye" in step:
            out.append(native_src("n38", step["eye"]))
        if not out:
            raise ValueError("cut step without look or eye")
        return out
    if op == "fade":
        out = [native_src("n70", [step["mode"]] + list(step["colour"]) + [step["time"]])]
        if step.get("wait"):
            out.append("n74[]")
        return out
    if op == "start":
        return [native_src(step.get("via", "n00"), [2, step["track"]])]
    if op == "face":
        if "toward" in step:
            return [native_src("n77", [step["who"], step["toward"], 0])]
        return [native_src("nba", [step["who"], step["angle"]])]
    if op == "native":
        return [native_src(step["id"], step.get("args", []), step.get("flags", ""))]
    raise ValueError("unknown step op %r" % op)


def _candidates(lines, i):
    """Named-step candidates starting at lines[i], longest first: [(step, line count)]."""
    src = lines[i]
    nxt = lines[i + 1] if i + 1 < len(lines) else None
    out = []
    if src.startswith("wait ") and _INT.match(src[5:]):
        out.append(({"op": "wait", "frames": int(src[5:])}, 1))
    p = parse_native(src)
    if not p:
        return out
    nid, flags, args = p
    q = parse_native(nxt) if nxt is not None else None
    if not flags and nid == "n36" and _ints(args, 3):
        if q and q[0] == "n38" and not q[1] and _ints(q[2], 3):
            out.append(({"op": "cut", "look": args, "eye": q[2]}, 2))
        out.append(({"op": "cut", "look": args}, 1))
    if not flags and nid == "n38" and _ints(args, 3):
        out.append(({"op": "cut", "eye": args}, 1))
    if not flags and nid == "n70" and _ints(args, 5):
        st = {"op": "fade", "mode": args[0], "colour": args[1:4], "time": args[4]}
        if nxt == "n74[]":
            out.append((dict(st, wait=True), 2))
        out.append((st, 1))
    if not flags and nid in ("n00", "n02") and len(args) == 2 and args[0] == 2 and isinstance(args[1], str) \
            and _REF.match(args[1]) and "." in args[1]:
        out.append(({"op": "start", "track": args[1], "via": nid}, 1))
    if not flags and nid == "nba" and len(args) == 2 and isinstance(args[0], str) and _REF.match(args[0]) \
            and isinstance(args[1], int):
        out.append(({"op": "face", "who": args[0], "angle": args[1]}, 1))
    if not flags and nid == "n77" and len(args) == 3 and all(isinstance(a, str) and _REF.match(a) for a in args[:2]) \
            and args[2] == 0:
        out.append(({"op": "face", "who": args[0], "toward": args[1]}, 1))
    st = {"op": "native", "id": nid, "args": args}
    if flags:
        st["flags"] = flags
    out.append((st, 1))
    return out


def steps_from_lines(lines):
    """Region lines (indent stripped; labels end ':') -> steps. Returns (steps, spans): spans[k] is the index of
    the first source line of steps[k]."""
    steps, spans, i = [], [], 0
    while i < len(lines):
        src = lines[i]
        if _LABEL.match(src):
            steps.append({"op": "label", "name": src[:-1]})
            spans.append(i)
            i += 1
            continue
        for st, n in _candidates(lines, i):
            if emit(st) == lines[i:i + n]:
                steps.append(st)
                spans.append(i)
                i += n
                break
        else:
            steps.append({"op": "script", "src": src})
            spans.append(i)
            i += 1
    return steps, spans


def lines_from_steps(steps):
    """Steps -> region source lines, indented as to_source writes them."""
    out = []
    for st in steps:
        for ln in emit(st):
            out.append(ln if _LABEL.match(ln) else INDENT + ln)
    return out


# ---------------------------------------------------------------------------------------------------------
# handler regions in a to_source text

def split_regions(text):
    """to_source text -> list of items: ("text", [lines]) or ("handler", header_line, [body lines]).

    A region is a `; handler A..B E.. ` comment line followed by its body: indented lines, and label lines whose
    next non-label line is indented. It ends before the first other line (the next comment, record, raw bytes,
    or a label that introduces data)."""
    lines = text.split("\n")
    items, buf, i = [], [], 0
    while i < len(lines):
        ln = lines[i]
        if not ln.startswith("; handler "):
            buf.append(ln)
            i += 1
            continue
        if buf:
            items.append(("text", buf))
            buf = []
        body, i = [], i + 1
        while i < len(lines):
            cur = lines[i]
            if cur.startswith(INDENT):
                body.append(cur)
                i += 1
                continue
            if _LABEL.match(cur):
                j = i
                while j < len(lines) and _LABEL.match(lines[j]):
                    j += 1
                if j < len(lines) and lines[j].startswith(INDENT):
                    body.extend(lines[i:j])
                    i = j
                    continue
            break
        items.append(("handler", ln, body))
    if buf:
        items.append(("text", buf))
    return items


def join_regions(items):
    out = []
    for it in items:
        if it[0] == "text":
            out.extend(it[1])
        else:
            out.append(it[1])
            out.extend(it[2])
    return "\n".join(out)


def region_key(header):
    """'; handler 0248..0307 E0.0 E3.1' -> ('E0.0', ['E0.0', 'E3.1'], 0x248, 0x307)."""
    parts = header.split()
    a, b = parts[2].split("..")
    refs = parts[3:]
    return refs[0], refs, int(a, 16), int(b, 16)


def strip(body):
    return [ln[len(INDENT):] if ln.startswith(INDENT) else ln for ln in body]
