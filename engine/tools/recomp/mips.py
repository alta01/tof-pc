"""MIPS I (R3000A) decoder and disassembler.

decode(word, pc) -> Insn.  Every 32-bit word decodes to something; encodings the R3000A
does not define decode to mn == "unknown" (kind "unk").  Unused fields are ignored the way the
hardware ignores them.

Insn fields
  word, pc
  mn      mnemonic (real MIPS I mnemonic, no pseudo-ops)
  kind    "alu" | "load" | "store" | "branch" | "j" | "jal" | "jr" | "jalr" | "cop0" | "cop2" |
          "syscall" | "break" | "unk"
  rs rt rd sa   register numbers / shift amount (always filled from the word)
  imm     sign-extended 16-bit immediate (s32)
  uimm    zero-extended 16-bit immediate
  target  absolute target for j/jal/branches, else None
"""

REGS = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
        "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
        "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
        "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"]
REG_NUM = {n: i for i, n in enumerate(REGS)}
REG_NUM["s8"] = 30

# R3000 COP0 register names (the ones Ghidra names; others print as cop0r<N>)
COP0_NAMES = {3: "BPC", 5: "BDA", 6: "JUMPDEST", 7: "DCIC", 8: "BadVaddr", 9: "BDAM",
              11: "BPCM", 12: "Status", 13: "Cause", 14: "EPC", 15: "PRId"}

SPECIAL = {
    0x00: "sll", 0x02: "srl", 0x03: "sra", 0x04: "sllv", 0x06: "srlv", 0x07: "srav",
    0x08: "jr", 0x09: "jalr", 0x0C: "syscall", 0x0D: "break",
    0x10: "mfhi", 0x11: "mthi", 0x12: "mflo", 0x13: "mtlo",
    0x18: "mult", 0x19: "multu", 0x1A: "div", 0x1B: "divu",
    0x20: "add", 0x21: "addu", 0x22: "sub", 0x23: "subu",
    0x24: "and", 0x25: "or", 0x26: "xor", 0x27: "nor", 0x2A: "slt", 0x2B: "sltu",
}
REGIMM = {0: "bltz", 1: "bgez", 16: "bltzal", 17: "bgezal"}
OPS = {
    2: "j", 3: "jal", 4: "beq", 5: "bne", 6: "blez", 7: "bgtz",
    8: "addi", 9: "addiu", 10: "slti", 11: "sltiu", 12: "andi", 13: "ori", 14: "xori", 15: "lui",
    32: "lb", 33: "lh", 34: "lwl", 35: "lw", 36: "lbu", 37: "lhu", 38: "lwr",
    40: "sb", 41: "sh", 42: "swl", 43: "sw", 46: "swr",
    50: "lwc2", 58: "swc2",
}
LOADS = {"lb", "lh", "lwl", "lw", "lbu", "lhu", "lwr"}
STORES = {"sb", "sh", "swl", "sw", "swr"}
SHIFT_IMM = {"sll", "srl", "sra"}
SHIFT_VAR = {"sllv", "srlv", "srav"}
ALU3 = {"add", "addu", "sub", "subu", "and", "or", "xor", "nor", "slt", "sltu"}
ALUI = {"addi", "addiu", "slti", "sltiu", "andi", "ori", "xori"}
SIGNED_IMM = {"addi", "addiu", "slti", "sltiu"}
MEMOPS = LOADS | STORES | {"lwc2", "swc2"}


class Insn:
    __slots__ = ("word", "pc", "mn", "kind", "rs", "rt", "rd", "sa", "imm", "uimm", "target")

    def __init__(self, word, pc):
        self.word = word
        self.pc = pc
        self.rs = (word >> 21) & 31
        self.rt = (word >> 16) & 31
        self.rd = (word >> 11) & 31
        self.sa = (word >> 6) & 31
        self.uimm = word & 0xFFFF
        self.imm = self.uimm - 0x10000 if self.uimm & 0x8000 else self.uimm
        self.target = None
        self.mn = "unknown"
        self.kind = "unk"

    def __repr__(self):
        return "<%08x: %s>" % (self.pc, disasm(self))


def s32(v):
    v &= 0xFFFFFFFF
    return v - 0x100000000 if v & 0x80000000 else v


def decode(word, pc):
    i = Insn(word, pc)
    op = word >> 26
    if op == 0:
        mn = SPECIAL.get(word & 0x3F)
        if mn is None:
            return i
        i.mn = mn
        if mn in ("jr",):
            i.kind = "jr"
        elif mn == "jalr":
            i.kind = "jalr"
        elif mn == "syscall":
            i.kind = "syscall"
        elif mn == "break":
            i.kind = "break"
        else:
            i.kind = "alu"
    elif op == 1:
        mn = REGIMM.get(i.rt)
        if mn is None:
            return i
        i.mn, i.kind = mn, "branch"
        i.target = (pc + 4 + (i.imm << 2)) & 0xFFFFFFFF
    elif op in OPS:
        mn = OPS[op]
        i.mn = mn
        if mn == "j" or mn == "jal":
            i.kind = mn
            i.target = ((pc + 4) & 0xF0000000) | ((word & 0x03FFFFFF) << 2)
        elif mn in ("beq", "bne", "blez", "bgtz"):
            i.kind = "branch"
            i.target = (pc + 4 + (i.imm << 2)) & 0xFFFFFFFF
        elif mn in LOADS:
            i.kind = "load"
        elif mn in STORES:
            i.kind = "store"
        elif mn == "lwc2" or mn == "swc2":
            i.kind = "cop2"
        else:
            i.kind = "alu"
    elif op == 0x10:
        i.kind = "cop0"
        i.mn = _cop0_mn(word)
    elif op == 0x12:
        i.kind = "cop2"
        i.mn = _cop2_mn(word)
    return i


