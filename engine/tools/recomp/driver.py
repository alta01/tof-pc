"""Glue: Ghidra CSVs + EXE words -> generated C files + report.

Instrumentation (opt-in, `instrument=True` on translate_all / recompile; default off and then every
generated file is byte-identical to an uninstrumented build): see tools/recomp/emit.py for the
RT_ENTRY / RT_COVER statements.  The per-function basic-block counts are emitted as an extra
generated file recomp_cover.c holding a sorted table and these functions (declared in funcs.h
under #ifdef RT_INSTRUMENT):
    u32 rt_cover_blocks(u32 func);    block count of the function starting at func, 0 if unknown
    u32 rt_cover_nfuncs(void);        number of instrumented functions
    u32 rt_cover_func_at(u32 index);  function start by ascending index (0 <= index < nfuncs)
Block indices passed to RT_COVER(func, n) satisfy 0 <= n < rt_cover_blocks(func).
HLE stubs and handwritten replacement adapters carry no instrumentation.
"""
import csv
import os
import re

from . import emit
from . import mips
from .ghidra import load_listing, load_jumps, load_symbols, build_functions

PER_FILE = 200


class Result:
    def __init__(self):
        self.files = {}      # file name -> text
        self.report = None
        self.starts = []     # sorted function start addresses (dispatch table)
        self.notes = []      # extra_switches overrides applied (also in report.txt)


def load_hle(path):
    """address,name csv -> {addr: name}; a missing file means no overrides."""
    out = {}
    if not path or not os.path.exists(path):
        return out
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            a = (r.get("address") or "").strip()
            n = (r.get("name") or "").strip()
            if a and n:
                out[int(a, 16)] = n
    return out


_C_IDENT = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


# The switch each hook's f_<a> tests (assist.csv column "gate", default "on"). A whitelist, because the
# value becomes C code: "on" = platforming assist (E6), "dev_mode" = developer mode (launcher row), "maya" = Maya on
# the select screen (--maya; native/maya.c), "models" = the model swaps of Maya mode and Rue's costume (native/models.c:
# models_on() is g_assist.maya || g_assist.rue_costume, or a swap made earlier in the run). "dress" = the Christmas
# costumes (native/dress.c). "ram8" = the larger-RAM heap (plan 009 D2): ASSIST_RAM8 (native/assist.h) is the
# compile-time RT_RAM_SIZE != 0x200000u, so it is never on in a 2 MB build. A ram8 row is wrapped only in the ram8
# tree (recompile with ram_edge_path, `--ram-edge`); every other tree skips it, so the default tree stays byte-identical.
# "air_form" = Rue changes form in mid-air. "bundles" = any mod that changes the size of a character bundle.
ASSIST_GATES = {"on": "g_assist.on", "dev_mode": "g_assist.dev_mode", "maya": "g_assist.maya", "models": "models_on()",
                "dress": "dress_on()", "ram8": "ASSIST_RAM8", "air_form": "g_assist.air_form",
                "bundles": "(models_on() || dress_on())"}


def _assist_rows(path, ram8=False):
    """(addr, name, gate) per row of native/assist.csv; see load_assist. Rows with gate "ram8" are validated
    but returned only when ram8 is true."""
    out = []
    if not path or not os.path.exists(path):
        return out
    seen = set()
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            a = (r.get("address") or "").strip()
            n = (r.get("name") or "").strip()
            g = (r.get("gate") or "").strip() or "on"
            if not a and not n:
                continue
            if not a or not n or not _C_IDENT.match(n):
                raise ValueError("assist.csv: bad row %r" % (r,))
            if g not in ASSIST_GATES:
                raise ValueError("assist.csv: unknown gate %r (want %s)" % (g, ", ".join(sorted(ASSIST_GATES))))
            addr = int(a, 16)
            if addr in seen:
                raise ValueError("assist.csv: %08x listed twice" % addr)
            seen.add(addr)
            if g == "ram8" and not ram8:
                continue
            out.append((addr, n, g))
    return out


def load_assist(path, ram8=False):
    """native/assist.csv (address,name[,gate]): runtime-toggled hooks. A missing file (or path None) means no
    hooks. Strict, because a typo here changes game code: a row without both fields, a name that is not a C
    identifier, a gate not in ASSIST_GATES or a repeated address raises. Returns {addr: name}.
    ram8: include the gate "ram8" rows (the ram8 tree only; see ASSIST_GATES)."""
    return {a: n for a, n, _g in _assist_rows(path, ram8)}


