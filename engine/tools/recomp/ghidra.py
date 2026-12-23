"""Loaders for the Ghidra CSV exports (listing.csv, jumps.csv, symbols.csv).

Function bodies come from listing.csv's `function` column.  ghidra_psx_ldr folds PsyQ GTE macro
sequences into one pseudo-instruction that spans several words; the words between that listed
address and the next listed address (of any function) belong to the same function, so they are
added here.  Everything is decoded word by word later, so the folding does not matter to the
translator.
"""
import csv
import os

# Mnemonics Ghidra prints for ordinary single instructions (real ones + the pure aliases).
GHIDRA_ALIASES = {"nop", "move", "li", "clear", "b", "beqz", "bnez", "negu", "not"}
# Written out literally (not derived from the decoder tables) so a broken decoder cannot make
# rows silently drop out of the comparison.
GHIDRA_STD = set("""
    sll srl sra sllv srlv srav jr jalr syscall break mfhi mthi mflo mtlo mult multu div divu
    add addu sub subu and or xor nor slt sltu bltz bgez bltzal bgezal j jal beq bne blez bgtz
    addi addiu slti sltiu andi ori xori lui lb lh lwl lw lbu lhu lwr sb sh swl sw swr
    mfc0 mtc0 rfe""".split()) | GHIDRA_ALIASES
# lwc2/swc2 are real instructions but belong to the GTE and are not compared
GTE_REAL = {"lwc2", "swc2"}


def need(path, hint="run ghidra/analyze.ps1 -ExportOnly"):
    if not os.path.exists(path):
        raise AssertionError("%s missing: %s" % (path, hint))
    return path


def load_listing(ghidra_dir):
    """-> list of (addr, func, word, mnemonic, operands) with the delay-slot '_' kept."""
    rows = []
    with open(need(os.path.join(ghidra_dir, "listing.csv")), newline="") as f:
        for r in csv.DictReader(f):
            rows.append((int(r["address"], 16), int(r["function"], 16), int(r["word"], 16),
                         r["mnemonic"], r["operands"]))
    return rows


def load_jumps(ghidra_dir):
    """-> list of (from, to, type); GTE pseudo targets (< 0x80000000) are dropped."""
    out = []
    with open(need(os.path.join(ghidra_dir, "jumps.csv")), newline="") as f:
        for r in csv.DictReader(f):
            to = int(r["to"], 16)
            if to < 0x80000000:
                continue
            out.append((int(r["from"], 16), to, r["type"]))
    return out


def load_symbols(ghidra_dir):
    """-> {addr: name} for function symbols at >= 0x80000000."""
    out = {}
    with open(need(os.path.join(ghidra_dir, "symbols.csv")), newline="") as f:
        for r in csv.DictReader(f):
            a = int(r["address"], 16)
            if a >= 0x80000000:
                out[a] = r["name"]
    return out


def is_pseudo(mnemonic):
    return mnemonic.lstrip("_") not in GHIDRA_STD and mnemonic.lstrip("_") not in GTE_REAL


def build_functions(rows):
    """-> (funcs, span_words) where funcs = {start: sorted list of word addresses} and
    span_words is the number of words added by pseudo-instruction spans."""
    funcs = {}
    for a, fn, _w, _m, _o in rows:
        funcs.setdefault(fn, set()).add(a)
    allr = sorted(set(a for a, *_ in rows))
    nxt = {a: (allr[i + 1] if i + 1 < len(allr) else a + 4) for i, a in enumerate(allr)}
    span = 0
    for a, fn, _w, m, _o in rows:
        if is_pseudo(m):
            x = a + 4
            while x < nxt[a]:
                funcs[fn].add(x)
                span += 1
                x += 4
    return {k: sorted(v) for k, v in funcs.items()}, span
