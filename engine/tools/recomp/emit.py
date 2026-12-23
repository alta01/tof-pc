"""C emitter: MIPS I words -> C functions against native/rt.h.

The unit is translate_function().  Inputs are plain data (a word accessor, the set of function
starts, switch-table targets, HLE names) so the same code translates the game and the small
hand-assembled snippets used by the semantics gate.

Optional instrumentation (Ctx(instrument=True); off by default, and then the output is
byte-identical to an uninstrumented build):
  * RT_ENTRY(0x<addr>u, c);   first statement of every translated function f_<addr>.  For a
    multi-entry region the statement is in each member's f_<member> wrapper instead.
  * RT_COVER(0x<func>u, <n>); one per basic block, n dense from 0 in address order.  A block is
    the function entry, every label the body actually jumps to (branch/j/switch targets,
    region entries, fall-through gotos) and the instruction after the delay slot of each
    conditional branch (the not-taken path; no label is emitted for it).  <func> is the function start; for a region it is the
    lowest member start.  Block 0 is the lowest address (the entry for plain functions).
  * Ctx.cover_blocks maps <func> -> block count; driver.py renders it as rt_cover_blocks().
"""
from .mips import decode, disasm, reads, load_dest, REGS

CTRL_SLOT = ("branch", "j", "jal", "jr", "jalr")  # kinds that own a delay slot


class Report:
    def __init__(self):
        self.functions = 0
        self.hle = 0
        self.words = 0
        self.counts = {"add": 0, "addi": 0, "sub": 0, "switch": 0}
        self.aborts = []        # (addr, kind, text)
        self.hazards = []       # (load addr, reg, next addr)
        self.unresolved = []    # (jr addr, target, why)
        self.link_in_slot = []  # (addr, text)
        self.hle_not_func = []  # addresses in hle.csv that are not function starts
        self.regions = []       # member start lists of multi-entry regions
        self.switch_froms = set()  # jr addresses translated as local switches

    def abort(self, addr, kind, text):
        self.aborts.append((addr, kind, text))


class Ctx:
    def __init__(self, getword, func_starts, hle=None, switches=None, report=None,
                 owner=None, text_range=None, instrument=False, ram_edge=None):
        self.instrument = instrument
        # RAM edge table (driver.load_ram_edge, plan 009 D3): {addr: why}. Each listed `lui rX, 0x8020` is
        # emitted as the end of guest RAM, RT_RAM_SIZE above 0x80000000. Empty = byte-identical output.
        self.ram_edge = ram_edge or {}
        self.ram_edge_hit = set()           # listed addresses actually emitted
        self.cover_blocks = {}              # function start -> block count (instrument only)
        self.getword = getword
        self.owner = owner or {}            # word address -> start of the function listing it
        self.text_range = text_range        # (lo, hi) of the EXE text, or None
        self.func_starts = func_starts      # set of every callable address (incl. HLE)
        self.hle = hle or {}
        self.switches = switches or {}      # jr address -> [targets]
        self.report = report or Report()
        self._dec = {}

    def dec(self, a):
        d = self._dec.get(a)
        if d is None:
            d = self._dec[a] = decode(self.getword(a) & 0xFFFFFFFF, a)
        return d


def R(n):
    return "0u" if n == 0 else "c->r[%d]" % n


def hexu(v):
    return "0x%08xu" % (v & 0xFFFFFFFF)


def fname(a):
    return "f_%08x" % a


def addr_expr(i):
    off = i.imm & 0xFFFFFFFF
    if i.rs == 0:
        return hexu(off)
    if off == 0:
        return R(i.rs)
    return "%s + %s" % (R(i.rs), hexu(off))


def _set(d, expr):
    return [] if d == 0 else ["c->r[%d] = %s;" % (d, expr)]


RAM_EDGE_EXPR = "(0x80000000u + RT_RAM_SIZE)"  # == 0x80200000u in a 2 MB build
RAM_EDGE_IMM = 0x8020


