"""Map event-script file: header, entity records, event handlers, bytecode, text pool.

  py -3.14 -m tof.formats.mapscript FILE                      listing of a raw extracted script file
  py -3.14 -m tof.formats.mapscript --map 27e [--disc BIN]    the script of a map (BIN defaults to TOF_DISC)
  py -3.14 -m tof.formats.mapscript --all-maps --summary      one line per script file of every present map
  py -3.14 -m tof.formats.mapscript --source FILE|--map M     lossless relocatable source (mapscript_asm.py)
  py -3.14 -m tof.formats.mapscript --assemble X.tsrc -o OUT  assemble source back to a script file

File layout (read from native/maya.c and the title-screen file, all little-endian):

  +0   u32 0
  +4   u32 n, the entity count
  +8   (n + 3) absolute u32 offsets: n entity records, then three tables (the text pool, a table of zeros,
       the map header)
  then one u32 0 (the word after the offset table; every script file checked has it as 0), then the records
  (the first record starts at 8 + 4 * (n + 4)), the scripts and the tables.

  entity record  u32 k, k words of fields (zero in every file checked), u32 c (the event count), then c
                 absolute u32 handler offsets; a 0 slot is an unused event. Event ids in scripts are E<entity>.<event>.
  text pool      messages are bytes = ASCII + 0x30. 0x01 page break, 0x02 end, 0x03 nn pause, 0x0d newline.
                 `x15 <len u16> <off u16> ...` shows `len` bytes at pool offset `off`.

Bytecode: a node is one opcode byte and its operands. The operand formats come from the interpreter at
0x800543f0 (node table 0x80095338), read from the listing on 2026-11-28; jump and pointer operands are 24-bit
signed offsets relative to the node's own first byte (nodes 0x0c, 0x0d, 0x0e, 0x10, 0x18, 0x1d). Native calls
are node 0x06 (`n<id>(args)`). Compare operators (CMP) are named by branch shape and are NOT verified.

Handler extent: the file does not store handler lengths, and data (coordinate tables, message tables) sits
between handlers. A handler ends at the first `yield` that lies past every forward jump target seen so far, or at
the next handler start / table offset. If the bytes after that yield decode cleanly (no unknown node) exactly up
to the next boundary they are taken as code too; otherwise they are reported as data (Script.gaps). This is a
reading of the data, not a stored fact.
"""
import argparse
import os
import struct
import sys

from tof import SECTOR_RAW, SECTOR_USER, archive, disc as D

ARITH = {0: "rhs", 1: "+", 2: "-", 3: "*", 4: "/", 5: "<<", 6: ">>", 7: "&", 8: "|", 9: "^", 10: "%", 11: "+", 12: "-"}
CMP = {0: "==", 1: "<", 2: ">", 3: ">=", 4: "<=", 5: "!="}  # order of 80055320's table, meaning by branch shape (unverified)
SCOPE = {0x00: "L", 0x20: "S", 0x40: "G", 0x60: "C"}

UNKNOWN = -1
MAX_DEPTH = 64
MAX_ENTITIES = 4096
MAP_TABLE_WORDS = 640


class ScriptError(ValueError):
    """Truncated or malformed script data."""


class Node:
    """One decoded node: op, first byte `off`, one past its last byte `end`, scalar operands `vals`, child
    nodes `kids`, raw bytes `data` (node 0x1b) and `msg` (UNKNOWN only)."""
    __slots__ = ("op", "off", "end", "vals", "kids", "data", "msg")

    def __init__(self, op, off, end, vals=(), kids=(), data=b"", msg=""):
        self.op, self.off, self.end = op, off, end
        self.vals, self.kids, self.data, self.msg = vals, kids, data, msg


def _u(b, p, n):
    if p < 0 or p + n > len(b):
        raise ScriptError("read of %d byte(s) at %04x runs past the end (%04x)" % (n, p, len(b)))
    return int.from_bytes(b[p:p + n], "little")


def _s3(b, p):
    v = _u(b, p, 3)
    return v - (1 << 24) if v & 0x800000 else v


def var_name(scope, idx):
    tag = SCOPE.get(scope & 0xE0, "?%02x" % scope)
    return "%s%s[%d]" % (tag, "b" if scope & 0x10 else "", idx)


