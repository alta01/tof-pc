"""Lossless, relocatable source form of a map event-script file, and its assembler.

  py -3.14 -m tof.formats.mapscript --source FILE|--map M [--s5 N] > x.tsrc     file -> source
  py -3.14 -m tof.formats.mapscript --assemble x.tsrc -o out.bin                 source -> file

`to_source(bytes)` then `assemble(text)` reproduces the file byte for byte. Every address (table offset, handler
slot, jump, call, `&addr` pointer, text-pool reference) is a label, so a node inserted anywhere shifts everything
that follows and every reference still reaches the same logical target. Regions whose format is unknown (data
between handlers, the zeros table, the map header, record field words) are kept as raw bytes: they may hold
absolute offsets this tool cannot see, so edits that move them are not covered.

Grammar (one item per line, `;` starts a comment, a label is `name:` on its own line):

  .script entities=N pad=0xHEX      the header: u32 0, u32 N, the offset table, the pad word
  .table L0 L1 ... Ln+2             the N+3 table offsets: N record labels, then text pool, zeros, map header
  .record W.. -> S..                an entity record: field words (hex), then handler slots (a label, or 0)
  .bytes HH HH ...   .zero N        raw bytes
  .msg "text"   .tail "text"        text pool message (adds the 0x02 terminator) / text without a terminator
                                    (the pool's last piece, or the start of a message cut at a referenced offset)
  <expression>                      one top-level node (see below)

Text uses the listing escapes: `{xx}` is the raw pool byte xx, `{03 nn}` a pause; a literal quote is `{52}`.

Expressions (a node tree, every form names its node unambiguously):
  5  -3  5w2        immediate nodes 01..04: a bare number takes the smallest signed width, `wN` forces N bytes
  L[3] S[1] Gb[2] C[4] Lb[0]  variable (scope tag, `b` = 0x10 bit); `vSS[3]` for any other scope byte
  n34[a, b]  n34(e)  native call (node 06); `!fHH` high flag bits when not 0x80, `!xNN` the whole flags byte
  [a, b]            node 0A list              neg(e)  node 09        *e  node 1E        wait e  x17 e
  (a op b)          node 07 with == < > >= <= != or cN, node 08 with rhs + - * / << >> & | ^ % or aN
  V = e   V += e    node 0B (`aN=` for ops without a symbol)     V := &label   node 18
  goto L  call L  ifnot e goto L  ifnot10 e goto L              nodes 0C 0D 0E 10
  &label  &V  x1c V node 1D 1A 1C         self  E3  E3.7        nodes 11 12
  yield  x1f  x20   x15 LEN REF e   x16 LEN REF [a, b, c, d, e]  (REF is a message label or a pool offset)
  bytes HH HH..     node 1B with its trailing NUL;  bytes.nonul  without it
"""
import re
import struct

from tof.formats import mapscript as M
from tof.formats.mapscript import ScriptError, Node

TAGS = {"L": 0x00, "S": 0x20, "G": 0x40, "C": 0x60}
CMP_SYM = {0: "==", 1: "<", 2: ">", 3: ">=", 4: "<=", 5: "!="}
ARITH_SYM = {0: "rhs", 1: "+", 2: "-", 3: "*", 4: "/", 5: "<<", 6: ">>", 7: "&", 8: "|", 9: "^", 10: "%"}
CMP_INV = {v: k for k, v in CMP_SYM.items()}
ARITH_INV = {v: k for k, v in ARITH_SYM.items()}
ASSIGN_INV = {s: k for k, s in ARITH_SYM.items() if k}
ADDR_OPS = (0x0C, 0x0D, 0x0E, 0x10, 0x18, 0x1D)
BYTES_WORDS = ("bytes", "bytes.nonul")


def _canon(v):
    for n in (1, 2, 3):
        if -(1 << (8 * n - 1)) <= v < (1 << (8 * n - 1)):
            return n
    return 4


def _var(scope, idx):
    if scope & 0x0F == 0 and (scope & 0xE0) in M.SCOPE:
        return "%s%s[%d]" % (M.SCOPE[scope & 0xE0], "b" if scope & 0x10 else "", idx)
    return "v%02x[%d]" % (scope, idx)


# ---------------------------------------------------------------------------------------------------------
# message text