def load_assist_gates(path, ram8=False):
    """{addr: gate} for the rows of native/assist.csv (gate "on" when the column is absent or empty)."""
    return {a: g for a, _n, g in _assist_rows(path, ram8)}


def load_ram_edge(path):
    """native/ram_edge.csv (address,why): the game's `lui rX, 0x8020` pointer bounds that the ram8 tree emits as
    the end of guest RAM (plan 009 D3; emit.RAM_EDGE_EXPR). Strict, because each row changes game code: a row
    without both fields, an address that is not word aligned or a repeated address raises. A missing file raises
    too (the option names it explicitly). Returns {addr: why}."""
    out = {}
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            a = (r.get("address") or "").strip()
            why = (r.get("why") or "").strip()
            if not a and not why:
                continue
            if not a or not why:
                raise ValueError("ram_edge.csv: bad row %r" % (r,))
            addr = int(a, 16)
            if addr & 3:
                raise ValueError("ram_edge.csv: %08x is not word aligned" % addr)
            if addr in out:
                raise ValueError("ram_edge.csv: %08x listed twice" % addr)
            out[addr] = why
    return out


def check_ram_edge(ctx, ram_edge):
    """Refuse a listed address whose instruction is not `lui rX, 0x8020` (before translating)."""
    for a in sorted(ram_edge):
        try:
            i = ctx.dec(a)
        except (KeyError, IndexError):
            raise ValueError("ram_edge.csv: %08x (%s) is outside the EXE" % (a, ram_edge[a]))
        if i.mn != "lui" or i.uimm != emit.RAM_EDGE_IMM:
            raise ValueError("ram_edge.csv: %08x (%s) is `%s`, not `lui rX, 0x%x`"
                             % (a, ram_edge[a], mips.disasm(i), emit.RAM_EDGE_IMM))


def load_resume(path):
    """native/resume_sites.csv (site,why): the call-return sites that get a save-state resume entry
    (plan 002 D7). A missing file (or path None) means none. Strict, because the list decides where
    a save may be taken: a row without both fields, a site that is not word aligned or a repeated
    site raises."""
    out = {}
    if not path or not os.path.exists(path):
        return out
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            a = (r.get("site") or "").strip()
            why = (r.get("why") or "").strip()
            if not a and not why:
                continue
            if not a or not why:
                raise ValueError("resume_sites.csv: bad row %r" % (r,))
            site = int(a, 16)
            if site & 3:
                raise ValueError("resume_sites.csv: %08x is not word aligned" % site)
            if site in out:
                raise ValueError("resume_sites.csv: %08x listed twice" % site)
            out[site] = why
    return out


def prologue(dec, start):
    """(frame size, ra offset) of the function at start, read from the instructions before its first control
    transfer and that transfer's delay slot: the stack adjustment -N gives N, the store of ra at off(sp) gives off.
    0 = no frame, -1 = ra not saved there. dec(pc) decodes one instruction (KeyError past the text)."""
    size, off, pc, stop = 0, -1, start, None
    for _ in range(64):
        try:
            i = dec(pc)
        except KeyError:
            break
        if i.mn == "addiu" and i.rs == 29 and i.rt == 29 and i.imm < 0 and not size:
            size = -i.imm
        if i.mn == "sw" and i.rt == 31 and i.rs == 29 and off < 0:
            off = i.imm
        if stop is not None and pc == stop:
            break
        if i.kind in emit.CTRL_SLOT:
            stop = pc + 4
        pc += 4
    return size, off


