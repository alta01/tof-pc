"""CLI: python -m tools.recomp <bin> <ghidra_dir> <out_dir> [--hle native/hle.csv]
[--rt-include rt.h] [--replacements decomp/manifest.json] [--assist native/assist.csv]
[--ram-edge native/ram_edge.csv]

Translates every function of SLUS_010.19 to C.  The generated files `#include "<rt-include>"`
(default rt.h), so compile them with /I native (or whatever directory holds rt.h).
"""
import argparse
import sys

from tof.exe import read_exe, PsxExe
from .driver import recompile, write_result


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m tools.recomp", description=__doc__.split("\n")[0])
    ap.add_argument("bin")
    ap.add_argument("ghidra_dir")
    ap.add_argument("out_dir")
    ap.add_argument("--hle", default=None, help="address,name csv (missing file = no overrides)")
    ap.add_argument("--rt-include", default="rt.h", help="include path of the rt.h contract")
    ap.add_argument("--no-cluster", action="store_true", help="disable multi-entry regions")
    ap.add_argument("--replacements", help="reviewed decomp manifest; omitted means original-only")
    ap.add_argument("--assist", help="native/assist.csv: runtime-toggled assist hooks; omitted means unhooked")
    ap.add_argument("--ram-edge", help="native/ram_edge.csv: the ram8 tree (plan 009 D3): listed lui 0x8020 pointer "
                    "bounds become the end of guest RAM, and assist rows with gate ram8 are wrapped; omitted means "
                    "the default tree")
    a = ap.parse_args(argv)
    exe = PsxExe.parse(read_exe(a.bin))
    res = recompile(exe, a.ghidra_dir, a.hle, a.rt_include, cluster=not a.no_cluster,
                    replacements_path=a.replacements, assist_path=a.assist,
                    ram_edge_path=a.ram_edge)
    write_result(res, a.out_dir)
    for line in res.notes:
        print(line)
    r = res.report
    print("%d regions, " % len(r.regions) + "%d functions, %d HLE stubs, %d aborts, %d load-delay hazards, %d switches, "
          "%d unresolved -> %s" % (r.functions, r.hle, len(r.aborts), len(r.hazards),
                                   r.counts["switch"], len(r.unresolved), a.out_dir))
    return 0


if __name__ == "__main__":
    sys.exit(main())