def simple(i, rep, ctx=None):
    """C statements for a non-control-flow instruction (list of str). ctx: for its RAM edge table."""
    mn, k, pc = i.mn, i.kind, i.pc
    rs, rt, rd = R(i.rs), R(i.rt), R(i.rd)
    if k == "unk":
        rep.abort(pc, "unknown", "%08x" % i.word)
        return ['rt_abort("unknown instruction %08x at %08x", 0x%08xu, 0x%08xu); return;'
                % (i.word, pc, i.word, pc)]
    if k == "alu":
        if mn in ("addu", "add"):
            return _set(i.rd, "%s + %s" % (rs, rt))
        if mn in ("subu", "sub"):
            return _set(i.rd, "%s - %s" % (rs, rt))
        if mn == "and":
            return _set(i.rd, "%s & %s" % (rs, rt))
        if mn == "or":
            return _set(i.rd, "%s | %s" % (rs, rt))
        if mn == "xor":
            return _set(i.rd, "%s ^ %s" % (rs, rt))
        if mn == "nor":
            return _set(i.rd, "~(%s | %s)" % (rs, rt))
        if mn == "slt":
            return _set(i.rd, "(u32)((s32)%s < (s32)%s)" % (rs, rt))
        if mn == "sltu":
            return _set(i.rd, "(u32)(%s < %s)" % (rs, rt))
        if mn == "sll":
            return _set(i.rd, rt if i.sa == 0 else "%s << %d" % (rt, i.sa))
        if mn == "srl":
            return _set(i.rd, rt if i.sa == 0 else "%s >> %d" % (rt, i.sa))
        if mn == "sra":
            return _set(i.rd, rt if i.sa == 0 else "(u32)((s32)%s >> %d)" % (rt, i.sa))
        if mn == "sllv":
            return _set(i.rd, "%s << (%s & 31u)" % (rt, rs))
        if mn == "srlv":
            return _set(i.rd, "%s >> (%s & 31u)" % (rt, rs))
        if mn == "srav":
            return _set(i.rd, "(u32)((s32)%s >> (%s & 31u))" % (rt, rs))
        if mn in ("addiu", "addi"):
            return _set(i.rt, rs if i.imm == 0 else "%s + %s" % (rs, hexu(i.imm)))
        if mn == "slti":
            return _set(i.rt, "(u32)((s32)%s < %d)" % (rs, i.imm))
        if mn == "sltiu":
            return _set(i.rt, "(u32)(%s < %s)" % (rs, hexu(i.imm)))
        if mn == "andi":
            return _set(i.rt, "%s & 0x%xu" % (rs, i.uimm))
        if mn == "ori":
            return _set(i.rt, "%s | 0x%xu" % (rs, i.uimm))
        if mn == "xori":
            return _set(i.rt, "%s ^ 0x%xu" % (rs, i.uimm))
        if mn == "lui":
            if ctx is not None and pc in ctx.ram_edge:
                if i.uimm != RAM_EDGE_IMM:
                    raise ValueError("ram_edge.csv: %08x is lui 0x%x, not 0x%x" % (pc, i.uimm, RAM_EDGE_IMM))
                ctx.ram_edge_hit.add(pc)
                return _set(i.rt, RAM_EDGE_EXPR)
            return _set(i.rt, hexu(i.uimm << 16))
        if mn in ("mult", "multu", "div", "divu"):
            return ["rt_%s(c, %s, %s);" % (mn, rs, rt)]
        if mn == "mfhi":
            return _set(i.rd, "c->hi")
        if mn == "mflo":
            return _set(i.rd, "c->lo")
        if mn == "mthi":
            return ["c->hi = %s;" % rs]
        if mn == "mtlo":
            return ["c->lo = %s;" % rs]
    if k == "load":
        a = addr_expr(i)
        if mn == "lw":
            e = "mem_r32(%s)" % a
        elif mn == "lb":
            e = "(u32)(s32)(s8)mem_r8(%s)" % a
        elif mn == "lbu":
            e = "(u32)mem_r8(%s)" % a
        elif mn == "lh":
            e = "(u32)(s32)(s16)mem_r16(%s)" % a
        elif mn == "lhu":
            e = "(u32)mem_r16(%s)" % a
        else:  # lwl / lwr merge into the old register value
            e = "rt_%s(%s, %s)" % (mn, rt, a)
        if i.rt == 0:
            return ["(void)%s;" % e]
        return ["c->r[%d] = %s;" % (i.rt, e)]
    if k == "store":
        a = addr_expr(i)
        if mn == "sw":
            return ["mem_w32(%s, %s);" % (a, rt)]
        if mn == "sh":
            return ["mem_w16(%s, (u16)%s);" % (a, rt)]
        if mn == "sb":
            return ["mem_w8(%s, (u8)%s);" % (a, rt)]
        return ["rt_%s(%s, %s);" % (mn, a, rt)]
    if k == "cop0":
        return ["rt_cop0(c, %s, %s);" % (hexu(pc), hexu(i.word))]
    if k == "cop2":
        return ["rt_cop2(c, %s, %s);" % (hexu(pc), hexu(i.word))]
    if k == "syscall":
        return ["rt_syscall(c, %s, %s);" % (hexu(pc), hexu(i.word))]
    if k == "break":
        return ["rt_break(c, %s, %s);" % (hexu(pc), hexu(i.word))]
    raise AssertionError("simple(): control-flow instruction " + disasm(i))