def make_resume(ctx, funcs, region_of, assist, sites):
    """recomp_resume.c: one fr_<unit>(c, site) per function (or multi-entry region) holding a listed
    site, and rt_dispatch_resume / rt_resume_listed over a sorted site table. `ctx` must be a fresh
    emit.Ctx with instrument=False, so the normal build's report and coverage are untouched.
    A site that is not the return address of a jal / jalr ra / bltzal / bgezal inside a translated
    function, or that lies in an assist-hooked function, raises."""
    units, frames = {}, {}
    for s in sorted(sites):
        call = s - 8
        fn = ctx.owner.get(call)
        if fn is None or fn in ctx.hle:
            raise ValueError("resume site %08x: the call at %08x is not in a translated function" % (s, call))
        if fn in assist:
            raise ValueError("resume site %08x is in assist-hooked function %08x (%s): resuming its body "
                             "would skip the hook" % (s, fn, assist[fn]))
        unit = region_of.get(fn, [fn])
        if unit[0] not in units:
            units[unit[0]] = (sorted(a for m in unit for a in funcs[m]), [])
        addrs, lst = units[unit[0]]
        aset = set(addrs)
        if call + 4 not in aset or s not in aset:
            raise ValueError("resume site %08x: the call's delay slot or the site is outside function %08x"
                             % (s, fn))
        i = ctx.dec(call)
        if not (i.kind == "jal" or (i.kind == "jalr" and i.rd == 31)
                or (i.kind == "branch" and i.mn in ("bltzal", "bgezal"))):
            raise ValueError("resume site %08x: %08x is not a call (%s)" % (s, call, mips.disasm(i)))
        if (call - 4) in aset and ctx.dec(call - 4).kind in emit.CTRL_SLOT:
            raise ValueError("resume site %08x: the call at %08x is in a delay slot" % (s, call))
        lst.append(s)
        frames[s] = (fn,) + prologue(ctx.dec, fn)
    bodies = [emit.translate_resume(ctx, u, units[u][0], units[u][1]) for u in sorted(units)]
    unit_of = {s: u for u in units for s in units[u][1]}
    rows = ",\n".join("    {0x%08xu, fr_%08x, 0x%08xu, %d, %d}" % ((s, unit_of[s]) + frames[s])
                      for s in sorted(unit_of))
    return ("/* GENERATED by tools/recomp. Translated game code: never commit.\n"
            " * Save-state resume entries for native/resume_sites.csv (docs/SAVESTATES.md, plan 002 D3/D7).\n"
            " * rt_dispatch_resume(c, site): continue the guest frame whose call returns to `site`, through\n"
            " * the translated body, and return 1 once that frame returns; 0 if the site is not listed.\n"
            " * rt_resume_listed(site): 1 if the site has a resume entry.\n"
            " * rt_resume_frame(site, &fn, &size, &ra_off): the function holding the call and its frame, read\n"
            " * from its prologue (size 0 = no frame, ra_off -1 = ra not saved there); a save unwinds with it. */\n"
            '#include "funcs.h"\n\n'
            "int rt_dispatch_resume(Cpu *c, u32 site);\nint rt_resume_listed(u32 site);\n"
            "int rt_resume_frame(u32 site, u32 *fn, s32 *size, s32 *ra_off);\n\n"
            + "\n".join(bodies) + r'''
typedef void (*fr_t)(Cpu *, u32);
static const struct { u32 site; fr_t f; u32 fn; s32 size, ra_off; } rtab[] = {
%s
};

static int resume_find(u32 site) {
    u32 lo = 0, hi = (u32)(sizeof rtab / sizeof rtab[0]);
    while (lo < hi) {
        u32 mid = (lo + hi) / 2u;
        if (rtab[mid].site == site) return (int)mid;
        if (rtab[mid].site < site) lo = mid + 1u; else hi = mid;
    }
    return -1;
}

int rt_resume_listed(u32 site) { return resume_find(site) >= 0; }

int rt_dispatch_resume(Cpu *c, u32 site) {
    int k = resume_find(site);
    if (k < 0) return 0;
    rtab[k].f(c, site);
    return 1;
}

int rt_resume_frame(u32 site, u32 *fn, s32 *size, s32 *ra_off) {
    int k = resume_find(site);
    if (k < 0) return 0;
    *fn = rtab[k].fn;
    *size = rtab[k].size;
    *ra_off = rtab[k].ra_off;
    return 1;
}
''' % rows)


def assist_wrapper(start, name, gate="on"):
    """The hooked f_<a>: the row's switch (ASSIST_GATES) picks the hook or the original (o_<a>)."""
    return ("void f_%08x(Cpu *c) { if (%s) assist_%s(c, o_%08x); else o_%08x(c); }\n"
            % (start, ASSIST_GATES[gate], name, start, start))


def exe_getword(exe):
    words = exe.words()
    base = exe.t_addr

    def getword(a):
        i = (a - base) >> 2
        if a & 3 or not 0 <= i < len(words):
            raise KeyError(a)
        return words[i]
    return getword


