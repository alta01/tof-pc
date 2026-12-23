"""PROTOTYPE installer engine: the player's disc image in, a playable game out. window.py and setup.py are its two faces."""
import argparse, concurrent.futures as cf, contextlib, csv, hashlib, io, json, os, re, shutil, subprocess, sys, time
from pathlib import Path
HERE = Path(__file__).resolve().parent; ROOT = HERE.parent; sys.path.insert(0, str(HERE))
import hd, places
MD5 = "bf49e5e7a09acc46625b5ced33dd45f5"
ZIG = ROOT / "toolchain" / "zig.exe"; RT = ROOT / "runtime"; RECIPE = ROOT / "recipe"
BASE = ["-target", "x86_64-windows-gnu", "-mcpu=x86_64_v2"]
FLAGS = BASE + "-std=c17 -O2 -fwrapv -fno-strict-aliasing -fno-sanitize=undefined -w -D_CRT_SECURE_NO_WARNINGS".split()
NAME = places.NAME
GAME_MB = 700  # room asked for while installing, without HD textures
SWAPPED = ("game", "audio", "python", "upscaler", "engine")  # the folders an update replaces whole; game goes first
QUIET = hd.QUIET


class Stop(Exception):
    """A problem to show the player in plain words."""


def stop(text): raise Stop(text)


def destination(chosen):
    """The game always gets a folder of its own, so nothing of the player's is ever mixed in or replaced."""
    p = Path(chosen).absolute()
    return p if p.name == NAME or (p / "installed.json").is_file() else p / NAME


def record(home):
    """What installed.json says about the install in this folder; {} when there is none."""
    try: got = json.loads((Path(home) / "installed.json").read_text(encoding="utf-8"))
    except (OSError, ValueError): return {}
    return got if isinstance(got, dict) else {}


def swapped_over(saves, to):
    """A save folder here would be thrown away by the next update."""
    s = os.path.normcase(os.path.realpath(saves))
    for n in [d + e for d in SWAPPED for e in ("", ".old")] + [".building"]:
        d = os.path.normcase(os.path.realpath(Path(to) / n))
        if s == d or s.startswith(d + os.sep): return True
    return False


def swap(to, made, last):
    """Put each new folder in place of the old one, then run last(). All or nothing: if Windows refuses a step, those done are undone."""
    done = []
    def move(a, b): os.rename(a, b); done.append((a, b))
    try:
        for name, new in made:
            old = to / (name + ".old"); shutil.rmtree(old, ignore_errors=True)
            if (to / name).exists(): move(to / name, old)
            move(new, to / name)
        last()
    except BaseException:
        for a, b in reversed(done):
            with contextlib.suppress(OSError): os.rename(b, a)
        raise
    for name, _ in made: shutil.rmtree(to / (name + ".old"), ignore_errors=True)


def find_disc(arg):
    p = Path(arg)
    if p.suffix.lower() == ".iso": stop("An .iso leaves out the game's music and voice data. Please choose the .bin or .cue file.")
    if p.suffix.lower() == ".chd": stop("A .chd file is not supported yet. Please convert it to .bin/.cue first.")
    if p.suffix.lower() == ".cue":
        names = re.findall(r'FILE\s+"([^"]+)"', p.read_text(errors="replace"))
        if len(names) != 1: stop("This .cue names %d files; exactly one .bin is needed." % len(names))
        # before anything is looked at: a .cue can name \\server\share, and opening that sends the player's Windows sign-in there
        if re.search(r"[/\\:]|\.\.", names[0]): stop("This .cue names a file outside its own folder. Please choose the .bin file instead.")
        p = p.parent / names[0]
    if not p.is_file(): stop("There is no file at %s" % p)
    return p.resolve()


def check_disc(p, tick=lambda done, total: None):
    h, n, size = hashlib.md5(), 0, p.stat().st_size
    with open(p, "rb") as f:
        while b := f.read(1 << 22): h.update(b); n += len(b); tick(n, size)
    if h.hexdigest() != MD5: stop("This is not an unmodified copy of Threads of Fate (USA, Canada).")