def decode_node(b, p, depth=0):
    """Decode the node at b[p] -> Node. Raises ScriptError on an unknown opcode or a truncated node."""
    if depth > MAX_DEPTH:
        raise ScriptError("expression nested deeper than %d at %04x" % (MAX_DEPTH, p))
    n = _u(b, p, 1)
    d = depth + 1
    if 1 <= n <= 4:
        v = _u(b, p + 1, n)
        if v >= 1 << (8 * n - 1):
            v -= 1 << (8 * n)
        return Node(n, p, p + 1 + n, (v,))
    if n == 0x05:
        return Node(n, p, p + 4, (_u(b, p + 1, 1), _u(b, p + 2, 2)))
    if n == 0x06:
        a = decode_node(b, p + 4, d)
        return Node(n, p, a.end, (_u(b, p + 1, 1), _u(b, p + 2, 2)), (a,))
    if n in (0x07, 0x08):
        op = _u(b, p + 1, 1)
        left = decode_node(b, p + 2, d)
        right = decode_node(b, left.end, d)
        return Node(n, p, right.end, (op,), (left, right))
    if n in (0x09, 0x14, 0x17, 0x1E):
        a = decode_node(b, p + 1, d)
        return Node(n, p, a.end, (), (a,))
    if n == 0x0A:
        k, q, kids = _u(b, p + 1, 1), p + 2, []
        for _ in range(k):
            a = decode_node(b, q, d)
            kids.append(a)
            q = a.end
        return Node(n, p, q, (), tuple(kids))
    if n == 0x0B:
        a = decode_node(b, p + 5, d)
        return Node(n, p, a.end, (_u(b, p + 1, 1), _u(b, p + 2, 1), _u(b, p + 3, 2)), (a,))
    if n in (0x0C, 0x0D, 0x1D):
        return Node(n, p, p + 4, (p + _s3(b, p + 1),))
    if n in (0x0E, 0x10):
        a = decode_node(b, p + 4, d)
        return Node(n, p, a.end, (p + _s3(b, p + 1),), (a,))
    if n == 0x11:
        return Node(n, p, p + 3, (_u(b, p + 1, 2),))
    if n == 0x12:
        return Node(n, p, p + 5, (_u(b, p + 1, 2), _u(b, p + 3, 2)))
    if n == 0x13:
        return Node(n, p, p + 1)
    if n == 0x15:
        a = decode_node(b, p + 5, d)
        return Node(n, p, a.end, (_u(b, p + 1, 2), _u(b, p + 3, 2)), (a,))
    if n == 0x16:
        q, kids = p + 5, []
        for _ in range(5):
            a = decode_node(b, q, d)
            kids.append(a)
            q = a.end
        return Node(n, p, q, (_u(b, p + 1, 2), _u(b, p + 3, 2)), tuple(kids))
    if n == 0x18:
        return Node(n, p, p + 7, (p + _s3(b, p + 1), _u(b, p + 4, 1), _u(b, p + 5, 2)))
    if n in (0x1A, 0x1C):
        return Node(n, p, p + 4, (_u(b, p + 1, 1), _u(b, p + 2, 2)))
    if n == 0x1B:
        k = _u(b, p + 1, 1)
        if k:
            _u(b, p + 2, k)  # bounds check: the k string bytes must be in the buffer
        end = p + 2 + k
        if end < len(b) and b[end] == 0:
            end += 1  # a string: k bytes then a NUL. 0 is never an opcode, so taking it is unambiguous, and the
            # jump targets after such nodes land just past it (scrdis.py left the NUL as an unknown node)
        return Node(n, p, end, (k,), data=bytes(b[p + 2:p + 2 + k]))
    if n in (0x1F, 0x20):
        return Node(n, p, p + 1)
    raise ScriptError("node %02x at %04x" % (n, p))


