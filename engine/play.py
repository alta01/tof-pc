"""Check the installed files, open the game's own launcher, then play. Saves and settings live in <folder>/user."""
import ctypes, hashlib, json, os, shutil, subprocess, sys, time
from pathlib import Path
import hd
HOME = Path(__file__).resolve().parent.parent; GAME, USER = HOME / "game", HOME / "user"


def fail(text):
    if "--headless" in sys.argv: sys.exit(text)
    ctypes.windll.user32.MessageBoxW(None, text, "Threads of Fate PC", 0x30 | 0x10000); sys.exit(1)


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


def main(extra):
    screen = [] if "--window" in extra else ["--fullscreen", "--pad-quit"]; extra = [a for a in extra if a != "--window"]
    try: rec = json.loads((HOME / "installed.json").read_text(encoding="utf-8"))
    except FileNotFoundError: fail("The game is not installed completely. Please run Install again.")
    for n, h in rec["files"].items():
        p = GAME / n
        if not p.is_file() or hashlib.sha256(p.read_bytes()).hexdigest() != h: fail("%s is missing or was changed. Please run Install again." % p)
    if not Path(rec["disc"]).is_file(): fail("Your disc image is no longer at\n%s\n\nPut it back there, or run Install again and choose it." % rec["disc"])
    if hd.playing(HOME): fail("The game is already running.")
    USER.mkdir(exist_ok=True); (USER / "states").mkdir(exist_ok=True); lock = hd.playing(HOME, hold=True)
    gfx, assist, opts, choice, back = (USER / n for n in ("graphics.ini", "game.ini", "start.txt", "choice.txt", "return.txt"))
    if not gfx.is_file(): hd.atomic(gfx, FIRST_GRAPHICS)
    if rec["textures"] != "off": enable_textures(gfx)
    base = [str(GAME / "r3.exe"), rec["disc"]]; common = ["--no-load-dumps", "--card1", str(USER / "card1.mcd"), "--tracks", str(HOME / "audio" / "tracks.json")]
    def rules(): return ["--assist-profile", str(assist)] if assist.is_file() else []
    def saved(): return ["--gfx-profile", str(gfx)] + rules()
    def run(args):
        with open(USER / "game.log", "w", encoding="utf-8", errors="replace") as log: return subprocess.run(base + args, cwd=HOME, stdout=log, stderr=subprocess.STDOUT, creationflags=0x08000000).returncode
    if "--headless" in extra: return run([str(USER / "log")] + common + ["--debug-tools", "off"] + rules() + extra)
    opts.write_text("continue\tNew game or Continue\n", newline="\n")
    debug = "off"  # Debug tools stay on until the player closes the launcher; the next start is off again
    while True:
        for f in (choice, back): f.unlink(missing_ok=True)
        code = run([str(USER / "log"), "--launcher", "--debug-tools", debug, "--launch-options", str(opts), "--launch-choice", str(choice), "--gfx-save", str(gfx), "--assist-save", str(assist)] + screen + saved() + extra)
        if code or not choice.is_file(): break
        debug = "on" if "debug_tools=on" in choice.read_text().split() else "off"; logs = session() if debug == "on" else None
        tools = ["--debug-tools", debug] + (["--live", str(logs), "--record", str(logs / "input.txt")] if logs else [])
        hdargs = []
        if rec["textures"] != "off" and gfx.is_file() and "hd_textures = on" in gfx.read_text(): hd.misses(HOME).mkdir(exist_ok=True); hdargs = ["--hd-dump-misses", str(hd.misses(HOME))]
        code = run([str(logs or USER / "log")] + common + tools + ["--state-dir", str(USER / "states"), "--launcher-return", str(back)] + screen + saved() + hdargs + extra)
        if code or not back.is_file(): break
    ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(lock))
    if rec["textures"] != "off" and hd.pending(HOME): hd.start(HOME)
    if code: fail("The game stopped unexpectedly (%d). Your memory card is safe.\n\nDetails: %s" % (code, USER / "game.log"))
    return 0


if __name__ == "__main__": sys.exit(main(sys.argv[1:]))