def discover_body(getword, start, limit=2048):
    """Word addresses of the function that starts at `start` and is missing from Ghidra's export.
    Linear walk: a branch or j target inside the function extends the end; the function ends at
    the first `jr ra` (plus its delay slot) at or beyond every target seen so far. Anything not
    provably a plain function (unknown encoding, no end within `limit` words) raises."""
    addrs, far, pc = [], start, start
    while len(addrs) < limit:
        ins = mips.decode(getword(pc), pc)
        if ins.kind == "unk":
            raise ValueError("extra function %08x: undecodable word at %08x" % (start, pc))
        addrs.append(pc)
        if ins.kind in ("branch", "j") and ins.target is not None and start <= ins.target < pc + 0x1000:
            far = max(far, ins.target)
        if ins.kind == "jr" and ins.rs == 31 and pc + 8 > far:
            addrs.append(pc + 4)
            return addrs
        pc += 4
    raise ValueError("extra function %08x: no end within %d words" % (start, limit))


def load_extra(path, getword, funcs):
    """native/extra_funcs.csv (address,name,why[,replaces]): functions that Ghidra's seeding missed because
    the game reaches them only through a lui/addiu-built pointer. Each is added to `funcs`.
    replaces: the exported function that is the same one started too late (Ghidra put the first words outside it).
    It is dropped for the new start, and only if the new body is some unlisted words followed by exactly its body."""
    if not path or not os.path.exists(path):
        return
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            a = int((r.get("address") or "").strip(), 16)
            if a in funcs:
                raise ValueError("extra function %08x is already in the Ghidra export" % a)
            body = discover_body(getword, a)
            if r.get("replaces"):
                late = int(r["replaces"], 16)
                if late not in funcs:
                    raise ValueError("extra function %08x replaces %08x, which is not exported" % (a, late))
                if not a < late or [w for w in body if w >= late] != funcs[late]:
                    raise ValueError("extra function %08x does not end with exactly the body of %08x" % (a, late))
                del funcs[late]
            owned = {x for v in funcs.values() for x in v}
            if any(w in owned for w in body):
                raise ValueError("extra function %08x overlaps an exported function" % a)
            funcs[a] = body


def load_extra_ranges(path, getword, funcs):
    """native/extra_ranges.csv (function,start,end,why): code that belongs to an exported function
    but that Ghidra never disassembled (the cases of a jump table it did not resolve). The words
    [start, end) are added to funcs[function]; every word must decode and be unowned."""
    if not path or not os.path.exists(path):
        return
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            fn, a, b = (int(r[k].strip(), 16) for k in ("function", "start", "end"))
            if fn not in funcs:
                raise ValueError("extra range for %08x: not an exported function" % fn)
            owned = {x for v in funcs.values() for x in v}
            for pc in range(a, b, 4):
                if pc in owned:
                    raise ValueError("extra range %08x-%08x: %08x is already listed" % (a, b, pc))
                if mips.decode(getword(pc), pc).kind == "unk":
                    raise ValueError("extra range %08x-%08x: undecodable word at %08x" % (a, b, pc))
            funcs[fn] = sorted(set(funcs[fn]) | set(range(a, b, 4)))