def _msg_text(b):
    out, i = [], 0
    while i < len(b):
        c = b[i]
        if c == 0x03 and i + 1 < len(b):
            out.append("{03 %02x}" % b[i + 1])
            i += 2
            continue
        ch = c - 0x30
        out.append(chr(ch) if 0x20 <= ch <= 0x7E and ch not in (0x7B, 0x7D, 0x22) else "{%02x}" % c)
        i += 1
    return "".join(out)


def _msg_bytes(s, line):
    out, i = bytearray(), 0
    while i < len(s):
        c = s[i]
        if c == "{":
            j = s.find("}", i)
            if j < 0:
                raise ScriptError("line %d: unterminated { in message" % line)
            parts = s[i + 1:j].split()
            try:
                vals = [int(p, 16) for p in parts]
                ok = all(len(p) == 2 for p in parts) and (len(vals) == 1 or (len(vals) == 2 and vals[0] == 3))
            except ValueError:
                ok = False
            if not ok:
                raise ScriptError("line %d: bad escape {%s} in message" % (line, s[i + 1:j]))
            out += bytes(vals)
            i = j + 1
            continue
        b = ord(c) + 0x30
        if not 0x50 <= b <= 0xAE or c == "}":
            raise ScriptError("line %d: character %r cannot be a message byte" % (line, c))
        out.append(b)
        i += 1
    return bytes(out)


def _split_pool(pool, cuts=()):
    """[(start, bytes, terminated)]: messages split at each 0x02 (0x03 takes the next byte), a last piece
    without a terminator is kept as is. A message is also cut (the earlier piece unterminated) at each pool
    offset in `cuts` that starts a token, so a reference into its middle can have a label."""
    out, i, start, cur = [], 0, 0, bytearray()
    while i < len(pool):
        if cur and i in cuts:
            out.append((start, bytes(cur), False))
            cur = bytearray()
            start = i
        c = pool[i]
        if c == 0x03 and i + 1 < len(pool):
            cur += pool[i:i + 2]
            i += 2
        elif c == 0x02:
            out.append((start, bytes(cur), True))
            cur = bytearray()
            i += 1
            start = i
        else:
            cur.append(c)
            i += 1
    if cur:
        out.append((start, bytes(cur), False))
    return out


# ---------------------------------------------------------------------------------------------------------
# source generation

class _Ctx:
    def __init__(self, hstarts, msg_starts, stats):
        self.hstarts, self.msg_starts, self.stats = hstarts, msg_starts, stats

    def lab(self, t):
        return ("h%04x" if t in self.hstarts else "l%04x") % t

    def ref(self, off):
        if off in self.msg_starts:
            self.stats["aligned"] += 1
            return "m%04x" % off
        self.stats["unaligned"] += 1
        return str(off)


def _src(nd, cx):
    n, v, k = nd.op, nd.vals, nd.kids
    s = lambda x: _src(x, cx)
    if 1 <= n <= 4:
        return str(v[0]) + ("" if n == _canon(v[0]) else "w%d" % n)
    if n == 0x05:
        return _var(*v)
    if n == 0x06:
        kid = k[0]
        fl = v[0]
        if kid.op == 0x0A and len(kid.kids) < 32 and fl == (fl & 0xE0) | len(kid.kids):
            suf = "" if fl & 0xE0 == 0x80 else "!f%02x" % (fl & 0xE0)
        else:
            suf = "!x%02x" % fl
        return "n%02x%s%s" % (v[1], suf, s(kid) if kid.op == 0x0A else "(" + s(kid) + ")")
    if n in (0x07, 0x08):
        if n == 7:
            sym = CMP_SYM.get(v[0], "c%d" % v[0])
        else:
            sym = ARITH_SYM.get(v[0], "a%d" % v[0])
        return "(%s %s %s)" % (s(k[0]), sym, s(k[1]))
    if n == 0x09:
        return "neg(%s)" % s(k[0])
    if n == 0x0A:
        return "[" + ", ".join(s(a) for a in k) + "]"
    if n == 0x0B:
        op = v[0]
        o = "=" if op == 0 else (ARITH_SYM[op] + "=" if op in ARITH_SYM else "a%d=" % op)
        return "%s %s %s" % (_var(v[1], v[2]), o, s(k[0]))
    if n == 0x0C:
        return "goto " + cx.lab(v[0])
    if n == 0x0D:
        return "call " + cx.lab(v[0])
    if n in (0x0E, 0x10):
        return "%s %s goto %s" % ("ifnot" if n == 0x0E else "ifnot10", s(k[0]), cx.lab(v[0]))
    if n == 0x11:
        return "self" if v[0] == 0xFFFF else "E%d" % v[0]
    if n == 0x12:
        return "E%d.%d" % v
    if n == 0x13:
        return "yield"
    if n == 0x14:
        return "wait " + s(k[0])
    if n == 0x15:
        return "x15 %d %s %s" % (v[0], cx.ref(v[1]), s(k[0]))
    if n == 0x16:
        return "x16 %d %s [%s]" % (v[0], cx.ref(v[1]), ", ".join(s(a) for a in k))
    if n == 0x17:
        return "x17 " + s(k[0])
    if n == 0x18:
        return "%s := &%s" % (_var(v[1], v[2]), cx.lab(v[0]))
    if n == 0x1A:
        return "&" + _var(*v)
    if n == 0x1B:
        nul = nd.end == nd.off + 3 + v[0]
        return "%s %s" % ("bytes" if nul else "bytes.nonul", nd.data.hex(" "))
    if n == 0x1C:
        return "x1c " + _var(*v)
    if n == 0x1D:
        return "&" + cx.lab(v[0])
    if n == 0x1E:
        return "*" + s(k[0])
    if n in (0x1F, 0x20):
        return "x%02x" % n
    raise ScriptError("no source form for node %02x at %04x" % (n, nd.off))