def branch_cond(i):
    """-> C condition string, or "1" (always) / "0" (never) for degenerate encodings."""
    mn = i.mn
    if mn in ("beq", "bne"):
        if i.rs == i.rt:
            return "1" if mn == "beq" else "0"
        return "%s %s %s" % (R(i.rs), "==" if mn == "beq" else "!=", R(i.rt))
    if i.rs == 0:  # compare against the constant 0
        return "1" if mn in ("blez", "bgez", "bgezal") else "0"
    op = {"blez": "<=", "bgtz": ">", "bltz": "<", "bgez": ">=", "bltzal": "<", "bgezal": ">="}[mn]
    return "(s32)%s %s 0" % (R(i.rs), op)


def _ind(lines, n=2):
    return ["    " * n + l for l in lines]


def nested_paths(ctx, i):
    """Non-linking relative branch pair: (outer taken, fetched slot, inner target)."""
    if i.kind != "branch" or i.mn in ("bltzal", "bgezal"):
        return []
    s = ctx.dec(i.pc + 4)
    if s.kind != "branch" or s.mn in ("bltzal", "bgezal"):
        return []
    offset = s.imm * 4
    return [(True, i.target, (i.target + offset) & 0xFFFFFFFF),
            (False, i.pc + 8, s.target)]


