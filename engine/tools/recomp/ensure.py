"""One shared way to (re)generate out/recomp, so every gate that builds native code sees the same
HLE build. Without it, a gate that regenerated out/recomp without native/hle.csv left a stale,
non-HLE tree for the next gate to link (rt_abort: branch ... not a function start)."""
import pathlib

from tof.exe import PsxExe, read_exe

from . import driver, ghidra as G

REPO = pathlib.Path(__file__).resolve().parent.parent.parent
GHIDRA_DIR = REPO / "out" / "ghidra"
HLE_CSV = REPO / "native" / "hle.csv"
# Runtime-toggled assist hooks (E6). Every gate links this hooked tree; with the assist off it behaves as the
# unhooked one (tests/test_assist.py gate_assist_off_identical).
ASSIST_CSV = REPO / "native" / "assist.csv"
# Save-state resume entries (plan 002 S1): read by driver.recompile from beside HLE_CSV.
RESUME_CSV = REPO / "native" / "resume_sites.csv"
REPLACEMENTS = REPO / "decomp" / "manifest.json"
OUT_DIR = REPO / "out" / "recomp"
# The ram8 tree (plan 009 D2/D3): the same build plus the RAM edge table, for `native/build.ps1 -Ram8`.
RAM_EDGE_CSV = REPO / "native" / "ram_edge.csv"
RAM8_DIR = REPO / "out" / "recomp-ram8"

_cache = {}


def parse_exe(bin_path):
    if ("exe", bin_path) not in _cache:
        _cache[("exe", bin_path)] = PsxExe.parse(read_exe(bin_path))
    return _cache[("exe", bin_path)]


def recompile_hle(bin_path):
    """driver.Result of the HLE recompile (cached per process)."""
    if ("rc", bin_path) not in _cache:
        G.need(str(GHIDRA_DIR / "listing.csv"))
        if not ASSIST_CSV.exists():  # fail closed: a lost file would silently link an unhooked tree
            raise FileNotFoundError("missing %s" % ASSIST_CSV)
        if not RESUME_CSV.exists():  # same: a lost file would silently drop the resume entries
            raise FileNotFoundError("missing %s" % RESUME_CSV)
        _cache[("rc", bin_path)] = driver.recompile(parse_exe(bin_path), str(GHIDRA_DIR), str(HLE_CSV),
                                                   replacements_path=REPLACEMENTS if REPLACEMENTS.exists() else None,
                                                   assist_path=str(ASSIST_CSV))
    return _cache[("rc", bin_path)]


def regenerate(bin_path, out_dir=None, assist=True):
    """Write the HLE recompile to out/recomp (always, so the tree on disk is the HLE build).
    out_dir / assist=False: TEST ONLY, the unhooked tree into another directory (gate_assist_off_identical);
    never point it at out/recomp."""
    if assist:
        res = recompile_hle(bin_path)
    else:
        if out_dir is None or pathlib.Path(out_dir).resolve() == OUT_DIR.resolve():
            raise ValueError("the unhooked tree must not go to out/recomp")
        res = driver.recompile(parse_exe(bin_path), str(GHIDRA_DIR), str(HLE_CSV),
                               replacements_path=REPLACEMENTS if REPLACEMENTS.exists() else None)
    driver.write_result(res, str(out_dir or OUT_DIR))
    return res


def regenerate_ram8(bin_path, out_dir=None):
    """Write the ram8 tree (the HLE build of recompile_hle plus --ram-edge native/ram_edge.csv) to out/recomp-ram8
    (or out_dir; never out/recomp, which must stay the default tree)."""
    out = pathlib.Path(out_dir or RAM8_DIR)
    if out.resolve() == OUT_DIR.resolve():
        raise ValueError("the ram8 tree must not go to out/recomp")
    G.need(str(GHIDRA_DIR / "listing.csv"))
    for p in (ASSIST_CSV, RESUME_CSV, RAM_EDGE_CSV):  # fail closed, as recompile_hle
        if not p.exists():
            raise FileNotFoundError("missing %s" % p)
    res = driver.recompile(parse_exe(bin_path), str(GHIDRA_DIR), str(HLE_CSV),
                           replacements_path=REPLACEMENTS if REPLACEMENTS.exists() else None,
                           assist_path=str(ASSIST_CSV), ram_edge_path=str(RAM_EDGE_CSV))
    driver.write_result(res, str(out))
    return res


def main(argv=None):
    """py -3.14 -m tools.recomp.ensure default|ram8 BIN: regenerate out/recomp or out/recomp-ram8."""
    import argparse
    ap = argparse.ArgumentParser(prog="python -m tools.recomp.ensure", description=main.__doc__)
    ap.add_argument("tree", choices=("default", "ram8"))
    ap.add_argument("bin")
    a = ap.parse_args(argv)
    if a.tree == "ram8":
        res, out = regenerate_ram8(a.bin), RAM8_DIR
    else:
        res, out = regenerate(a.bin), OUT_DIR
    for line in res.notes:
        print(line)
    print("%d functions -> %s" % (res.report.functions, out))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())