def load_extra_switches(path, getword, switches, funcs, notes=None):
    """native/extra_switches.csv (jr,table,count,targets,why[,override]): jump tables Ghidra did not
    resolve (or resolved wrongly). The jr at `jr` dispatches through `count` consecutive words at
    `table`; each is a target. Or, for a jr through a register built by lui/addiu (no table in
    memory), a space-separated hex list in `targets` (word aligned, mutually exclusive with
    table/count); such a row is always announced in `notes`. A site Ghidra already resolved is refused unless its row says override=yes;
    then the row replaces Ghidra's targets and a line naming the site and the replaced targets is
    appended to `notes`. Every target must lie in the body of the function (`funcs`) that owns the
    jr, or be a function start, else the row is refused by name."""
    if not path or not os.path.exists(path):
        return
    owner = {}
    for s, ad in funcs.items():
        for x in ad:
            owner[x] = s
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            jr = int(r["jr"].strip(), 16)
            override = (r.get("override") or "").strip().lower() == "yes"
            tcol = (r.get("targets") or "").strip()
            table_s = (r.get("table") or "").strip()
            count_s = (r.get("count") or "").strip()
            if tcol:
                # explicit-targets form: the jr target is a register built by lui/addiu pairs, no
                # table exists in memory. Mutually exclusive with table/count.
                if table_s or count_s:
                    raise ValueError("extra switch at %08x: targets is mutually exclusive with table/count"
                                     % jr)
                targets = sorted({int(t, 16) for t in tcol.split()})
                odd = [t for t in targets if t & 3]
                if odd:
                    raise ValueError("extra switch at %08x: target(s) %s not word aligned"
                                     % (jr, " ".join("%08x" % t for t in odd)))
                table = None
            else:
                if not table_s or not count_s:
                    raise ValueError("extra switch at %08x: needs targets, or table and count" % jr)
                table = int(table_s, 16)
                count = int(count_s)
                targets = sorted({getword(table + 4 * i) for i in range(count)})
            if jr in switches and not override:
                raise ValueError("extra switch at %08x is already resolved by Ghidra" % jr)
            fn = owner.get(jr)
            if fn is None:
                raise ValueError("extra switch at %08x: the jr is not inside any function" % jr)
            bad = [t for t in targets if t not in funcs[fn] and t not in funcs]
            if bad:
                raise ValueError("extra switch at %08x: target(s) %s outside function %08x"
                                 % (jr, " ".join("%08x" % t for t in bad), fn))
            src = "explicit targets" if table is None else "table %08x" % table
            if jr in switches:
                msg = ("extra switch override at %08x: replaced Ghidra targets [%s] with %s [%s]"
                       % (jr, " ".join("%08x" % t for t in sorted(set(switches[jr]))), src,
                          " ".join("%08x" % t for t in targets)))
                if notes is not None:
                    notes.append(msg)
            elif table is None and notes is not None:
                notes.append("extra switch at %08x: explicit targets [%s] (no table in memory)"
                             % (jr, " ".join("%08x" % t for t in targets)))
            switches[jr] = targets


def collect_switches(jumps):
    sw = {}
    for frm, to, typ in jumps:
        if typ == "COMPUTED_JUMP":
            sw.setdefault(frm, []).append(to)
    return sw