class FuncEmitter:
    def __init__(self, ctx, start, addrs, entries=None, resume=None):
        self.ctx = ctx
        self.entries = entries  # member starts of a multi-entry region (address order), or None
        self.resume = resume    # call-return sites for a fr_<start> resume body (sorted), or None
        self.rep = ctx.report
        self.start = start
        self.addrs = addrs
        self.aset = set(addrs)
        self.used = set()  # labels actually referenced

    # -- targets ---------------------------------------------------------------------------
    def jump_to(self, target, pc, why):
        """Statements that transfer control to `target` (a j/branch/switch destination)."""
        if target in self.aset:
            self.used.add(target)
            poll = ["rt_poll(c);"] if target <= pc else []
            return poll + ["goto L_%08x;" % target]
        if target in self.ctx.func_starts:
            return ["%s(c); return;" % fname(target)]
        self.bad_target(pc, target, why)
        return ['rt_abort("%s at %08x to %08x: not a function start", %s, %s); return;'
                % (why, pc, target, hexu(pc), hexu(target))]

    def bad_target(self, pc, target, why):
        ctx = self.ctx
        tr = ctx.text_range
        if tr and not (tr[0] <= target < tr[1]):
            kind, note = "outside-exe-target", "outside the EXE text (overlay/BIOS?)"
        elif target in ctx.owner:
            o = ctx.owner[target]
            kind, note = "into-other-function", "inside %sfunction %08x" % (
                "HLE " if o in ctx.hle else "", o)
        else:
            kind, note = "unlisted-code-target", "no Ghidra listing there"
        self.rep.abort(pc, kind, "%s to %08x: %s" % (why, target, note))

    def inline_slot(self, pc):
        """The delay-slot instruction of the control instruction at pc -> (lines, ok)."""
        sa = pc + 4
        s = self.ctx.dec(sa)
        head = "/* %08x: %s */" % (sa, disasm(s))
        if s.kind in CTRL_SLOT:
            self.rep.abort(pc, "branch-in-delay-slot", "%08x: %s" % (sa, disasm(s)))
            return [head,
                    'rt_abort("branch in delay slot at %08x", %s); return;' % (sa, hexu(sa))], False
        return [head] + simple(s, self.rep, self.ctx), True

    # -- control flow ----------------------------------------------------------------------
    def nested_branch(self, i, paths):
        s = self.ctx.dec(i.pc + 4)
        body = ["{", "    int outer_ = %s;" % branch_cond(i),
                "    int inner_ = %s;" % branch_cond(s)]
        for taken, slot, target in paths:
            body.append("    if (outer_) {" if taken else "    } else {")
            # Do not inline another function or silently ignore another control transfer.
            if slot not in self.aset or self.ctx.dec(slot).kind in CTRL_SLOT:
                self.rep.abort(i.pc, "branch-in-delay-slot", "unsupported nested slot %08x" % slot)
                lines = ['rt_abort("unsupported nested branch slot at %08x"); return;' % slot]
            else:
                lines = ["/* nested delay slot %08x: %s */" % (slot, disasm(self.ctx.dec(slot)))]
                if taken and slot <= i.pc:
                    lines.append("rt_poll(c);")
                lines += simple(self.ctx.dec(slot), self.rep, self.ctx)
                lines += ["if (inner_) { %s }" % " ".join(self.jump_to(target, s.pc, "nested branch"))]
                lines += self.fall((slot + 4) & 0xFFFFFFFF, s.pc)
            body += _ind(lines, 2)
        body += ["    }", "}"]
        return body, False

    def control(self, i):
        pc, k = i.pc, i.kind
        paths = nested_paths(self.ctx, i)
        if paths:
            return self.nested_branch(i, paths)
        if k == "branch":
            cond = branch_cond(i)
            link = i.mn in ("bltzal", "bgezal")
            slot, ok = self.inline_slot(pc)
            if not ok:
                return slot, False
            tgt = i.target
            if link:
                # the link register is written whether or not the branch is taken
                tgt_lines = self._call_lines(tgt, pc)
                body = ["{"]
                if cond not in ("0", "1") and not _is_nop(self.ctx.dec(pc + 4)):
                    body.append("    int b_ = %s;" % cond)
                    c2 = "b_"
                else:
                    c2 = cond
                body += _ind(slot, 1)
                body.append("    c->r[31] = %s;" % hexu(pc + 8))
                if c2 != "0":
                    body.append("    if (%s) { %s }" % (c2, " ".join(tgt_lines)))
                body.append("}")
                return body, True
            jl = self.jump_to(tgt, pc, "branch")
            if cond == "0":
                return slot, True
            if cond == "1":
                return slot + jl, False  # unconditional: nothing falls through
            if _is_nop(self.ctx.dec(pc + 4)):
                return ["if (%s) { %s }" % (cond, " ".join(jl))], True
            return (["{", "    int b_ = %s;" % cond] + _ind(slot, 1)
                    + ["    if (b_) { %s }" % " ".join(jl), "}"]), True
        if k == "j":
            slot, ok = self.inline_slot(pc)
            if not ok:
                return slot, False
            return slot + self.jump_to(i.target, pc, "j"), False
        if k == "jal":
            slot, ok = self.inline_slot(pc)
            if not ok:
                return slot, False
            if 31 in reads(self.ctx.dec(pc + 4)):
                self.rep.link_in_slot.append((pc, disasm(self.ctx.dec(pc + 4))))
            return slot + ["c->r[31] = %s;" % hexu(pc + 8)] + self._call_lines(i.target, pc), True
        if k == "jalr":
            slot, ok = self.inline_slot(pc)
            if not ok:
                return slot, False
            if i.rd and i.rd in reads(self.ctx.dec(pc + 4)):
                self.rep.link_in_slot.append((pc, disasm(self.ctx.dec(pc + 4))))
            body = ["{", "    u32 t_ = %s;" % R(i.rs)] + _ind(slot, 1)
            if i.rd:
                body.append("    c->r[%d] = %s;" % (i.rd, hexu(pc + 8)))
            body += ["    rt_dispatch(c, t_);", "}"]
            return body, True
        if k == "jr":
            slot, ok = self.inline_slot(pc)
            if not ok:
                return slot, False
            if i.rs == 31:
                return slot + ["return;"], False
            body = ["{", "    u32 t_ = %s;" % R(i.rs)] + _ind(slot, 1)
            sw = self.switch_cases(i)
            if sw:
                body.append("    switch (t_) {")
                body += _ind(sw, 2)
                body.append("    }")
                self.rep.counts["switch"] += 1
            else:
                body += ["    rt_dispatch(c, t_);", "    return;"]
            body.append("}")
            return body, False
        raise AssertionError(k)

    def _call_lines(self, target, pc):
        if target in self.ctx.func_starts:
            return ["%s(c);" % fname(target)]
        self.bad_target(pc, target, "call")
        return ['rt_abort("call from %08x to %08x: not a function start", %s, %s); return;'
                % (pc, target, hexu(pc), hexu(target))]

    def switch_cases(self, i):
        tg = self.ctx.switches.get(i.pc)
        if not tg:
            return None
        lines = []
        for t in sorted(set(tg)):
            if t in self.aset or t in self.ctx.func_starts:
                lines.append("case %s:" % hexu(t))
                lines += ["    " + l for l in self.jump_to(t, i.pc, "switch")]
            else:
                self.rep.unresolved.append((i.pc, t, "switch target outside function"))
        lines += ["default:", '    rt_abort("switch at %08x: bad target %%08x", t_); return;' % i.pc]
        return lines

    # -- whole function --------------------------------------------------------------------
    def fall(self, nxt, pc):
        if nxt in self.aset:
            self.used.add(nxt)
            return ["goto L_%08x;" % nxt]
        if nxt in self.ctx.func_starts:
            return ["%s(c); return;" % fname(nxt)]
        self.rep.abort(pc, "falls-off", "execution falls through to %08x" % nxt)
        return ['rt_abort("%s falls through to %08x", %s); return;' % (fname(self.start), nxt,
                                                                       hexu(nxt))]

    def emit(self):
        ctx = self.ctx
        targets = set()
        for a in self.addrs:
            i = ctx.dec(a)
            for _taken, slot, target in nested_paths(ctx, i):
                targets.update((target, (slot + 4) & 0xFFFFFFFF))
            if i.kind == "branch" or i.kind == "j":
                targets.add(i.target)
            if i.kind == "jr" and a in ctx.switches:
                targets.update(ctx.switches[a])
        if self.entries:
            targets.update(self.entries)  # every member start is an entry label
            self.used.update(self.entries)
        if self.resume:
            targets.update(self.resume)  # every resume site is an entry label
            self.used.update(self.resume)
        body = []
        pending = None
        for a in self.addrs:
            i = ctx.dec(a)
            prev_ctrl = (a - 4) in self.aset and ctx.dec(a - 4).kind in CTRL_SLOT
            if prev_ctrl and a not in targets:
                continue  # emitted inline as the delay slot
            if pending is not None and pending[0] != a:
                body.append("    /* flows on to %08x */" % pending[0])
                body += _ind(self.fall(*pending), 1)
            pending = None
            body.append("\0L_%08x" % a)
            body.append("    /* %08x: %s */" % (a, disasm(i)))
            if i.kind in CTRL_SLOT:
                lines, flows = self.control(i)
                body += _ind(lines, 1)
                if flows:
                    pending = (a + 8, a)
            else:
                lines = simple(i, self.rep, self.ctx)
                body += _ind(lines, 1)
                if i.kind != "unk":
                    pending = (a + 4, a)
        if pending is not None:
            body.append("    /* flows on to %08x */" % pending[0])
            body += _ind(self.fall(*pending), 1)
        out = []
        blocks = {}
        if ctx.instrument:
            emitted = [int(l[3:], 16) for l in body if l.startswith("\0")]
            # The not-taken path after a conditional branch is its own block, so a branch that
            # is always taken leaves its fall-through block uncovered. Degenerate always/never
            # branches and links have no separate path.
            fall_blocks = set()
            for a in self.addrs:
                i = ctx.dec(a)
                if (i.kind == "branch" and i.mn not in ("bltzal", "bgezal")
                        and branch_cond(i) not in ("0", "1") and not nested_paths(ctx, i)
                        and not ((a - 4) in self.aset and ctx.dec(a - 4).kind in CTRL_SLOT)):
                    fall_blocks.add(a + 8)
            labels = sorted({a for a in emitted if a in self.used or a in fall_blocks} | {self.start})
            blocks = {a: n for n, a in enumerate(labels)}
            ctx.cover_blocks[self.start] = len(blocks)
            if self.start not in self.used:
                out.append("    RT_COVER(%s, 0);" % hexu(self.start))
        for l in body:
            if l.startswith("\0"):
                lab = l[1:]
                a = int(lab[2:], 16)
                if a in self.used:
                    out.append(lab + ":;")
                if ctx.instrument and a in blocks and (a in self.used or a != self.start):
                    out.append("    RT_COVER(%s, %d);" % (hexu(self.start), blocks[a]))
            else:
                out.append(l)
        if self.resume:
            head = ["static void fr_%08x(Cpu *c, u32 site) {" % self.start, "    switch (site) {"]
            head += ["    case %s: goto L_%08x;" % (hexu(s), s) for s in self.resume]
            head += ['    default: rt_abort("fr_%08x: %%08x is not a resume site", site); return;'
                     % self.start, "    }"]
            return "\n".join(head + out) + "\n}\n"
        if self.entries:
            head = ["static void r_%08x(Cpu *c, int entry) {" % self.start, "    switch (entry) {"]
            head += ["    case %d: goto L_%08x;" % (k, e) for k, e in enumerate(self.entries)]
            head += ['    default: rt_abort("region r_%08x: bad entry %%d", entry); return;'
                     % self.start, "    }"]
            wrap = ["void %s(Cpu *c) { %sr_%08x(c, %d); }"
                    % (fname(e), ("RT_ENTRY(%s, c); " % hexu(e)) if ctx.instrument else "",
                       self.start, k)
                    for k, e in enumerate(self.entries)]
            return "\n".join(head + out) + "\n}\n\n" + "\n".join(wrap) + "\n"
        if ctx.instrument:
            out.insert(0, "    RT_ENTRY(%s, c);" % hexu(self.start))
        return "void %s(Cpu *c) {\n%s\n}\n" % (fname(self.start), "\n".join(out))