def _cop0_mn(word):
    rs = (word >> 21) & 31
    if rs == 0:
        return "mfc0"
    if rs == 4:
        return "mtc0"
    if (word >> 25) & 1 and (word & 0x3F) == 0x10:
        return "rfe"
    return "cop0"


def _cop2_mn(word):
    rs = (word >> 21) & 31
    if (word >> 25) & 1:
        return "cop2"
    return {0: "mfc2", 2: "cfc2", 4: "mtc2", 6: "ctc2"}.get(rs, "cop2")


def reads(i):
    """General registers the instruction reads (set of ints, r0 excluded)."""
    mn, k = i.mn, i.kind
    r = set()
    if k == "alu":
        if mn in ALU3:
            r = {i.rs, i.rt}
        elif mn in SHIFT_IMM:
            r = {i.rt}
        elif mn in SHIFT_VAR:
            r = {i.rs, i.rt}
        elif mn in ALUI:
            r = {i.rs}
        elif mn in ("mult", "multu", "div", "divu"):
            r = {i.rs, i.rt}
        elif mn in ("mthi", "mtlo"):
            r = {i.rs}
    elif k == "load":
        r = {i.rs}
        if mn in ("lwl", "lwr"):
            r.add(i.rt)  # merges into the old value
    elif k == "store":
        r = {i.rs, i.rt}
    elif k == "branch":
        r = {i.rs}
        if mn in ("beq", "bne"):
            r.add(i.rt)
    elif k in ("jr", "jalr"):
        r = {i.rs}
    elif k == "cop0":
        if mn == "mtc0":
            r = {i.rt}
    elif k == "cop2":
        if i.word >> 26 in (0x32, 0x3A):
            r = {i.rs}
        elif i.mn in ("mtc2", "ctc2"):
            r = {i.rt}
    r.discard(0)
    return r


def load_dest(i):
    """GPR written with a load-delay (R3000), or None."""
    if i.kind == "load":
        return i.rt or None
    if i.kind == "cop0" and i.mn == "mfc0":
        return i.rt or None
    if i.kind == "cop2" and i.mn in ("mfc2", "cfc2"):
        return i.rt or None
    return None


def _h(v):
    return "-0x%x" % -v if v < 0 else "0x%x" % v


def disasm(i):
    mn, k = i.mn, i.kind
    R = REGS
    if k == "unk":
        return ".word 0x%08x" % i.word
    if mn in ALU3:
        return "%s %s, %s, %s" % (mn, R[i.rd], R[i.rs], R[i.rt])
    if mn in SHIFT_IMM:
        return "%s %s, %s, %d" % (mn, R[i.rd], R[i.rt], i.sa)
    if mn in SHIFT_VAR:
        return "%s %s, %s, %s" % (mn, R[i.rd], R[i.rt], R[i.rs])
    if mn in SIGNED_IMM:
        return "%s %s, %s, %d" % (mn, R[i.rt], R[i.rs], i.imm)
    if mn in ALUI:
        return "%s %s, %s, 0x%x" % (mn, R[i.rt], R[i.rs], i.uimm)
    if mn == "lui":
        return "lui %s, 0x%x" % (R[i.rt], i.uimm)
    if mn in ("mult", "multu", "div", "divu"):
        return "%s %s, %s" % (mn, R[i.rs], R[i.rt])
    if mn in ("mfhi", "mflo"):
        return "%s %s" % (mn, R[i.rd])
    if mn in ("mthi", "mtlo"):
        return "%s %s" % (mn, R[i.rs])
    if mn in MEMOPS:
        if mn in ("lwc2", "swc2"):
            return "%s $%d, %s(%s)" % (mn, i.rt, _h(i.imm), R[i.rs])
        return "%s %s, %s(%s)" % (mn, R[i.rt], _h(i.imm), R[i.rs])
    if k == "branch":
        if mn in ("beq", "bne"):
            return "%s %s, %s, 0x%08x" % (mn, R[i.rs], R[i.rt], i.target)
        return "%s %s, 0x%08x" % (mn, R[i.rs], i.target)
    if k in ("j", "jal"):
        return "%s 0x%08x" % (mn, i.target)
    if k == "jr":
        return "jr %s" % R[i.rs]
    if k == "jalr":
        return "jalr %s, %s" % (R[i.rd], R[i.rs])
    if k in ("syscall", "break"):
        return "%s 0x%x" % (mn, (i.word >> 6) & 0xFFFFF)
    if mn in ("mfc0", "mtc0"):
        return "%s %s, %s" % (mn, R[i.rt], COP0_NAMES.get(i.rd, "cop0r%d" % i.rd))
    if mn in ("mfc2", "cfc2", "mtc2", "ctc2"):
        return "%s %s, $%d" % (mn, R[i.rt], i.rd)
    if mn in ("rfe",):
        return "rfe"
    if k == "cop0":
        return "cop0 0x%07x" % (i.word & 0x1FFFFFF)
    if k == "cop2":
        return "cop2 0x%07x" % (i.word & 0x1FFFFFF)
    return ".word 0x%08x" % i.word