def _raw_lines(b):
    out = []
    for idx, part in enumerate(re.split(rb"(\x00{8,})", bytes(b))):
        if not part:
            continue
        if idx & 1:
            out.append(".zero %d" % len(part))
        else:
            for i in range(0, len(part), 24):
                out.append(".bytes " + part[i:i + 24].hex(" "))
    return out


def to_source(data):
    """Source text of a script file -> (text, stats). stats: x15/x16 references written as labels (aligned) or as
    plain numbers (unaligned: past the pool, or inside a {03 nn} pair), labels, raw bytes. Raises ScriptError if an address operand lands anywhere but a node start or inside a data block."""
    data = bytes(data)
    sc = M.parse(data)
    n, size = sc.n, len(data)
    hs = sc.handlers()
    hstarts = {h.start for h in hs}
    base = sc.offsets[0]
    refs = {x.vals[1] for h in hs for nd in h.nodes for x in M._walk(nd) if x.op in (0x15, 0x16)}
    msgs = _split_pool(sc.pool, refs)
    msg_starts = {m[0] for m in msgs} | {len(sc.pool)}
    stats = {"aligned": 0, "unaligned": 0, "labels": 0, "raw_bytes": 0, "messages": len(msgs)}
    cx = _Ctx(hstarts, msg_starts, stats)

    # intervals covering [base, size)
    ivs, seen = [], set()
    for e in sc.entities:
        if e.off not in seen:
            seen.add(e.off)
            ivs.append((e.off, e.end, "rec", e))
    for h in hs:
        if h.end > h.start:
            ivs.append((h.start, h.end, "code", h))
    for a, b, kind in ((sc.text_off, sc.zeros_off, "pool"), (sc.zeros_off, sc.header_off, "raw"),
                       (sc.header_off, size, "raw")):
        if b > a:
            ivs.append((a, b, kind, None))
    ivs.sort(key=lambda t: (t[0], t[1]))
    full, pos = [], base
    for a, b, kind, pl in ivs:
        if a < pos:
            raise ScriptError("regions overlap at %04x (a %s starts before %04x)" % (a, kind, pos))
        if a > pos:
            full.append((pos, a, "raw", None))
        full.append((a, b, kind, pl))
        pos = b
    if pos < size:
        full.append((pos, size, "raw", None))

    # labels and targets
    targets = set()
    node_starts = {}
    for h in hs:
        for nd in h.nodes:
            node_starts.setdefault(h.start, set()).add(nd.off)
            for x in M._walk(nd):
                if x.op in ADDR_OPS:
                    targets.add(x.vals[0])
    labels = {}

    def add(addr, name):
        lst = labels.setdefault(addr, [])
        if name not in lst:
            lst.append(name)

    for i in range(n):
        add(sc.offsets[i], "r%d" % i)
    add(sc.text_off, "text")
    add(sc.zeros_off, "zeros")
    add(sc.header_off, "maphdr")
    for st in sorted(hstarts):
        add(st, "h%04x" % st)
    for t in sorted(targets):
        if not 0 <= t <= size or t < base:
            raise ScriptError("address operand %04x is outside the file body" % t)
        if t not in hstarts:
            add(t, "l%04x" % t)
    for st in sorted(msg_starts):
        add(sc.text_off + st, "m%04x" % st)
    stats["labels"] = len(labels)

    out = ["; tof mapscript source: %d bytes, %d entities" % (size, n),
           ".script entities=%d pad=0x%x" % (n, sc.pad_word),
           ".table " + " ".join(["r%d" % i for i in range(n)] + ["text", "zeros", "maphdr"])]
    lab_addrs = sorted(labels)

    def emit_labels(a):
        for name in labels.get(a, ()):
            out.append("%s:" % name)

    for a, b, kind, pl in full:
        inner = [x for x in lab_addrs if a < x < b]
        if kind == "rec":
            if inner:
                raise ScriptError("address %04x lands inside the entity record at %04x" % (inner[0], a))
            emit_labels(a)
            out.append(".record %s -> %s" % (" ".join("%08x" % f for f in pl.fields),
                                              " ".join(("h%04x" % s if s else "0") for s in pl.handlers)))
        elif kind == "code":
            ok = node_starts[pl.start]
            bad = [x for x in inner if x not in ok]
            if bad:
                raise ScriptError("address %04x lands inside a node of the handler at %04x (not a node start)"
                                  % (bad[0], pl.start))
            out.append("; handler %04x..%04x %s" % (pl.start, pl.end, " ".join("E%d.%d" % r for r in pl.refs)))
            for nd in pl.nodes:
                emit_labels(nd.off)
                if nd.op == M.UNKNOWN:
                    stats["raw_bytes"] += 1
                    out.append(".bytes %02x" % data[nd.off])
                else:
                    out.append("    " + _src(nd, cx))
        elif kind == "pool":
            pstarts = {sc.text_off + st for st in msg_starts}
            bad = [x for x in inner if x not in pstarts]
            if bad:
                raise ScriptError("address %04x lands inside the text pool, not on a message start" % bad[0])
            for st, mb, term in msgs:
                emit_labels(sc.text_off + st)
                out.append('%s "%s"' % (".msg" if term else ".tail", _msg_text(mb)))
        else:
            cuts = [a] + inner + [b]
            for x, y in zip(cuts, cuts[1:]):
                emit_labels(x)
                stats["raw_bytes"] += y - x
                out.extend(_raw_lines(data[x:y]))
    emit_labels(size)
    return "\n".join(out) + "\n", stats