def translate_all(getword, funcs, hle, switches, rt_include="rt.h", per_file=PER_FILE,
                  symbols=None, text_range=None, cluster=True, replacements=None,
                  instrument=False, assist=None, resume=None, assist_gates=None, ram_edge=None):
    """funcs: {start: [word addrs]}.  Returns a Result.
    resume: {site: why} (load_resume). When non-empty, recomp_resume.c is added (make_resume); every
    other file is byte-identical to a build without it.
    assist: {start: name} (load_assist). Each listed function's implementation, the translated body or the
    decomp replacement adapter, whichever this build uses, is emitted as o_<a>, and f_<a> becomes
    assist_wrapper(). A listed address that is HLE, a region member or not a function start raises."""
    res = Result()
    assist = assist or {}
    assist_gates = assist_gates or {}
    rep = emit.Report()
    res.report = rep
    starts = set(funcs) | set(hle)
    rep.hle_not_func = sorted(a for a in hle if a not in funcs)
    owner = {a: s for s, ad in funcs.items() for a in ad}
    ctx = emit.Ctx(getword, starts, hle, switches, rep, owner, text_range, instrument, ram_edge)
    check_ram_edge(ctx, ctx.ram_edge)
    order = sorted(starts)
    regions = emit.find_regions(ctx, funcs, hle) if cluster else []
    region_of = {m: g for g in regions for m in g}
    replacements = replacements or {}
    if replacements:
        from tools.decomp.inventory import analyze
        eligible = {int(row['address'], 16) for row in analyze(getword, funcs, hle, switches=switches) if row['eligible']}
        bad = (set(replacements) - eligible) | (set(replacements) & set(region_of))
        if bad:
            raise ValueError('replacement is not an eligible standalone function: ' + ', '.join('%08x' % a for a in sorted(bad)))
    for a in sorted(assist):  # fail closed: only a plain standalone function can be wrapped
        if a in hle:
            raise ValueError("assist hook %08x (%s) is an HLE function" % (a, assist[a]))
        if a not in funcs:
            raise ValueError("assist hook %08x (%s) is not a function start" % (a, assist[a]))
        if a in region_of:
            raise ValueError("assist hook %08x (%s) is a member of multi-entry region r_%08x"
                             % (a, assist[a], region_of[a][0]))
    chunks = []
    cur = []
    hle_names = set()
    for s in order:
        if s in replacements:
            replacement = replacements[s]
            # The adapter retains f_<address>, so direct calls and dispatch agree.
            source = str(replacement['source']).replace('\\', '/')
            if '"' in source or '\n' in source:
                raise ValueError('invalid replacement source path')
            # Each handwritten file gets its own translation unit. Static helper
            # names and preprocessor definitions must not leak between workers.
            if s in assist:
                body = ('void o_%08x(Cpu *c) { %s(c); }\n' % (s, replacement['symbol'])
                        + assist_wrapper(s, assist[s], assist_gates.get(s, "on")))
            else:
                body = 'void f_%08x(Cpu *c) { %s(c); }\n' % (s, replacement['symbol'])
            res.files['recomp_decomp_%08x.c' % s] = (
                '/* GENERATED replacement adapter. */\n#include "funcs.h"\n'
                '#include "%s"\n%s' % (source, body))
        elif s in hle:
            cur.append(emit.hle_stub(s, hle[s]))
            hle_names.add(hle[s])
            rep.hle += 1
        elif s in region_of:
            if s == region_of[s][0]:
                cur.append(emit.translate_region(ctx, region_of[s], funcs))
        elif s in assist:
            text = emit.translate_function(ctx, s, funcs[s])
            head = "void f_%08x(Cpu *c) {\n" % s
            if not text.startswith(head):
                raise ValueError("assist hook %08x: unexpected function header" % s)
            cur.append("void o_%08x(Cpu *c) {\n" % s + text[len(head):]
                       + assist_wrapper(s, assist[s], assist_gates.get(s, "on")))
        else:
            cur.append(emit.translate_function(ctx, s, funcs[s]))
        if len(cur) >= per_file:
            chunks.append(cur)
            cur = []
    if cur:
        chunks.append(cur)
    for n, ch in enumerate(chunks):
        res.files["recomp_%03d.c" % n] = (
            '/* GENERATED by tools/recomp. Translated game code: never commit. */\n'
            '#include "funcs.h"\n\n' + "\n".join(ch))
    res.starts = order
    # switch bookkeeping: which computed jumps became local switches
    handled = set()
    for s in order:
        if s in hle:
            continue
        for a in funcs[s]:
            i = ctx.dec(a)
            if i.kind == "jr" and a in switches and i.rs != 31:
                handled.add(a)
    rep.switch_froms = handled
    for frm in sorted(switches):
        if frm not in handled:
            rep.unresolved.append((frm, switches[frm][0], "COMPUTED_JUMP not at a translated jr"))
    missed = sorted(set(ctx.ram_edge) - ctx.ram_edge_hit)
    if missed:  # e.g. an HLE function, a decomp replacement or no listing body: the bound would stay 2 MB
        raise ValueError("ram_edge.csv: %s never emitted (%s)"
                         % (", ".join("%08x" % a for a in missed), "; ".join(ctx.ram_edge[a] for a in missed)))
    res.files["funcs.h"] = make_funcs_h(order, hle, hle_names, rt_include, instrument, assist)
    if instrument:
        res.files["recomp_cover.c"] = make_cover(ctx.cover_blocks)
    res.files["dispatch.c"] = make_dispatch(order)
    if resume:
        rctx = emit.Ctx(getword, starts, hle, switches, emit.Report(), owner, text_range, False, ram_edge)
        res.files["recomp_resume.c"] = make_resume(rctx, funcs, region_of, assist, resume)
    res.files["report.txt"] = make_report(res, funcs, symbols or {}, hle)
    return res


def make_cover(blocks):
    rows = ",\n".join("    {0x%08xu, %du}" % (a, blocks[a]) for a in sorted(blocks))
    return r'''/* GENERATED by tools/recomp (instrumented build). Basic-block count per function. */
#include "funcs.h"

static const struct { u32 f; u32 n; } cover_tab[] = {
%s
};
#define NF (sizeof cover_tab / sizeof cover_tab[0])

u32 rt_cover_nfuncs(void) { return (u32)NF; }
u32 rt_cover_func_at(u32 i) { return i < NF ? cover_tab[i].f : 0u; }
u32 rt_cover_blocks(u32 func) {
    u32 lo = 0, hi = (u32)NF;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2u;
        if (cover_tab[mid].f == func) return cover_tab[mid].n;
        if (cover_tab[mid].f < func) lo = mid + 1u; else hi = mid;
    }
    return 0u;
}
''' % rows