def _is_nop(i):
    return i.word == 0


def hazards(ctx, addrs, rep):
    aset = set(addrs)
    for a in addrs:
        i = ctx.dec(a)
        d = load_dest(i)
        if not d:
            continue
        if (a - 4) in aset and ctx.dec(a - 4).kind in CTRL_SLOT:
            continue  # in a delay slot: the next executed instruction is the branch target
        try:
            n = ctx.dec(a + 4)
        except KeyError:
            continue
        r = reads(n)
        if i.mn in ("lwl", "lwr") and n.mn in ("lwl", "lwr") and n.rt == i.rt and n.rs != n.rt:
            r.discard(n.rt)  # lwl/lwr pair: the second merges into the first's result
        if d in r:
            rep.hazards.append((a, REGS[d], a + 4))


def count_ops(ctx, addrs, rep):
    for a in addrs:
        i = ctx.dec(a)
        rep.words += 1
        if i.kind == "alu" and i.mn in ("add", "addi", "sub"):
            rep.counts[i.mn] += 1


def translate_function(ctx, start, addrs):
    ctx.report.functions += 1
    count_ops(ctx, addrs, ctx.report)
    hazards(ctx, addrs, ctx.report)
    return FuncEmitter(ctx, start, addrs).emit()


def jump_targets(ctx, addrs):
    """Every address a branch/j/switch in this body can transfer to (calls excluded)."""
    aset = set(addrs)
    out = set()
    for a in addrs:
        if (a - 4) in aset and ctx.dec(a - 4).kind in CTRL_SLOT:
            continue  # delay slot of the previous instruction
        i = ctx.dec(a)
        paths = nested_paths(ctx, i)
        if paths:
            for _taken, slot, target in paths:
                out.update((target, (slot + 4) & 0xFFFFFFFF))
            continue
        if i.kind == "branch" and i.mn not in ("bltzal", "bgezal") or i.kind == "j":
            out.add(i.target)
        elif i.kind == "jr" and i.rs != 31 and a in ctx.switches:
            out.update(ctx.switches[a])
    return out