# ---------------------------------------------------------------------------------------------------------
# assembler: lexer and parser

_TOK = re.compile(r"\s*(?:(\d+(?:w[1-4])?)|([A-Za-z_][\w.]*)|(<<=|>>=|\+=|-=|\*=|/=|&=|\|=|\^=|%=|==|!=|<=|>=|<<|>>|:="
                  r"|[-+*/&|^%<>=!(),\[\]]))")
_HEX2 = re.compile(r"\s+([0-9a-fA-F]{2})(?![\w.])")
_VARTAG = re.compile(r"^(?:([LSGC])(b?)|v([0-9a-f]{2}))$")


def _lex(s, line):
    toks, pos = [], 0
    s = s.rstrip()
    while pos < len(s):
        m = _TOK.match(s, pos)
        if not m:
            raise ScriptError("line %d: cannot read %r" % (line, s[pos:pos + 12]))
        pos = m.end()
        if m.group(1) is not None:
            toks.append(("i", m.group(1)))
        elif m.group(2) is not None:
            w = m.group(2)
            toks.append(("w", w))
            if w in BYTES_WORDS:
                while True:
                    h = _HEX2.match(s, pos)
                    if not h:
                        break
                    toks.append(("h", h.group(1)))
                    pos = h.end()
        else:
            toks.append(("p", m.group(3)))
    return toks