def node_text(nd):
    """The listing text of a node (scrdis syntax)."""
    n, v, k = nd.op, nd.vals, nd.kids
    if n == UNKNOWN:
        return "?? %s  (%s)" % (nd.data.hex(" "), nd.msg)
    if 1 <= n <= 4:
        return str(v[0])
    if n == 0x05:
        return var_name(*v)
    if n == 0x06:
        a = node_text(k[0])
        return "n%02x%s%s" % (v[1], "" if (v[0] & 0xE0) == 0x80 else "!f%02x" % v[0], a if a.startswith("(") else "(" + a + ")")
    if n in (0x07, 0x08):
        sym = (CMP if n == 7 else ARITH).get(v[0], "op%d" % v[0])
        return "(%s %s %s)" % (node_text(k[0]), sym, node_text(k[1]))
    if n == 0x09:
        return "-" + node_text(k[0])
    if n == 0x0A:
        return "(" + ", ".join(node_text(a) for a in k) + ")"
    if n == 0x0B:
        return "%s %s= %s" % (var_name(v[1], v[2]), "" if v[0] == 0 else ARITH.get(v[0], "?"), node_text(k[0]))
    if n == 0x0C:
        return "goto %04x" % v[0]
    if n == 0x0D:
        return "call? %04x" % v[0]
    if n in (0x0E, 0x10):
        return "if%s !%s goto %04x" % ("" if n == 0x0E else "(10)", node_text(k[0]), v[0])
    if n == 0x11:
        return "self" if v[0] == 0xFFFF else "E%d" % v[0]
    if n == 0x12:
        return "E%d.%d" % v
    if n == 0x13:
        return "yield"
    if n == 0x14:
        return "wait " + node_text(k[0])
    if n == 0x15:
        return "x15 %04x %04x %s" % (v[0], v[1], node_text(k[0]))
    if n == 0x16:
        return "x16 %04x %04x (%s)" % (v[0], v[1], ", ".join(node_text(a) for a in k))
    if n == 0x17:
        return "x17 " + node_text(k[0])
    if n == 0x18:
        return "%s = &%04x" % (var_name(v[1], v[2]), v[0])
    if n == 0x1A:
        return "&" + var_name(*v)
    if n == 0x1B:
        return "bytes %s" % nd.data.hex(" ")
    if n == 0x1C:
        return "x1c " + var_name(*v)
    if n == 0x1D:
        return "&%04x" % v[0]
    if n == 0x1E:
        return "*" + node_text(k[0])
    return "x%02x" % n


def _walk(nd):
    yield nd
    for c in nd.kids:
        yield from _walk(c)


def disassemble(b, start, stop=None, yield_end=False):
    """Decode nodes from `start`: until `stop` (or the end of b); with yield_end, until the first `yield`
    that lies past every forward jump target seen so far. An undecodable byte becomes an UNKNOWN node of one
    byte (op UNKNOWN, data = the next 8 bytes) and decoding resumes at the next byte. Returns a node list."""
    limit = len(b) if stop is None else min(stop, len(b))
    p, out, fwd = start, [], 0
    while p < limit:
        try:
            nd = decode_node(b, p)
        except ScriptError as e:
            out.append(Node(UNKNOWN, p, p + 1, data=bytes(b[p:p + 8]), msg=str(e)))
            p += 1
            continue
        out.append(nd)
        p = nd.end
        if yield_end:
            for x in _walk(nd):
                if x.op in (0x0C, 0x0E, 0x10) and x.vals[0] > p:
                    fwd = max(fwd, min(x.vals[0], limit))
            if nd.op in (0x13, 0x1F, 0x20) and p > fwd:
                break
    return out


def unknown_count(nodes):
    return sum(1 for nd in nodes if nd.op == UNKNOWN)


# ---------------------------------------------------------------------------------------------------------
# message text

def decode_message(pool, off, length):
    """`length` bytes at `off` of the text pool as text. Bytes are ASCII + 0x30; every other byte is escaped
    as {xx} (the raw byte in hex), 0x03 with its argument as {03 nn}. A literal brace is the raw byte 0xab or
    0xad, which prints as {ab} / {ad}, so an escape always names a raw byte."""
    if off < 0 or length < 0 or off + length > len(pool):
        raise ScriptError("message %d byte(s) at pool offset %04x runs past the pool (%d bytes)" % (length, off, len(pool)))
    out, i, end = [], off, off + length
    while i < end:
        c = pool[i]
        if c == 0x03 and i + 1 < end:
            out.append("{03 %02x}" % pool[i + 1])
            i += 2
            continue
        ch = c - 0x30
        out.append(chr(ch) if 0x20 <= ch <= 0x7E and ch not in (0x7B, 0x7D) else "{%02x}" % c)
        i += 1
    return "".join(out)


# ---------------------------------------------------------------------------------------------------------
# file parse

class Entity:
    """One entity record: `fields` are the k words after the first word, `handlers` the c slots."""
    __slots__ = ("index", "off", "end", "fields", "handlers")

    def __init__(self, index, off, end, fields, handlers):
        self.index, self.off, self.end, self.fields, self.handlers = index, off, end, fields, handlers


