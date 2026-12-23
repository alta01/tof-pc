"""HD textures, made on the player's PC from the player's disc. One worker serves "install now" and "in the background".

    pythonw engine/hd.py            in the background: waits while the game runs, stops when nothing is left

Scenery pages come straight from the disc. Characters and effects are put together by the game as it runs, so r3 saves each page
it has no HD version of (--hd-dump-misses) and the worker does those too. A page is one file named by its key; pages already
there are skipped, so stopping at any moment loses nothing.
"""
import ctypes, json, os, shutil, struct, subprocess, sys, time
from pathlib import Path
HERE = Path(__file__).resolve().parent; HOME = HERE.parent; sys.path.insert(0, str(HERE))
WORKER = "Local\\tof-pc-hd"  # the background worker's mutex, the same in every release
MODEL = "realesrgan-x4plus-anime"; BATCH = 24; TRIAL = 2; PAGE_LIMIT = float(os.environ.get("TOF_HD_LIMIT", 4))  # seconds a page: past this, all pages would take over 3.5 hours
QUIET = 0x08000000 | (0x4000 if os.name == "nt" else 0)  # no console window, below-normal priority
TOOLS = HOME / "upscaler"
RUNTIME = "https://aka.ms/vc14/vc_redist.x64.exe"
NEEDS = "HD textures need Microsoft's free Visual C++ runtime, which is not on this PC. Microsoft's installer: " + RUNTIME


class HdError(Exception): pass


def ready():
    """The upscaler uses vcomp140.dll. Microsoft's license does not let this project pass that file on, so it comes from Microsoft's own installer."""
    try: ctypes.WinDLL("vcomp140.dll"); return True
    except OSError: return False


def folder(home): return Path(home) / "assets" / "textures" / "hd" / "on"  # r3 looks for assets/textures/hd/<name>; its menu shows the name
def misses(home): return Path(home) / "user" / "hd-misses"


def atomic(path, text):
    t = path.with_name(path.name + ".tmp"); t.write_text(text, encoding="utf-8", newline="\n"); os.replace(t, path)


def index(home):
    """keys.json and keys.txt for the pages that are there."""
    d = folder(home); ks = sorted(p.stem for p in d.glob("*.png") if len(p.stem) == 16)
    if ks:
        atomic(d / "keys.json", json.dumps({"version": 1, "key": "fnv1a64-rgba256", "entries": {k: k for k in ks}}))
        atomic(d / "keys.txt", "\n".join(ks) + "\n")
    return len(ks)


def held(name):
    k = ctypes.WinDLL("kernel32", use_last_error=True); k.OpenMutexW.restype = ctypes.c_void_p
    h = k.OpenMutexW(0x100000, 0, name)
    if h: k.CloseHandle(ctypes.c_void_p(h))
    return bool(h)


def playing(home, hold=False):
    """The game's lock: play.py holds it while the game runs."""
    name = "Local\\tof-pc-" + str(Path(home).resolve()).lower().replace("\\", "/")[-200:]
    if not hold: return held(name)
    k = ctypes.WinDLL("kernel32", use_last_error=True); k.CreateMutexW.restype = ctypes.c_void_p
    return k.CreateMutexW(None, 0, name)


def working(): return held(WORKER)


def stop_flag(home): return Path(home) / "user" / "hd-stop"


