"""PS-X EXE parser and static-analysis helpers for SLUS_010.19.

CLI: python -m tof.exe <bin> <outdir>
"""
import os
import struct
import sys
from collections import Counter

from .disc import Disc

EXE_NAME = "SLUS_010.19"
HDR = 0x800


def read_exe(bin_path):
    with Disc(bin_path) as d:
        return d.read_file(EXE_NAME)


class PsxExe:
    def __init__(self, data, f):
        self.data = data
        (self.pc0, self.gp0, self.t_addr, self.t_size, self.d_addr, self.d_size,
         self.b_addr, self.b_size, self.s_addr, self.s_size) = f
        self.marker = ""

    @classmethod
    def parse(cls, data):
        data = bytes(data)
        if len(data) < HDR or data[:8] != b"PS-X EXE":
            raise ValueError("not a PS-X EXE")
        f = struct.unpack_from("<10I", data, 0x10)
        exe = cls(data, f)
        if len(data) < HDR + exe.t_size:
            raise ValueError("truncated: %d bytes < 0x800 + t_size 0x%X"
                             % (len(data), exe.t_size))
        raw = data[0x4C:0x800].split(b"\0", 1)[0]
        exe.marker = raw.decode("ascii", "replace")
        return exe

    @property
    def text(self):
        return self.data[HDR:HDR + self.t_size]

    def vaddr_to_offset(self, va):
        phys = va & 0x1FFFFFFF
        base = self.t_addr & 0x1FFFFFFF
        if not (base <= phys < base + self.t_size):
            raise ValueError("vaddr 0x%08X outside text" % va)
        return HDR + phys - base

    def offset_to_vaddr(self, off):
        if not (HDR <= off < HDR + self.t_size):
            raise ValueError("offset 0x%X outside text" % off)
        return self.t_addr + off - HDR

    def read_bytes(self, va, n):
        o = self.vaddr_to_offset(va)
        if n < 0 or o + n > HDR + self.t_size:
            raise ValueError("read past end of text")
        return self.data[o:o + n]

    def read_u32(self, va):
        return struct.unpack("<I", self.read_bytes(va, 4))[0]

    def read_u16(self, va):
        return struct.unpack("<H", self.read_bytes(va, 2))[0]

    def strings(self, min_len=6):
        t = self.text
        start = None
        for i, b in enumerate(t):
            if 0x20 <= b < 0x7F:
                if start is None:
                    start = i
            else:
                if start is not None and i - start >= min_len:
                    yield self.t_addr + start, t[start:i].decode("ascii")
                start = None
        if start is not None and len(t) - start >= min_len:
            yield self.t_addr + start, t[start:].decode("ascii")

    def words(self):
        """The text segment as a tuple of little-endian u32s."""
        t = self.text
        return struct.unpack_from("<%dI" % (len(t) // 4), t, 0)

    def find_pointer_tables(self, lo, hi, min_run=8):
        words = self.words()
        n = len(words)
        i = 0
        while i < n:
            if lo <= words[i] < hi:
                j = i
                while j < n and lo <= words[j] < hi:
                    j += 1
                if j - i >= min_run:
                    yield self.t_addr + i * 4, list(words[i:j])
                i = j
            else:
                i += 1

    def find_jal_targets(self):
        c = Counter()
        for i, w in enumerate(self.words()):
            if w >> 26 == 3:
                pc = self.t_addr + i * 4
                c[(pc & 0xF0000000) | ((w & 0x03FFFFFF) << 2)] += 1
        return c


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    bin_path, outdir = argv[1], argv[2]
    data = read_exe(bin_path)
    exe = PsxExe.parse(data)
    os.makedirs(outdir, exist_ok=True)
    with open(os.path.join(outdir, EXE_NAME), "wb") as f:
        f.write(data)
    with open(os.path.join(outdir, EXE_NAME + ".text.bin"), "wb") as f:
        f.write(exe.text)

    print("size      0x%X (%d)" % (len(data), len(data)))
    for k in ("pc0", "gp0", "t_addr", "t_size", "d_addr", "d_size",
              "b_addr", "b_size", "s_addr", "s_size"):
        print("%-9s 0x%08X" % (k, getattr(exe, k)))
    print("marker    %r" % exe.marker)
    print("load range 0x%08X..0x%08X" % (exe.t_addr, exe.t_addr + exe.t_size))
    print("entry     0x%08X" % exe.pc0)

    jt = exe.find_jal_targets()
    print("\njal: %d calls, %d distinct targets; top 25:" % (sum(jt.values()), len(jt)))
    for va, cnt in jt.most_common(25):
        print("  0x%08X  %d" % (va, cnt))

    strs = list(exe.strings())
    print("\nstrings (min_len=6): %d; first 40:" % len(strs))
    for va, s in strs[:40]:
        print("  0x%08X  %r" % (va, s))

    hi = exe.t_addr + exe.t_size
    cp = list(exe.find_pointer_tables(exe.t_addr, hi, 8))
    print("\ncode-pointer table candidates (min_run=8): %d; first 15:" % len(cp))
    for va, vals in cp[:15]:
        print("  0x%08X  len=%d  first=0x%08X" % (va, len(vals), vals[0]))

    lb = list(exe.find_pointer_tables(340, 151979, 16))
    print("\nLBA-range table candidates [340,151979) (min_run=16): %d; first 15:" % len(lb))
    for va, vals in lb[:15]:
        print("  0x%08X  len=%d  first=%s" % (va, len(vals), vals[:6]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
