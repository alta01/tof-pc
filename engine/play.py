"""Check the installed files, open the game's own launcher, then play. Saves are in the save folder (places.saves); settings and
logs stay in <folder>/user."""
import ctypes, hashlib, itertools, json, os, re, shutil, subprocess, sys, time
from pathlib import Path
import hd, places
HOME = Path(__file__).resolve().parent.parent; GAME, USER = HOME / "game", HOME / "user"
OTHER_PC = "This copy of the game was built on another PC. Run Setup on this PC with your own disc image."  # r3 exits 77


def box(text, flags): return ctypes.windll.user32.MessageBoxW(None, text, "Threads of Fate PC", flags | 0x10000)


def fail(text):
    if "--headless" in sys.argv: sys.exit(text)
    box(text, 0x30); sys.exit(1)


def tell(text):
    if "--headless" in sys.argv: print(text, file=sys.stderr)
    else: box(text, 0x40)


def ask(text): return box(text, 0x24) == 6  # Yes or No; 6 is Yes


def unlock(h): ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(h))


FIRST_GRAPHICS = "preset = enhanced\nres_scale = auto\n"  # auto: the screen's height / 240, so 9x at 4K. The preset alone is 1x, dithered


def enable_textures(ini):
    """Turn the launcher's HD textures row on once, when the first pages are there. After that the row is the player's."""
    mark = USER / "hd-on.txt"
    if mark.exists() or not (hd.folder(HOME) / "keys.txt").is_file(): return
    rows = [r for r in ini.read_text().splitlines() if not r.replace(" ", "").startswith("hd_textures=")]
    hd.atomic(ini, "\n".join(rows + ["hd_textures = on"]) + "\n"); mark.write_text("on\n")


def session():
    """Debug tools: a folder for this play session. The five newest are kept."""
    logs = USER / "debug"; logs.mkdir(exist_ok=True)
    for old in sorted(p for p in logs.iterdir() if p.is_dir())[:-4]: shutil.rmtree(old, ignore_errors=True)
    d = logs / time.strftime("%Y%m%d-%H%M%S"); d.mkdir(exist_ok=True); return d


def free(p):
    """p, or p with a number added: a file that is there is never written over."""
    q, n = p, 1
    while q.exists(): n += 1; q = p.with_name(p.name + str(n))
    return q


def carry(files, folder, stem):
    """Copy one set of old save files (a card, or a quick-save slot's thumbnail, mods record and state) into folder, then set the
    originals aside as NAME.moved. It goes under the first of stem, "stem (older install)", ... whose files are absent or already
    the same. The state is last in files, so a set that stopped half way is picked up again. -> the name used"""
    for n in itertools.count():
        name = stem + ("" if not n else " (older install)" if n == 1 else " (older install %d)" % n)
        pairs = [(old, folder / (name + old.name[old.name.index("."):])) for old in files]
        if all(not new.exists() or new.read_bytes() == old.read_bytes() for old, new in pairs): break
    for old, new in pairs:
        if new.exists(): continue
        temp = new.with_name(new.name + ".tof-move"); shutil.copyfile(old, temp)
        if temp.read_bytes() != old.read_bytes(): raise OSError("The copy of %s does not match it." % old)
        os.rename(temp, new)  # never replaces a file
    for old, _ in pairs: os.rename(old, free(old.with_name(old.name + ".moved")))
    return name


def move_saves(s, kept):
    """Saves of the older layout, in user/, go to the save folder. kept gets the names of those that were kept beside newer ones."""
    card = USER / "card1.mcd"
    if card.is_file() and (name := carry([card], s.cards, "memcard1")) != "memcard1": kept.append("memcards\\%s.mcd" % name)
    for state in sorted((USER / "states").glob("slot*.state")):
        if not re.fullmatch(r"slot[0-9]+\.state", state.name): continue  # a .new.state is a save that was never finished
        files = [p for p in (state.with_suffix(".ppm"), state.with_suffix(".mods"), state) if p.is_file()]
        if (name := carry(files, s.states, state.stem)) != state.stem: kept.append("savestates\\statefiles\\%s" % name)


def stamp(p):
    try: return p.stat().st_mtime_ns
    except OSError: return None


def keep_crash(s):
    """A dated folder with the autosave and the log of the run that stopped; the five newest are kept. -> the folder, or None"""
    try:
        t = time.time()
        while (d := s.crashes / time.strftime("%Y%m%d-%H%M%S", time.localtime(t))).exists(): t += 1
        d.mkdir(parents=True)
        for f in (s.auto, s.auto.with_suffix(".mods"), USER / "game.log"):
            if f.is_file(): shutil.copy(f, d)
        others = [p for p in s.crashes.iterdir() if p != d and re.fullmatch(r"[0-9]{8}-[0-9]{6}", p.name) and p.is_dir() and not p.is_symlink() and not os.path.isjunction(p)]
        for p in sorted(others, reverse=True)[4:]: shutil.rmtree(p, ignore_errors=True)
        return d
    except OSError: return None