class Handler:
    """Code at [start, end) used by the (entity, event) pairs in `refs`."""
    __slots__ = ("start", "end", "refs", "nodes")

    def __init__(self, start, end, refs, nodes):
        self.start, self.end, self.refs, self.nodes = start, end, refs, nodes

    @property
    def unknown(self):
        return unknown_count(self.nodes)


class Script:
    def __init__(self, data, n, offsets, pad_word, entities, text_off, zeros_off, header_off):
        self.data, self.n, self.offsets, self.pad_word = data, n, offsets, pad_word
        self.entities = entities
        self.text_off, self.zeros_off, self.header_off = text_off, zeros_off, header_off
        self._handlers = None

    @property
    def pool(self):
        return self.data[self.text_off:self.zeros_off]

    def message(self, length, off):
        return decode_message(self.pool, off, length)

    def handlers(self):
        """Handlers sorted by start, each decoded once (see the module docstring for the extent rule)."""
        if self._handlers is None:
            refs = {}
            for e in self.entities:
                for k, h in enumerate(e.handlers):
                    if h:
                        refs.setdefault(h, []).append((e.index, k))
            starts = sorted(refs)
            bounds = sorted(set(starts) | {self.text_off, self.zeros_off, self.header_off})
            out = []
            for h in starts:
                nb = min((x for x in bounds if x > h), default=len(self.data))
                nodes = disassemble(self.data, h, nb, yield_end=True)
                end = nodes[-1].end if nodes else h
                if end < nb:
                    # code that continues after the terminator (a subroutine, a loop tail) decodes cleanly;
                    # take that clean prefix when what follows it is nothing, zero padding, or a 0x19 data
                    # block (0x19 is not a node). Anything else is data and stays out of the handler.
                    rest = disassemble(self.data, end, nb)
                    bad = next((k for k, nd in enumerate(rest) if nd.op == UNKNOWN), len(rest))
                    clean = rest[:bad]
                    if clean:
                        cend = clean[-1].end
                        tail = self.data[cend:nb]
                        if not tail or not any(tail) or tail[0] == 0x19:
                            nodes += clean
                            end = cend
                out.append(Handler(h, end, refs[h], nodes))
            self._handlers = out
        return self._handlers

    def gaps(self):
        """[(start, end)] byte ranges between the end of a handler and the next boundary: data, not code."""
        hs = self.handlers()
        bounds = sorted({h.start for h in hs} | {self.text_off, self.zeros_off, self.header_off})
        out = []
        for h in hs:
            nb = min((x for x in bounds if x > h.start), default=len(self.data))
            if h.end < nb:
                out.append((h.end, nb))
        return out

    def unknown_nodes(self):
        return sum(h.unknown for h in self.handlers())

    def code_bytes(self):
        return sum(h.end - h.start for h in self.handlers())

    def data_bytes(self):
        return sum(b - a for a, b in self.gaps())


def looks_like_script(b):
    """True when b has the script header: u32 0, u32 n, and the first offset equal to 8 + 4 * (n + 4)."""
    if len(b) < 12:
        return False
    z, n, o = struct.unpack_from("<III", b)
    return z == 0 and 0 < n <= MAX_ENTITIES and o == 8 + 4 * (n + 4)


def parse(data):
    """Parse a script file -> Script. Raises ScriptError on a truncated or malformed file."""
    data = bytes(data)
    if len(data) < 12:
        raise ScriptError("file is %d bytes, too short for the header" % len(data))
    zero, n = struct.unpack_from("<II", data)
    if zero != 0:
        raise ScriptError("header word 0 is %#x, expected 0" % zero)
    if not 0 < n <= MAX_ENTITIES:
        raise ScriptError("entity count %d out of range" % n)
    table_end = 8 + 4 * (n + 3)
    if len(data) < table_end + 4:
        raise ScriptError("file is %d bytes, truncated inside the offset table (needs %d)" % (len(data), table_end + 4))
    offsets = struct.unpack_from("<%dI" % (n + 3), data, 8)
    pad_word = struct.unpack_from("<I", data, table_end)[0]
    if offsets[0] != table_end + 4:
        raise ScriptError("first record offset %#x, expected %#x" % (offsets[0], table_end + 4))
    for i, o in enumerate(offsets):
        if o > len(data) or (i and o < offsets[i - 1]):
            raise ScriptError("offset %d (%#x) is out of order or past the end (%d bytes)" % (i, o, len(data)))
    ents = []
    for i in range(n):
        o = offsets[i]
        k = _u(data, o, 4)
        c = _u(data, o + 4 + 4 * k, 4)
        end = o + 8 + 4 * (k + c)
        if end > len(data):
            raise ScriptError("entity %d record at %#x (k=%d, c=%d) runs past the end" % (i, o, k, c))
        fields = struct.unpack_from("<%dI" % k, data, o + 4)
        slots = struct.unpack_from("<%dI" % c, data, o + 8 + 4 * k)
        for s in slots:
            if s >= len(data):
                raise ScriptError("entity %d handler offset %#x past the end" % (i, s))
        ents.append(Entity(i, o, end, fields, slots))
    return Script(data, n, offsets, pad_word, ents, offsets[n], offsets[n + 1], offsets[n + 2])