def make_funcs_h(order, hle, hle_names, rt_include, instrument=False, assist=None):
    out = ["/* GENERATED by tools/recomp. */", "#ifndef TOF_FUNCS_H", "#define TOF_FUNCS_H", "",
           '#include "%s"' % rt_include, emit.FUNCS_H_HELPERS]
    out += ["void f_%08x(Cpu *c);" % a for a in order]
    out.append("")
    out += ["void hle_%s(Cpu *c);" % n for n in sorted(hle_names)]
    if assist:  # only a hooked build needs native/assist.h (g_assist, the hooks)
        out += ["", '#include "assist.h"']
        out += ["void o_%08x(Cpu *c);" % a for a in sorted(assist)]
        out += ["void assist_%s(Cpu *c, AssistOrig orig);" % n for n in sorted(set(assist.values()))]
    if instrument:
        out += ["", "#ifdef RT_INSTRUMENT", "u32 rt_cover_blocks(u32 func);",
                "u32 rt_cover_nfuncs(void);", "u32 rt_cover_func_at(u32 index);", "#endif"]
    out += ["", "#endif", ""]
    return "\n".join(out)


def make_dispatch(order):
    rows = ",\n".join("    {0x%08xu, f_%08x}" % (a, a) for a in order)
    return r'''/* GENERATED by tools/recomp. rt_dispatch: call the function that starts at addr.
 * KUSEG (0x0...) and KSEG1 (0xA...) aliases of a KSEG0 address are folded to KSEG0.
 * A miss on exactly the BIOS vectors 0xA0/0xB0/0xC0 goes to rt_bios(c, vector); any other miss
 * aborts. */
#include "funcs.h"

typedef void (*fn_t)(Cpu *);
static const struct { u32 a; fn_t f; } tab[] = {
%s
};

void rt_dispatch(Cpu *c, u32 addr) {
    u32 key = addr;
    u32 lo = 0, hi = (u32)(sizeof tab / sizeof tab[0]);
    if ((key & 0xE0000000u) == 0u || (key & 0xE0000000u) == 0xA0000000u)
        key = (key & 0x1FFFFFFFu) | 0x80000000u;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2u;
        if (tab[mid].a == key) { tab[mid].f(c); return; }
        if (tab[mid].a < key) lo = mid + 1u; else hi = mid;
    }
    /* PsyQ BIOS stubs jump to the A0/B0/C0 vectors (any segment) with the function number in t1. */
    switch (addr & 0x1FFFFFFFu) {
    case 0xA0u: case 0xB0u: case 0xC0u: rt_bios(c, addr & 0x1FFFFFFFu); return;
    default: break;
    }
    rt_abort("rt_dispatch: no function at %%08x", addr);
}
''' % rows


def make_report(res, funcs, symbols, hle):
    r = res.report
    L = []
    L.append("tools.recomp report")
    L.append("===================")
    L.append("functions translated      : %d" % (r.functions))
    L.append("HLE stubs                 : %d" % r.hle)
    L.append("dispatch table entries    : %d" % len(res.starts))
    L.append("instruction words         : %d" % r.words)
    L.append("multi-entry regions       : %d (%d member functions, largest %d)"
             % (len(r.regions), sum(len(g) for g in r.regions),
                max([len(g) for g in r.regions] or [0])))
    L.append("aborts emitted            : %d" % len(r.aborts))
    L.append("load-delay hazards        : %d" % len(r.hazards))
    L.append("add / addi / sub (wrapped): %d / %d / %d"
             % (r.counts["add"], r.counts["addi"], r.counts["sub"]))
    L.append("local switch tables       : %d" % r.counts["switch"])
    L.append("unresolved jumps          : %d" % len(r.unresolved))
    L.append("link reg read in jal/jalr delay slot: %d" % len(r.link_in_slot))
    L.append("HLE addresses that are not function starts: %d" % len(r.hle_not_func))
    miss = sorted(a for a in symbols if a not in funcs and a not in hle)
    L.append("symbols without a listing body: %d" % len(miss))
    kinds = {}
    for _a, k, _t in r.aborts:
        kinds[k] = kinds.get(k, 0) + 1
    L.append("abort kinds: " + (", ".join("%s=%d" % kv for kv in sorted(kinds.items())) or "none"))
    L.append("")
    L.append("== aborts (address, kind, detail) ==")
    for a, k, t in sorted(r.aborts):
        L.append("%08x  %-22s %s" % (a, k, t))
    L.append("")
    L.append("== remaining into-other-function aborts: all must target an HLE function body ==")
    for a, k, t in sorted(r.aborts):
        if k == "into-other-function":
            L.append("%08x  %s" % (a, t))
    L.append("")
    L.append("== regions (r_<lowest start>: member starts) ==")
    for g in sorted(r.regions):
        L.append("r_%08x: %s" % (g[0], " ".join("%08x" % m for m in g)))
    L.append("")
    L.append("== unresolved jumps ==")
    for a, t, why in sorted(r.unresolved):
        L.append("%08x -> %08x  %s" % (a, t, why))
    L.append("")
    L.append("== load-delay hazards (load address, register, reading instruction) ==")
    for a, reg, n in sorted(r.hazards):
        L.append("%08x  %-4s read at %08x" % (a, reg, n))
    L.append("")
    L.append("== link register read in a jal/jalr delay slot ==")
    for a, t in sorted(r.link_in_slot):
        L.append("%08x  %s" % (a, t))
    L.append("")
    L.append("== HLE addresses that are not function starts ==")
    for a in r.hle_not_func:
        L.append("%08x" % a)
    L.append("")
    L.append("== symbols without a listing body (not translated, not in dispatch) ==")
    for a in miss:
        L.append("%08x  %s" % (a, symbols[a]))
    L.append("")
    return "\n".join(L)