def zig(args, env):
    r = subprocess.run([str(ZIG)] + args, capture_output=True, text=True, env=env, creationflags=QUIET)
    if r.returncode: stop("The game could not be built (%s).\n%s" % (args[-1], "\n".join(r.stderr.splitlines()[:8])))


def translate(disc, out):
    from tof.exe import PsxExe, read_exe
    from tools.recomp import driver
    def ranges(_dir):  # the recipe holds only where each function's words are; the words come from the disc
        with open(RECIPE / "ranges.csv", newline="") as f:
            return [(w, int(r["function"], 16), 0, "nop", "") for r in csv.DictReader(f)
                    for w in range(int(r["first"], 16), int(r["last"], 16) + 4, 4)]
    driver.load_listing = ranges
    exe = PsxExe.parse(read_exe(str(disc)))
    r = driver.recompile(exe, str(RECIPE), str(RECIPE / "native" / "hle.csv"), replacements_path=None,
                         assist_path=str(RECIPE / "native" / "assist.csv"))
    driver.write_result(r, str(out)); return r.report.functions


def art(disc, exe, work):
    """Menu art from the disc, plus one short hidden run for the cursor and the menu sounds -> gui_assets.h."""
    import art as A
    run = work / "artrun"; shutil.rmtree(run, ignore_errors=True); (run / "spu").mkdir(parents=True)
    r = subprocess.run([str(exe), str(disc), str(run), "--headless", "--mute", "--no-load-dumps", "--input", str(RT / "menu.txt"),
                        "--frames", "100000", "--video-at", "7230", "--video-stop", "7400", "--spu-log", str(run / "spu")],
                       capture_output=True, text=True, creationflags=QUIET)
    if r.returncode: raise Stop("The new game did not start (exit %d).\n%s" % (r.returncode, r.stderr[-400:]))
    with contextlib.redirect_stdout(io.StringIO()): A.build(disc, run, work / "ui", work / "gui_assets.h")


def mods(disc, out, music, say):
    """The mods made from the player's own disc, and the list for the Music menu."""
    from tools import audio_scan
    from tools.model import festive
    from tools.scene import author
    out.mkdir(parents=True, exist_ok=True); music.mkdir(parents=True)
    for text, f, args in (("Christmas costumes for Rue and Mint -> %s" % (out / "xmas-*.tofovr"), festive.main, [str(out), "--disc", str(disc)]),
                          ("Skip Atelier games -> %s" % (out / "m001.tofovr"), author.main, [str(HERE / "mods" / "atelier-wait.scene.json"), "--disc", str(disc), "--recipe", str(out / "m001.tofovr")]),
                          ("Music list, 52 songs -> %s" % (music / "tracks.json"), audio_scan.main, ["--disc", str(disc), "tracks", "-o", str(music / "tracks.json")])):
        say(text)
        with contextlib.redirect_stdout(io.StringIO()):
            if f(args): stop("This part could not be made: %s" % text)


def winter(disc, out, jobs):
    """The snow-covered Carona Forest, one process per area -> futures. The biggest areas go first."""
    out.mkdir(parents=True); env = dict(os.environ, TOF_DISC=str(disc), OPENBLAS_NUM_THREADS="1")
    def one(stage):
        r = subprocess.run([sys.executable.replace("pythonw", "python"), "-E", "-s", str(HERE / "winter" / "bake.py"), str(out), str(stage)], env=env, capture_output=True, text=True, creationflags=QUIET)
        if r.returncode: stop("The winter forest could not be made (area %d).\n%s" % (stage, r.stderr[-300:]))
        return stage
    ex = cf.ThreadPoolExecutor(jobs); fs = [ex.submit(one, s) for s in (517, 223, 210, 225, 261, 441, 217, 252, 280, 249, 271)]; ex.shutdown(wait=False); return fs