# ---------------------------------------------------------------------------------------------------------
# listing

def listing(sc):
    """The full listing of a Script as a list of lines."""
    out = ["; script: %d bytes, %d entities, pad word %#x, text pool %04x..%04x, zeros %04x, map header %04x"
           % (len(sc.data), sc.n, sc.pad_word, sc.text_off, sc.zeros_off, sc.zeros_off, sc.header_off)]
    for e in sc.entities:
        out.append("; entity %d @%04x..%04x  fields=%s  events=%d" % (
            e.index, e.off, e.end, "".join("." if not f else "*" for f in e.fields) or "-", len(e.handlers)))
        for k, h in enumerate(e.handlers):
            if h:
                out.append(";   E%d.%d -> %04x" % (e.index, k, h))
    for h in sc.handlers():
        out.append("")
        out.append("; handler %04x..%04x  %s" % (h.start, h.end, " ".join("E%d.%d" % r for r in h.refs)))
        for nd in h.nodes:
            line = "%04x  %s" % (nd.off, node_text(nd))
            if nd.op == 0x15:
                try:
                    line += '  ; "%s"' % sc.message(*nd.vals)
                except ScriptError as ex:
                    line += "  ; (%s)" % ex
            out.append(line)
    for a, b in sc.gaps():
        out.append("")
        out.append("; data %04x..%04x (%d bytes): %s%s" % (a, b, b - a, sc.data[a:a + 16].hex(" "), " ..." if b - a > 16 else ""))
    return out


# ---------------------------------------------------------------------------------------------------------
# disc access