def recompile(exe, ghidra_dir, hle_path=None, rt_include="rt.h", per_file=PER_FILE, cluster=True,
              replacements_path=None, instrument=False, assist_path=None, resume=True, ram_edge_path=None):
    """assist_path: native/assist.csv for the hooked build (tools.recomp.ensure passes it); None = unhooked.
    resume: read resume_sites.csv beside hle_path (save-state resume entries); False = none (TEST ONLY,
    gate_resume_off_identical).
    ram_edge_path: native/ram_edge.csv for the ram8 tree (plan 009 D3; `--ram-edge`); None = the default tree,
    byte-identical to a build without the option. With it, the assist.csv rows with gate "ram8" are wrapped too,
    and a decomp replacement whose function holds a listed site is not used: that function is translated from
    the listing instead, because the handwritten C keeps the 2 MB literal (decomp/ stays 2 MB, plan 009 I2)."""
    rows = load_listing(ghidra_dir)
    funcs, _span = build_functions(rows)
    jumps = load_jumps(ghidra_dir)
    symbols = load_symbols(ghidra_dir)
    hle = load_hle(hle_path)
    getword = exe_getword(exe)
    switches = collect_switches(jumps)
    notes = []
    resume_sites = {}
    if hle_path:
        d = os.path.dirname(hle_path) or "."
        load_extra(os.path.join(d, "extra_funcs.csv"), getword, funcs)
        load_extra_ranges(os.path.join(d, "extra_ranges.csv"), getword, funcs)
        load_extra_switches(os.path.join(d, "extra_switches.csv"), getword, switches, funcs, notes)
        if resume:
            resume_sites = load_resume(os.path.join(d, "resume_sites.csv"))
    replacements = {}
    ram8 = ram_edge_path is not None
    ram_edge = load_ram_edge(ram_edge_path) if ram8 else None
    edge_notes = []
    if ram8 and replacements:
        for s in sorted(replacements):
            held = [a for a in funcs.get(s, ()) if a in ram_edge]
            if held:
                del replacements[s]
                edge_notes.append("ram-edge: %08x translated, not its decomp replacement (holds %s)"
                                  % (s, ", ".join("%08x" % a for a in held)))
    res = translate_all(getword, funcs, hle, switches, rt_include,
                        per_file, symbols, (exe.t_addr, exe.t_addr + exe.t_size), cluster,
                        replacements, instrument, load_assist(assist_path, ram8),
                        resume_sites, load_assist_gates(assist_path, ram8), ram_edge)
    res.notes = notes + edge_notes
    if notes:
        res.files["report.txt"] += "\n== extra_switches overrides ==\n" + "\n".join(notes) + "\n"
    if ram8:
        res.files["report.txt"] += ("\n== ram edge (%d sites) ==\n" % len(ram_edge)
                                    + "".join("%08x  %s\n" % (a, ram_edge[a]) for a in sorted(ram_edge))
                                    + "".join(n + "\n" for n in edge_notes))
    return res


def write_result(res, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    for name in os.listdir(out_dir):
        if (name.startswith("recomp_") and name.endswith(".c")) and name not in res.files:
            os.remove(os.path.join(out_dir, name))
    for name, text in res.files.items():
        with open(os.path.join(out_dir, name), "w", newline="\n") as f:
            f.write(text)