class _Parser:
    def __init__(self, toks, line):
        self.t, self.i, self.line = toks, 0, line

    def err(self, msg):
        raise ScriptError("line %d: %s" % (self.line, msg))

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else (None, None)

    def take(self):
        if self.i >= len(self.t):
            self.err("unexpected end of line")
        self.i += 1
        return self.t[self.i - 1]

    def expect(self, text):
        _k, tx = self.take()
        if tx != text:
            self.err("expected %r, found %r" % (text, tx))

    def word(self, what):
        k, tx = self.take()
        if k != "w":
            self.err("expected %s, found %r" % (what, tx))
        return tx

    def integer(self, hi=None, what="number"):
        k, tx = self.take()
        if k != "i" or "w" in tx:
            self.err("expected a %s, found %r" % (what, tx))
        v = int(tx)
        if hi is not None and not 0 <= v <= hi:
            self.err("%s %d out of range 0..%d" % (what, v, hi))
        return v

    def stmt(self):
        nd = self.primary()
        if self.i != len(self.t):
            self.err("unexpected %r after the expression" % (self.peek()[1],))
        return nd

    def imm(self, tx, neg):
        v = int(tx.split("w")[0])
        w = int(tx.split("w")[1]) if "w" in tx else None
        if neg:
            v = -v
        w = w or _canon(v)
        if not -(1 << (8 * w - 1)) <= v < (1 << (8 * w - 1)):
            self.err("immediate %d does not fit %d byte(s)" % (v, w))
        return Node(w, 0, 0, (v,))

    def var(self, word):
        m = _VARTAG.match(word)
        if not m:
            self.err("expected a variable, found %r" % word)
        scope = int(m.group(3), 16) if m.group(3) else TAGS[m.group(1)] | (0x10 if m.group(2) else 0)
        self.expect("[")
        idx = self.integer(0xFFFF, "variable index")
        self.expect("]")
        return scope, idx

    def is_var_start(self):
        k, tx = self.peek()
        return k == "w" and _VARTAG.match(tx) is not None and self.peek(1)[1] == "["

    def exprlist(self, close):
        kids = []
        if self.peek()[1] == close:
            self.take()
            return kids
        while True:
            kids.append(self.primary())
            _k, tx = self.take()
            if tx == close:
                return kids
            if tx != ",":
                self.err("expected ',' or %r, found %r" % (close, tx))

    def primary(self):
        k, tx = self.take()
        if k == "i":
            return self.imm(tx, False)
        if k == "p":
            if tx == "-":
                k2, t2 = self.take()
                if k2 != "i":
                    self.err("expected a number after '-'")
                return self.imm(t2, True)
            if tx == "(":
                left = self.primary()
                k2, op = self.take()
                if op in CMP_INV:
                    n, ov = 7, CMP_INV[op]
                elif op in ARITH_INV:
                    n, ov = 8, ARITH_INV[op]
                elif k2 == "w" and re.fullmatch(r"[ca]\d+", op):
                    n, ov = (7 if op[0] == "c" else 8), int(op[1:])
                else:
                    self.err("unknown operator %r" % op)
                if ov > 255:
                    self.err("operator number %d out of range" % ov)
                right = self.primary()
                self.expect(")")
                return Node(n, 0, 0, (ov,), (left, right))
            if tx == "[":
                return Node(0x0A, 0, 0, (), tuple(self.exprlist("]")))
            if tx == "*":
                return Node(0x1E, 0, 0, (), (self.primary(),))
            if tx == "&":
                if self.is_var_start():
                    return Node(0x1A, 0, 0, self.var(self.take()[1]))
                return Node(0x1D, 0, 0, (self.word("a label"),))
            self.err("unexpected %r" % tx)
        if k == "h":
            self.err("stray byte %r" % tx)
        w = tx
        if w == "yield":
            return Node(0x13, 0, 0)
        if w == "self":
            return Node(0x11, 0, 0, (0xFFFF,))
        if w in ("x1f", "x20"):
            return Node(int(w[1:], 16), 0, 0)
        if w == "wait":
            return Node(0x14, 0, 0, (), (self.primary(),))
        if w == "x17":
            return Node(0x17, 0, 0, (), (self.primary(),))
        if w == "neg":
            self.expect("(")
            a = self.primary()
            self.expect(")")
            return Node(0x09, 0, 0, (), (a,))
        if w in ("goto", "call"):
            return Node(0x0C if w == "goto" else 0x0D, 0, 0, (self.word("a label"),))
        if w in ("ifnot", "ifnot10"):
            e = self.primary()
            self.expect("goto")
            return Node(0x0E if w == "ifnot" else 0x10, 0, 0, (self.word("a label"),), (e,))
        if w in ("x15", "x16"):
            ln = self.integer(0xFFFF, "length")
            k2, t2 = self.take()
            if k2 == "w":
                ref = t2
            elif k2 == "i" and "w" not in t2 and int(t2) <= 0xFFFF:
                ref = int(t2)
            else:
                self.err("expected a message label or pool offset, found %r" % t2)
            if w == "x15":
                return Node(0x15, 0, 0, (ln, ref), (self.primary(),))
            self.expect("[")
            kids = self.exprlist("]")
            if len(kids) != 5:
                self.err("x16 takes 5 expressions, found %d" % len(kids))
            return Node(0x16, 0, 0, (ln, ref), tuple(kids))
        if w == "x1c":
            return Node(0x1C, 0, 0, self.var(self.word("a variable")))
        if w in BYTES_WORDS:
            hx = []
            while self.peek()[0] == "h":
                hx.append(int(self.take()[1], 16))
            if len(hx) > 255:
                self.err("bytes node holds at most 255 bytes")
            return Node(0x1B, 0, 0, (len(hx), w == "bytes"), data=bytes(hx))
        m = re.fullmatch(r"E(\d+)(?:\.(\d+))?", w)
        if m:
            a = int(m.group(1))
            if m.group(2) is None:
                if a > 0xFFFF:
                    self.err("entity %d out of range" % a)
                return Node(0x11, 0, 0, (a,))
            b = int(m.group(2))
            if a > 0xFFFF or b > 0xFFFF:
                self.err("event id out of range")
            return Node(0x12, 0, 0, (a, b))
        m = re.fullmatch(r"n([0-9a-f]+)", w)
        if m:
            nid = int(m.group(1), 16)
            if nid > 0xFFFF:
                self.err("native id %x out of range" % nid)
            suf = None
            if self.peek()[1] == "!":
                self.take()
                sw = self.word("f.. or x..")
                sm = re.fullmatch(r"([fx])([0-9a-f]{2})", sw)
                if not sm:
                    self.err("bad flags suffix !%s" % sw)
                suf = (sm.group(1), int(sm.group(2), 16))
            if self.peek()[1] == "[":
                self.take()
                kid = Node(0x0A, 0, 0, (), tuple(self.exprlist("]")))
            else:
                self.expect("(")
                kid = self.primary()
                self.expect(")")
            if suf is None:
                fl = 0x80 | len(kid.kids)
            elif suf[0] == "x":
                fl = suf[1]
            else:
                if suf[1] & 0x1F:
                    self.err("!f takes only the high flag bits; use !x for the whole byte")
                fl = suf[1] | len(kid.kids)
            if kid.op != 0x0A and (suf is None or suf[0] == "f"):
                self.err("a native call with a non-list argument needs !xNN")
            if fl > 255:
                self.err("native flags %d out of range" % fl)
            return Node(0x06, 0, 0, (fl, nid), (kid,))
        if _VARTAG.match(w) and self.peek()[1] == "[":
            scope, idx = self.var(w)
            k2, t2 = self.peek()
            op = None
            if t2 == "=":
                self.take()
                op = 0
            if op is None and k2 == "p" and t2.endswith("=") and t2[:-1] in ASSIGN_INV:
                self.take()
                op = ASSIGN_INV[t2[:-1]]
            elif op is None and k2 == "w" and re.fullmatch(r"a\d+", t2) and self.peek(1)[1] == "=":
                self.take()
                self.take()
                op = int(t2[1:])
                if op > 255:
                    self.err("assignment operator number out of range")
            if op is not None:
                return Node(0x0B, 0, 0, (op, scope, idx), (self.primary(),))
            if t2 == ":=":
                self.take()
                self.expect("&")
                return Node(0x18, 0, 0, (self.word("a label"), scope, idx))
            return Node(0x05, 0, 0, (scope, idx))
        self.err("unknown word %r" % w)