def find_regions(ctx, funcs, hle):
    """Union-find over the translated functions: A and B join when a branch/j/switch case in
    one targets the interior (not the start) of the other.  HLE functions never join.
    -> sorted list of sorted start lists, only clusters of 2+ members."""
    parent = {s: s for s in funcs if s not in hle}

    def find(x):
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x
    for s in sorted(parent):
        for t in jump_targets(ctx, funcs[s]):
            b = ctx.owner.get(t)
            if b is None or b == s or b not in parent or t == b:
                continue
            ra, rb = find(s), find(b)
            if ra != rb:
                parent[max(ra, rb)] = min(ra, rb)
    groups = {}
    for s in parent:
        groups.setdefault(find(s), []).append(s)
    return sorted(sorted(g) for g in groups.values() if len(g) > 1)


def translate_region(ctx, members, funcs):
    """One static multi-entry C function for several Ghidra 'functions' that branch into each
    other's interiors, plus a f_<start> wrapper per member."""
    addrs = sorted(a for m in members for a in funcs[m])
    for m in members:
        ctx.report.functions += 1
        count_ops(ctx, funcs[m], ctx.report)
        hazards(ctx, funcs[m], ctx.report)
    ctx.report.regions.append(list(members))
    return FuncEmitter(ctx, members[0], addrs, list(members)).emit()