def stop(home, say=lambda text: None, check=lambda: None, limit=120):
    """Ask the background worker to stop, and wait until it has. -> False if it is still running after limit seconds: a worker of an
    older release does not know the flag. check() may raise to give up. No process is ever killed."""
    if not working(): return True
    flag = stop_flag(home); flag.parent.mkdir(parents=True, exist_ok=True); t0 = time.time(); told = -1
    try:
        while working():
            if not flag.exists(): flag.write_text("stop\n")  # again if need be: a worker just starting clears an old flag, maybe after ours
            check(); waited = time.time() - t0
            if waited >= limit: return False
            if int(waited // 15) != told: told = int(waited // 15); say("Waiting for the HD texture work in the background to stop (%d s) ..." % waited)
            time.sleep(0.5)
        return True
    finally: flag.unlink(missing_ok=True)


def whole(p):
    with open(p, "rb") as f:
        if f.read(8) != b"\x89PNG\r\n\x1a\n": return False
        f.seek(-8, 2); return f.read(4) == b"IEND"


def prep(args, text=None):
    r = subprocess.run([str(TOOLS / "texprep.exe")] + [str(a) for a in args], input=text, capture_output=True, text=True, creationflags=QUIET)
    if r.returncode: raise HdError("The textures could not be read (step %s, %d)." % (args[0], r.returncode))
    return r.stdout.split()


def from_disc(disc, inp, tmp, tick):
    """Every scenery page of the disc, once, as small pictures in inp. A list in the HD folder makes the next start quick."""
    from tof.formats import mapscript, stage
    mi = mapscript.MapIndex(str(disc)); rels = [int(x) for x in (HERE / "stages.txt").read_text().split()][:int(os.environ.get("TOF_HD_AREAS", "9999"))]; keys = set()  # TOF_HD_AREAS: TEST ONLY
    for n, rel in enumerate(rels):
        tick(n, len(rels)); p = stage.texture_pack(mi.read(5, rel)); (tmp / "vram.bin").write_bytes(bytes(p["vram"]))
        jobs = {(*r["page"], r["depth"], *r["clut"][:2]) for r in p["records"] if r["clut"][0] + (1 << r["depth"]) <= 1024}
        if jobs: keys.update(prep(["pages", tmp / "vram.bin", inp], "".join("%d %d %d %d %d\n" % j for j in sorted(jobs))))
    return keys


def from_play(home, inp):
    from tools.upscale import core
    got = {}
    for f in sorted(misses(home).glob("*.png")):
        if len(f.stem) != 16: continue
        try: w, h, px = core.decode_png(f.read_bytes())
        except (core.UpscaleError, struct.error): continue  # still being written: next time
        if (w, h) == (256, 256):
            raw = inp / (f.stem + ".rgba"); raw.write_bytes(px); prep(["raw", raw, inp / (f.stem + ".png")]); raw.unlink(); got[f.stem] = f
    return got


def run(home, disc, say, wait=lambda: None):
    """Make every page that is missing. say(done, total, text); wait() may block or raise to stop."""
    if not ready(): raise HdError(NEEDS)
    out = folder(home); out.mkdir(parents=True, exist_ok=True); tmp = out.parent.parent / "work"; shutil.rmtree(tmp, ignore_errors=True)
    inp, bi, bo = tmp / "in", tmp / "batch", tmp / "made"
    for d in (inp, bi, bo): d.mkdir(parents=True)
    try:
        played = from_play(home, inp)
        if not (out / "scenery.done").exists():
            def tick(n, of): wait(); say(0, 0, "Reading textures from the disc: area %d of %d" % (n + 1, of))
            from_disc(disc, inp, tmp, tick)
        have = {p.stem for p in out.glob("*.png")}; pages = sorted(p for p in inp.glob("*.png")); todo = [p for p in pages if p.stem not in have]
        total, t0 = len(todo), time.time()
        cuts = [0] + list(range(TRIAL, total, BATCH))  # two pages first, to see how fast this PC is
        for n, a in enumerate(cuts):
            if a >= total: break
            wait(); part = todo[a:TRIAL if n == 0 else a + BATCH]
            left = ", about %d min left" % max(1, round((time.time() - t0) / a * (total - a) / 60)) if n > 1 else ""
            say(a, total, "HD texture %d of %d%s -> %s" % (a + 1, total, left, out))
            for p in part: os.replace(p, bi / p.name)
            try: r = subprocess.run([str(TOOLS / "realesrgan-ncnn-vulkan.exe"), "-i", str(bi), "-o", str(bo), "-n", MODEL, "-s", "4", "-f", "png",
                                "-m", str(TOOLS / "models")], capture_output=True, text=True, errors="replace", creationflags=QUIET, timeout=20 + PAGE_LIMIT * len(part) if n == 0 else None)
            except subprocess.TimeoutExpired: raise HdError("This PC's graphics card is too slow for HD textures, or it has none they can use.")
            made = [bo / p.name for p in part]
            if r.returncode or not all(m.is_file() and whole(m) for m in made):
                raise HdError("This PC's graphics card could not make the HD textures (%s)." % ((r.stderr or "").strip().splitlines() or ["no message"])[-1][:120])
            for m in made: os.replace(m, out / m.name)
            for p in part: (bi / p.name).unlink()
            if n % 10 == 0: index(home)
        for f in played.values(): f.unlink(missing_ok=True)
        n = index(home); (out / "scenery.done").write_text("ok\n"); say(total, total, "%d HD textures ready in %s" % (n, out)); return n
    finally: shutil.rmtree(tmp, ignore_errors=True)


def pending(home): return not (folder(home) / "scenery.done").exists() or any(misses(home).glob("*.png"))


def background():
    k = ctypes.WinDLL("kernel32", use_last_error=True); k.CreateMutexW(None, 0, WORKER)
    if ctypes.get_last_error() == 183: return 0  # one worker at a time
    k.SetPriorityClass(ctypes.c_void_p(-1), 0x4000); flag = stop_flag(HOME); flag.unlink(missing_ok=True)  # left by a Setup that was closed
    log = HOME / "user" / "hd.log"; log.parent.mkdir(exist_ok=True); rec = json.loads((HOME / "installed.json").read_text(encoding="utf-8"))
    def say(done, total, text): atomic(log, "%s\n%d %d\n%s\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), done, total, text))
    def wait():
        while True:
            if flag.exists(): raise HdError("Setup asked for it, to update the game.")
            if not playing(HOME): return
            time.sleep(3)
    try: wait(); run(HOME, rec["disc"], say, wait); return 0
    except (HdError, OSError) as e: say(0, 0, "stopped: %s" % e); return 1


def start(home):
    subprocess.Popen([str(Path(home) / "python" / "pythonw.exe"), "-E", "-s", str(Path(home) / "engine" / "hd.py")], creationflags=QUIET | 0x200, close_fds=True)


if __name__ == "__main__": sys.exit(background())