# ---------------------------------------------------------------------------------------------------------
# assembler: encoder

def _rel3(target, p):
    d = target - p
    if not -(1 << 23) <= d < (1 << 23):
        raise ScriptError("jump from %04x to %04x is out of 24-bit range" % (p, target))
    return (d & 0xFFFFFF).to_bytes(3, "little")


def _u16(v):
    return struct.pack("<H", v)


def _enc(nd, p, cx):
    """Bytes of node `nd` placed at absolute position p. `cx` resolves labels."""
    n, v, k = nd.op, nd.vals, nd.kids
    if 1 <= n <= 4:
        return bytes([n]) + (v[0] & ((1 << (8 * n)) - 1)).to_bytes(n, "little")
    if n == 0x05:
        return bytes([5, v[0]]) + _u16(v[1])
    if n == 0x06:
        return bytes([6, v[0]]) + _u16(v[1]) + _enc(k[0], p + 4, cx)
    if n in (0x07, 0x08):
        left = _enc(k[0], p + 2, cx)
        return bytes([n, v[0]]) + left + _enc(k[1], p + 2 + len(left), cx)
    if n in (0x09, 0x14, 0x17, 0x1E):
        return bytes([n]) + _enc(k[0], p + 1, cx)
    if n == 0x0A:
        out, q = bytearray([0x0A, len(k)]), p + 2
        for a in k:
            b = _enc(a, q, cx)
            out += b
            q += len(b)
        return bytes(out)
    if n == 0x0B:
        return bytes([0x0B, v[0], v[1]]) + _u16(v[2]) + _enc(k[0], p + 5, cx)
    if n in (0x0C, 0x0D, 0x1D):
        return bytes([n]) + _rel3(cx.addr(v[0]), p)
    if n in (0x0E, 0x10):
        return bytes([n]) + _rel3(cx.addr(v[0]), p) + _enc(k[0], p + 4, cx)
    if n == 0x11:
        return bytes([0x11]) + _u16(v[0])
    if n == 0x12:
        return bytes([0x12]) + _u16(v[0]) + _u16(v[1])
    if n in (0x13, 0x1F, 0x20):
        return bytes([n])
    if n == 0x15:
        return bytes([0x15]) + _u16(v[0]) + _u16(cx.pool(v[1])) + _enc(k[0], p + 5, cx)
    if n == 0x16:
        out, q = bytearray([0x16]) + _u16(v[0]) + _u16(cx.pool(v[1])), p + 5
        for a in k:
            b = _enc(a, q, cx)
            out += b
            q += len(b)
        return bytes(out)
    if n == 0x18:
        return bytes([0x18]) + _rel3(cx.addr(v[0]), p) + bytes([v[1]]) + _u16(v[2])
    if n in (0x1A, 0x1C):
        return bytes([n, v[0]]) + _u16(v[1])
    if n == 0x1B:
        return bytes([0x1B, len(nd.data)]) + nd.data + (b"\0" if v[1] else b"")
    raise ScriptError("cannot encode node %02x" % n)