def translate_resume(ctx, start, addrs, sites):
    """fr_<start>(c, site): the same translated body as f_<start> (or r_<start> for a region),
    entered at the instruction after a call's delay slot. Save states (docs/SAVESTATES.md, D3/D7)
    use it to continue a guest frame whose call was in progress when the state was saved. Pass a
    ctx with its own Report and instrument=False: this body must not change the report or the
    coverage tables of the normal build."""
    return FuncEmitter(ctx, start, addrs, resume=sorted(sites)).emit()


def hle_stub(start, name):
    return "void %s(Cpu *c) { hle_%s(c); }\n" % (fname(start), name)


FUNCS_H_HELPERS = r"""
/* Little-endian unaligned access (R3000 lwl/lwr/swl/swr) on the aligned containing word. */
static inline u32 rt_lwl(u32 old, u32 a) {
    u32 k = a & 3u, w = mem_r32(a & ~3u);
    return (old & (0x00FFFFFFu >> (8u * k))) | (w << (24u - 8u * k));
}
static inline u32 rt_lwr(u32 old, u32 a) {
    u32 k = a & 3u, w = mem_r32(a & ~3u);
    return (old & ~(0xFFFFFFFFu >> (8u * k))) | (w >> (8u * k));
}
static inline void rt_swl(u32 a, u32 v) {
    u32 k = a & 3u, p = a & ~3u, w = mem_r32(p);
    u32 m = 0xFFFFFFFFu >> (24u - 8u * k);
    mem_w32(p, (w & ~m) | (v >> (24u - 8u * k)));
}
static inline void rt_swr(u32 a, u32 v) {
    u32 k = a & 3u, p = a & ~3u, w = mem_r32(p);
    mem_w32(p, (w & ~(0xFFFFFFFFu << (8u * k))) | (v << (8u * k)));
}
static inline void rt_mult(Cpu *c, u32 a, u32 b) {
    s64 p = (s64)(s32)a * (s64)(s32)b;
    c->lo = (u32)p;
    c->hi = (u32)((u64)p >> 32);
}
static inline void rt_multu(Cpu *c, u32 a, u32 b) {
    u64 p = (u64)a * (u64)b;
    c->lo = (u32)p;
    c->hi = (u32)(p >> 32);
}
/* R3000 results for the cases that trap or are undefined elsewhere. */
static inline void rt_div(Cpu *c, u32 a, u32 b) {
    if (b == 0u) {
        c->lo = ((s32)a >= 0) ? 0xFFFFFFFFu : 1u;
        c->hi = a;
    } else if (a == 0x80000000u && b == 0xFFFFFFFFu) {
        c->lo = 0x80000000u;
        c->hi = 0u;
    } else {
        c->lo = (u32)((s32)a / (s32)b);
        c->hi = (u32)((s32)a % (s32)b);
    }
}
static inline void rt_divu(Cpu *c, u32 a, u32 b) {
    if (b == 0u) {
        c->lo = 0xFFFFFFFFu;
        c->hi = a;
    } else {
        c->lo = a / b;
        c->hi = a % b;
    }
}
"""