def play_game(run, s, back):
    """The game, and after a crash the offer to go on from the autosave. run(args) -> the exit code.
    -> (exit code, what to tell the player: None for the usual words, "" for nothing)"""
    state = None
    while True:
        back.unlink(missing_ok=True); before, t0 = stamp(s.auto), time.monotonic()
        code = run(["--load-state", str(state)] if state else [])
        if code in (0, 2, 77): return code, None
        again = state is not None and time.monotonic() - t0 < 60
        kept = keep_crash(s)
        if again: return code, ("The game stopped again (%d). Your memory card is safe. Your other saves can be loaded from the quick menu "
                                "(L3+R3).\n\nDetails: %s" % (code, USER / "game.log"))
        if not kept or stamp(s.auto) in (None, before): return code, None  # no autosave from this run
        if not ask("The game stopped unexpectedly. Continue from the autosave?"): return code, ""
        state = kept / "auto.state"


def main(extra):
    screen = [] if "--window" in extra else ["--fullscreen", "--pad-quit"]; extra = [a for a in extra if a != "--window"]
    try: rec = json.loads((HOME / "installed.json").read_text(encoding="utf-8"))
    except FileNotFoundError: fail("The game is not installed completely. Please run Install again.")
    for n, h in rec["files"].items():
        p = GAME / n
        if not p.is_file() or hashlib.sha256(p.read_bytes()).hexdigest() != h: fail("%s is missing or was changed. Please run Install again." % p)
    if not Path(rec["disc"]).is_file(): fail("Your disc image is no longer at\n%s\n\nPut it back there, or run Install again and choose it." % rec["disc"])
    if hd.playing(HOME): fail("The game is already running.")
    USER.mkdir(exist_ok=True); lock = hd.playing(HOME, hold=True); s = places.saves(rec); kept = []
    try:
        for d in (s.cards, s.states, s.auto.parent): d.mkdir(parents=True, exist_ok=True)  # r3 makes the files, not the folders
        move_saves(s, kept)
    except OSError as e: fail("Your save folder could not be used:\n%s\n\n%s\n\nNo save was lost. Try again, or run Setup and choose another folder under Save games in." % (s.top, e))
    finally:
        if kept: tell("An older install had other saves. Nothing was written over: they are kept beside yours in\n%s\n\n%s" % (s.top, "\n".join(kept)))
    gfx, assist, opts, choice, back = (USER / n for n in ("graphics.ini", "game.ini", "start.txt", "choice.txt", "return.txt"))
    if not gfx.is_file(): hd.atomic(gfx, FIRST_GRAPHICS)
    if rec["textures"] != "off": enable_textures(gfx)
    base = [str(GAME / "r3.exe"), rec["disc"]]; common = ["--no-load-dumps", "--card1", str(s.card1), "--card2", str(s.card2), "--tracks", str(HOME / "audio" / "tracks.json")]
    def rules(): return ["--assist-profile", str(assist)] if assist.is_file() else []
    def saved(): return ["--gfx-profile", str(gfx)] + rules()
    def run(args):
        with open(USER / "game.log", "w", encoding="utf-8", errors="replace") as log: return subprocess.run(base + args, cwd=HOME, stdout=log, stderr=subprocess.STDOUT, creationflags=0x08000000).returncode
    if "--headless" in extra:  # test runs: nothing is asked, and the player's autosave is not written over
        code = run([str(USER / "log")] + common + ["--debug-tools", "off"] + rules() + extra)
        if code == 77: print(OTHER_PC, file=sys.stderr)
        elif code not in (0, 2): keep_crash(s)
        return code
    opts.write_text("continue\tNew game or Continue\n", newline="\n")
    debug = "off"  # Debug tools stay on until the player closes the launcher; the next start is off again
    while True:
        for f in (choice, back): f.unlink(missing_ok=True)
        say = None; code = run([str(USER / "log"), "--launcher", "--debug-tools", debug, "--launch-options", str(opts), "--launch-choice", str(choice), "--gfx-save", str(gfx), "--assist-save", str(assist)] + screen + saved() + extra)
        if code or not choice.is_file(): break
        debug = "on" if "debug_tools=on" in choice.read_text().split() else "off"; logs = session() if debug == "on" else None
        tools = ["--debug-tools", debug] + (["--live", str(logs), "--record", str(logs / "input.txt")] if logs else [])
        hdargs = []
        if rec["textures"] != "off" and gfx.is_file() and "hd_textures = on" in gfx.read_text(): hd.misses(HOME).mkdir(exist_ok=True); hdargs = ["--hd-dump-misses", str(hd.misses(HOME))]
        args = [str(logs or USER / "log")] + common + tools + ["--state-dir", str(s.states), "--auto-state", str(s.auto), "--launcher-return", str(back)] + screen + saved() + hdargs + extra
        code, say = play_game(lambda more: run(args + more), s, back)
        if code or not back.is_file(): break
    if rec["textures"] != "off" and hd.pending(HOME): hd.start(HOME)  # it waits while the game's lock is held
    if code == 77: say = OTHER_PC
    elif code and say is None: say = "The game stopped unexpectedly (%d). Your memory card is safe.\n\nDetails: %s" % (code, USER / "game.log")
    if say: fail(say)  # the lock is still held: Setup says the game is running while this is on screen
    unlock(lock)
    return int(bool(code))


if __name__ == "__main__": sys.exit(main(sys.argv[1:]))