class _Real:
    def __init__(self, labels, table, n):
        self.labels, self.table, self.n = labels, table, n

    def addr(self, name):
        if name not in self.labels:
            raise ScriptError("undefined label %r" % name)
        return self.labels[name]

    def pool(self, ref):
        if isinstance(ref, int):
            return ref
        off = self.addr(ref) - self.addr(self.table[self.n])
        if not 0 <= off <= 0xFFFF:
            raise ScriptError("message label %r is %d bytes from the text pool start (needs 0..65535)" % (ref, off))
        return off


class _SizeFix:
    """Sizing context that returns positions so `_rel3` yields 0 and never fails."""
    def __init__(self):
        self.p = 0

    def addr(self, name):
        return self.p

    def pool(self, ref):
        return ref if isinstance(ref, int) else 0


def assemble_ex(text):
    """Assemble source text -> (bytes, {label: address}). Errors are ScriptError with the line number."""
    header = None
    table = None
    items = []   # (line, kind, payload, size)
    labels, lab_line = {}, {}
    pos = None
    for ln, raw in enumerate(text.splitlines(), 1):
        s = raw.strip()
        if not s or s.startswith(";"):
            continue
        m = re.fullmatch(r"([A-Za-z_]\w*):\s*(?:;.*)?", s)
        if m:
            name = m.group(1)
            if pos is None:
                raise ScriptError("line %d: label %r before the .script header" % (ln, name))
            if name in labels:
                raise ScriptError("line %d: duplicate label %r (first on line %d)" % (ln, name, lab_line[name]))
            labels[name], lab_line[name] = pos, ln
            continue
        if s.startswith("."):
            d = s.split(None, 1)[0]
            rest = s[len(d):].strip()
            if d == ".script":
                if header is not None:
                    raise ScriptError("line %d: second .script" % ln)
                mm = re.fullmatch(r"entities=(\d+)\s+pad=(0x[0-9a-fA-F]+|\d+)\s*(?:;.*)?", rest)
                if not mm:
                    raise ScriptError("line %d: bad .script line" % ln)
                header = (int(mm.group(1)), int(mm.group(2), 0), ln)
                if not 0 < header[0] <= M.MAX_ENTITIES or header[1] > 0xFFFFFFFF:
                    raise ScriptError("line %d: entity count or pad word out of range" % ln)
                pos = 8 + 4 * (header[0] + 3) + 4
                continue
            if header is None:
                raise ScriptError("line %d: %s before the .script header" % (ln, d))
            if d == ".table":
                if table is not None or items:
                    raise ScriptError("line %d: .table must come once, right after .script" % ln)
                names = rest.split(";")[0].split()
                if len(names) != header[0] + 3:
                    raise ScriptError("line %d: .table needs %d labels, found %d" % (ln, header[0] + 3, len(names)))
                table = (names, ln)
                continue
            if table is None:
                raise ScriptError("line %d: %s before the .table line" % (ln, d))
            if d in (".msg", ".tail"):
                mm = re.fullmatch(r'"([^"]*)"\s*(?:;.*)?', rest)
                if not mm:
                    raise ScriptError('line %d: %s needs "text"' % (ln, d))
                b = _msg_bytes(mm.group(1), ln) + (b"\x02" if d == ".msg" else b"")
                items.append((ln, "raw", b, len(b)))
            elif d == ".bytes":
                tokens = rest.split(";")[0].split()
                try:
                    if any(len(x) != 2 for x in tokens):
                        raise ValueError
                    b = bytes(int(x, 16) for x in tokens)
                except ValueError:
                    raise ScriptError("line %d: .bytes takes two-digit hex bytes" % ln)
                items.append((ln, "raw", b, len(b)))
            elif d == ".zero":
                try:
                    cnt = int(rest.split(";")[0].strip())
                except ValueError:
                    raise ScriptError("line %d: .zero takes a count" % ln)
                if cnt < 0:
                    raise ScriptError("line %d: negative .zero count" % ln)
                items.append((ln, "raw", bytes(cnt), cnt))
            elif d == ".record":
                body = rest.split(";")[0]
                if "->" not in body:
                    raise ScriptError("line %d: .record needs '->' between fields and slots" % ln)
                lhs, rhs = body.split("->", 1)
                try:
                    fields = [int(x, 16) for x in lhs.split()]
                    if any(f > 0xFFFFFFFF for f in fields):
                        raise ValueError
                except ValueError:
                    raise ScriptError("line %d: bad record field word" % ln)
                slots = rhs.split()
                items.append((ln, "rec", (fields, slots), 8 + 4 * (len(fields) + len(slots))))
            else:
                raise ScriptError("line %d: unknown directive %s" % (ln, d))
            pos += items[-1][3]
            continue
        if table is None:
            raise ScriptError("line %d: code before the .table line" % ln)
        body = s
        if ";" in body:
            body = body.split(";", 1)[0]
        nd = _Parser(_lex(body, ln), ln).stmt()
        try:
            sz = len(_enc(nd, 0, _SizeFix()))
        except ScriptError as e:
            raise ScriptError("line %d: %s" % (ln, e))
        items.append((ln, "node", nd, sz))
        pos += sz
    if header is None or table is None:
        raise ScriptError("no .script / .table header")
    n = header[0]
    cx = _Real(labels, table[0], n)
    out = bytearray()
    p = 8 + 4 * (n + 3) + 4
    for ln, kind, pl, sz in items:
        try:
            if kind == "raw":
                b = pl
            elif kind == "rec":
                fields, slots = pl
                sl = [0 if x == "0" else cx.addr(x) for x in slots]  # "0" is an unused event slot
                b = struct.pack("<I%dI" % len(fields), len(fields), *fields) + struct.pack("<I%dI" % len(sl), len(sl), *sl)
            else:
                b = _enc(pl, p, cx)
        except ScriptError as e:
            raise ScriptError("line %d: %s" % (ln, e))
        if len(b) != sz:
            raise ScriptError("line %d: encoded size %d differs from the sized %d" % (ln, len(b), sz))
        out += b
        p += sz
    try:
        offs = [cx.addr(x) for x in table[0]]
    except ScriptError as e:
        raise ScriptError("line %d: %s" % (table[1], e))
    head = struct.pack("<II%dII" % (n + 3), 0, n, *offs, header[1])
    return head + bytes(out), dict(labels)


def assemble(text):
    return assemble_ex(text)[0]