def _read_file(path, f):
    out = []
    with open(path, "rb") as fh:
        for i in range((f["size"] + SECTOR_USER - 1) // SECTOR_USER):
            fh.seek((f["lba"] + i) * SECTOR_RAW)
            out.append(fh.read(SECTOR_RAW)[24:24 + SECTOR_USER])
    return b"".join(out)[:f["size"]]


class MapIndex:
    """Manifest and map table of a disc. The map table is archive section 6 rel file 1: 640 u32 words, a word
    with a nonzero top byte is a present map and its low 16 bits are the section 5 rel index of the map's first
    file. A map's files run up to the next present map's first index."""

    def __init__(self, path):
        self.path = path
        with D.Disc(path) as d:
            self.by = {(f["section"], f["rel_index"]): f for f in archive.build_manifest(d)["files"]}
        mt = self.read(6, 1)
        if len(mt) < 4 * MAP_TABLE_WORDS:
            raise ScriptError("map table is %d bytes, expected %d" % (len(mt), 4 * MAP_TABLE_WORDS))
        words = struct.unpack_from("<%dI" % MAP_TABLE_WORDS, mt)
        self.starts = sorted((w & 0xFFFF, mid) for mid, w in enumerate(words) if w >> 24)
        self.s5_end = 1 + max(r for s, r in self.by if s == 5)

    def read(self, section, idx):
        return _read_file(self.path, self.by[(section, idx)])

    def maps(self):
        return [mid for _first, mid in sorted(self.starts, key=lambda t: t[1])]

    def run(self, map_id):
        """(first, end) section 5 rel indices of a present map's files."""
        for k, (first, mid) in enumerate(self.starts):
            if mid == map_id:
                return first, (self.starts[k + 1][0] if k + 1 < len(self.starts) else self.s5_end)
        raise ScriptError("map %#x is not present in the map table" % map_id)

    def script_files(self, map_id):
        """[(section 5 rel index, bytes)] of every file of the map's run that has the script header."""
        first, end = self.run(map_id)
        out = []
        for i in range(first, end):
            if (5, i) in self.by:
                b = self.read(5, i)
                if looks_like_script(b):
                    out.append((i, b))
        return out


def disc_path(arg=None):
    p = arg or os.environ.get("TOF_DISC")
    if not p:
        raise SystemExit("no disc image: pass --disc or set TOF_DISC")
    return p


def map_script_file(disc, map_id, index=None):
    """(section 5 rel index, bytes) of a map's script file. `disc` is a path or a MapIndex. Raises ScriptError
    when the map has no script-shaped file or several (pass `index` to choose one by section 5 rel index)."""
    mi = disc if isinstance(disc, MapIndex) else MapIndex(disc)
    cands = mi.script_files(map_id)
    if index is not None:
        for i, b in cands:
            if i == index:
                return i, b
        raise ScriptError("map %#x has no script-shaped file at section 5 rel %d (candidates %s)"
                          % (map_id, index, [i for i, _ in cands]))
    if len(cands) != 1:
        raise ScriptError("map %#x has %d script-shaped files %s; pass the section 5 rel index to choose"
                          % (map_id, len(cands), [i for i, _ in cands]))
    return cands[0]


# ---------------------------------------------------------------------------------------------------------
# CLI

def summary_lines(path):
    """One line per script-shaped file of every present map (a map with none gets one line saying so), and
    the total unknown-node count."""
    mi = MapIndex(path)
    lines, total = [], 0
    for mid in mi.maps():
        cands = mi.script_files(mid)
        if not cands:
            first, end = mi.run(mid)
            lines.append("map %03x  s5 -      no script-shaped file in s5 %d..%d" % (mid, first, end - 1))
        for i, b in cands:
            sc = parse(b)
            unk = sc.unknown_nodes()
            total += unk
            lines.append("map %03x  s5 %-5d n=%-3d records=%-3d code=%-6d data=%-6d unknown=%d%s" % (
                mid, i, sc.n, len(sc.entities), sc.code_bytes(), sc.data_bytes(), unk,
                "  (%d candidates)" % len(cands) if len(cands) > 1 else ""))
    return lines, total


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m tof.formats.mapscript", description=__doc__.split("\n")[0])
    ap.add_argument("file", nargs="?", help="a raw extracted script file")
    ap.add_argument("--map", help="map id in hex (needs a disc)")
    ap.add_argument("--s5", type=int, help="section 5 rel index, to choose among several script files of a map")
    ap.add_argument("--disc", help="disc image .bin (default: env TOF_DISC)")
    ap.add_argument("--all-maps", action="store_true")
    ap.add_argument("--summary", action="store_true")
    ap.add_argument("--source", action="store_true", help="write the lossless relocatable source form instead of the listing")
    ap.add_argument("--assemble", metavar="SRC", help="assemble a source file (see mapscript_asm) to the file given by -o")
    ap.add_argument("-o", "--output", help="output file for --assemble")
    a = ap.parse_args(argv)
    try:
        if a.assemble:
            from tof.formats import mapscript_asm as A
            if not a.output:
                ap.error("--assemble needs -o OUT")
            with open(a.assemble, encoding="utf8") as fh:
                blob = A.assemble(fh.read())
            with open(a.output, "wb") as fh:
                fh.write(blob)
            print("mapscript: wrote %d bytes to %s" % (len(blob), a.output), file=sys.stderr)
            return 0
        if a.all_maps:
            if not a.summary:
                ap.error("--all-maps needs --summary")
            lines, total = summary_lines(disc_path(a.disc))
            print("\n".join(lines))
            print("total unknown nodes: %d" % total)
            return 0
        if a.map:
            _i, data = map_script_file(disc_path(a.disc), int(a.map, 16), a.s5)
        elif a.file:
            with open(a.file, "rb") as fh:
                data = fh.read()
        else:
            ap.error("give FILE, --map, or --all-maps --summary")
        if a.source:
            from tof.formats import mapscript_asm as A
            text, st = A.to_source(data)
            sys.stdout.write(text)
            print("mapscript: %(aligned)d aligned and %(unaligned)d unaligned text references, %(labels)d labels, "
                  "%(raw_bytes)d raw bytes" % st, file=sys.stderr)
            return 0
        print("\n".join(listing(parse(data))))
        return 0
    except ScriptError as e:
        print("mapscript: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