def shortcut(target, folder):
    link = Path(folder) / (NAME + ".lnk"); env = dict(os.environ, L=str(link), T=str(target / "python" / "pythonw.exe"), A='-E -s "%s"' % (target / "engine" / "play.py"), W=str(target), I=str(target / "game" / "r3.exe"))
    ps = "$s=(New-Object -ComObject WScript.Shell).CreateShortcut($env:L);$s.TargetPath=$env:T;$s.Arguments=$env:A;$s.WorkingDirectory=$env:W;$s.IconLocation=$env:I;$s.Save()"
    r = subprocess.run([places.system(r"WindowsPowerShell\v1.0\powershell.exe"), "-NoProfile", "-Command", ps], env=env, capture_output=True, creationflags=QUIET)
    return link if r.returncode == 0 and link.is_file() else None


STEPS = (("Checking your disc", 2), ("Translating the game", 5), ("Building the game", 34), ("Making the menu art", 45), ("Adding the mods", 11), ("Checking that it starts", 3))


def install(disc, to, rep, jobs=None, textures=None, links=(), steam=False, saves=None):
    """rep.step(name, k, of) starts a step, rep.say(text) tells what is being written, rep.part(done, total) moves the bar; any of
    them may raise Stop (Cancel). The old game stays until the new one has passed its check. textures: off, background or now.
    saves: the save folder, "" for the usual one. None keeps what the install that is there has, for textures and saves."""
    jobs = jobs or max(1, (os.cpu_count() or 4) // 2); to = destination(to); t0 = time.time(); rec = record(to)
    textures = textures or rec.get("textures"); textures = textures if textures in ("background", "now") else "off"
    if saves is None: saves = rec.get("saves")
    elif saves: saves = str(Path(saves).absolute())
    if not saves or os.path.normcase(saves) == os.path.normcase(places.save_home()): saves = None  # the usual one is asked for anew each time
    if saves and swapped_over(saves, to): stop("Please choose a save folder outside the game's own folders.")
    names = [n for n, _ in STEPS] + (["Making the HD textures"] if textures == "now" else [])
    step = lambda n: rep.step(names[n], n, names)
    def free_to_change():
        if hd.playing(to): stop("The game is running. Please close it first.")
        # the background HD worker runs from the install: it would go on with a mix of old and new files, and keep the old ones from being deleted
        if (to / "python").is_dir() and not hd.stop(to, rep.say, rep.check):
            stop("HD textures are still being made in the background, so the update cannot start. Restart this PC, then run Setup again. Nothing was changed.")
    free_to_change()
    to.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(to).free < GAME_MB << 20: stop("There is not enough room in %s: about %d MB is needed." % (to, GAME_MB))
    work = to / ".building"; shutil.rmtree(work, ignore_errors=True); rc, obj, game = work / "recomp", work / "obj", work / "game"
    for d in (obj, game): d.mkdir(parents=True)
    snow = []
    try:
        step(0); rep.say("Reading %s" % disc); check_disc(disc, rep.part)
        env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(work / "zc"), ZIG_LOCAL_CACHE_DIR=str(work / "zc"))
        step(1); rep.say("Turning the game's machine code into C -> %s" % rc); n = translate(disc, rc); rep.say("%d functions translated" % n)
        inc = ["-I" + str(p) for p in (RT / "native", rc, RT / "gen", RT / "sdl" / "include")]
        pre = {p.stem: p for p in (RT / "obj").glob("*.o")}
        own = [p for p in sorted((RT / "native").glob("*.c")) if p.stem not in pre and p.stem not in ("gameui", "lock")]
        cc = lambda s, extra=(): zig(["cc"] + FLAGS + list(extra) + inc + ["-c", str(s), "-o", str(obj / (s.stem + ".o"))], env)
        exe = game / "r3.exe"; ui = RT / "native" / "gameui.c"
        def link():
            rsp = work / "link.rsp"; rsp.write_text("\n".join('"%s"' % p.as_posix() for p in sorted(obj.glob("*.o")) + sorted(pre.values()) + sorted((RT / "lib").iterdir()) + [RT / "sdl" / "SDL3.lib", work / "utf8.res"]), encoding="utf-8")
            zig(["lld-link", "-nologo", "-lldmingw", "-machine:x64", "-subsystem:console", "-entry:mainCRTStartup", "-stack:16777216", "-out:" + str(exe), "@" + str(rsp)], env)
        step(2); parts = sorted(rc.glob("*.c"), key=lambda p: -p.stat().st_size) + own
        with cf.ThreadPoolExecutor(jobs) as ex:
            run = {ex.submit(cc, s): s for s in parts}
            try:
                for k, f in enumerate(cf.as_completed(run), 1): f.result(); rep.say("Compiled %s (%d of %d) -> %s" % (run[f].name, k, len(parts), obj)); rep.part(k, len(parts))
            except BaseException: ex.shutdown(cancel_futures=True); raise
        places.write_utf8(work / "utf8.res"); places.write_lock(work / "machine_lock.h"); cc(RT / "native" / "lock.c", ["-I" + str(work)])  # the game runs on this PC only
        cc(ui, ["-I" + str(RT / "stub")]); link(); shutil.copy(RT / "sdl" / "SDL3.dll", game); rep.say("Wrote the game program, %.1f MB -> %s" % (exe.stat().st_size / 1e6, to / "game" / "r3.exe"))
        snow = winter(disc, game / "mods" / "winter", max(1, jobs - 1))
        step(3); rep.say("Reading the menu font, cursor and sounds from your disc"); art(disc, exe, work); cc(ui, ["-I" + str(work)]); link(); rep.say("Put the menu art into %s" % (to / "game" / "r3.exe"))
        step(4); mods(disc, game / "mods", work / "audio", lambda text: rep.say(text.replace(str(game), str(to / "game")).replace(str(work), str(to))))
        for k, f in enumerate(cf.as_completed(snow), 1): rep.say("Winter forest, area %d of %d -> %s" % (k, len(snow), to / "game" / "mods" / "winter" / ("%d.tofovr" % f.result()))); rep.part(k, len(snow))
        step(5); rep.say("Starting the new game once, hidden")
        r = subprocess.run([str(exe), str(disc), str(work / "check"), "--headless", "--mute", "--no-load-dumps", "--frames", "600"], capture_output=True, text=True, creationflags=QUIET)
        if r.returncode: stop("The finished game did not start (exit %d)." % r.returncode)
        files = {p.relative_to(game).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(game.rglob("*")) if p.is_file()}
        rep.say("Copying the player's tools -> %s" % to)
        made = [("game", game), ("audio", work / "audio")]
        if not (to.is_dir() and os.path.samefile(ROOT, to)):  # Setup run from the installed folder has them in place
            for d in ("python", "upscaler", "engine"):
                shutil.copytree(ROOT / d, work / "copy" / d, ignore=shutil.ignore_patterns("__pycache__")); made.append((d, work / "copy" / d))
            shutil.copy(ROOT / "Play.cmd", to)
        rep.check(); free_to_change()  # the game may have been played while this one was built
        text = json.dumps({"disc": str(disc), "files": files, "textures": textures, "saves": saves}, indent=1)
        try: swap(to, made, lambda: hd.atomic(to / "installed.json", text))  # installed.json last
        except OSError as e: stop("The new files could not be put in place, so nothing was changed. Close the game and any window of its folder, then run Setup again.\n%s" % e)
    except OSError as e: stop("Windows did not allow this: %s" % e)
    finally:
        for f in snow: f.cancel()
        cf.wait(snow); shutil.rmtree(work, ignore_errors=True)
    try: places.remember(to)
    except OSError: rep.say("Setup could not note where the game is. When you update, choose this folder again.")
    for f in links:
        made = shortcut(to, f); rep.say("Shortcut -> %s" % made if made else "The shortcut in %s could not be made; use Play.cmd in %s" % (f, to))
    if steam:
        import steam as S
        try: rep.say("Steam shortcut -> %s" % S.shortcut(NAME, to))
        except (S.SteamError, OSError) as e: rep.say(str(e))
    note = ""
    if textures == "now":
        step(6)
        def say(done, total, text): rep.say(text); total and rep.part(done, total)
        try: hd.run(to, disc, say, rep.check)
        except (hd.HdError, OSError) as e: note = "The game is ready, but not the HD textures. %s" % e
        except Stop: note = "The game is ready. HD textures were stopped early; the rest are made in the background later."
    elif textures == "background": hd.start(to); note = "HD textures are being made in the background. You can play right away."
    return to, time.time() - t0, note
