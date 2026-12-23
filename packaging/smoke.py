"""Run the finished .exe once: python packaging/smoke.py SETUP.exe. The setup window must open, close when asked, and leave nothing behind."""
import ctypes, os, subprocess, sys, tempfile, time
from ctypes import wintypes as W
from pathlib import Path
U = ctypes.WinDLL("user32"); PROC = ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM); U.PostMessageW.argtypes = (W.HWND, W.UINT, W.WPARAM, W.LPARAM)


def windows():
    """The setup window is Tk's; the unpacker's own window has the same title but another class."""
    found = []
    def see(h, _):
        c, t = ctypes.create_unicode_buffer(64), ctypes.create_unicode_buffer(128); U.GetClassNameW(h, c, 64); U.GetWindowTextW(h, t, 128)
        if c.value == "TkTopLevel" and t.value == "Threads of Fate PC Setup" and U.IsWindowVisible(h): found.append(h)
        return True
    U.EnumWindows(PROC(see), 0); return found


def screen():
    """Every visible window, its texts, and what has been unpacked: for a failure report."""
    lines = []
    def text(h):
        c, t = ctypes.create_unicode_buffer(64), ctypes.create_unicode_buffer(256); U.GetClassNameW(h, c, 64); U.GetWindowTextW(h, t, 256); return "%s: %s" % (c.value, t.value) if t.value else ""
    def child(h, _): lines.append("    " + text(h)) if U.IsWindowVisible(h) and text(h) else None; return True
    def top(h, _):
        if U.IsWindowVisible(h) and text(h): lines.append(text(h)); U.EnumChildWindows(h, PROC(child), 0)
        return True
    U.EnumWindows(PROC(top), 0)
    return "\n".join(lines + ["%s: %d files" % (p, sum(1 for _ in p.rglob("*"))) for p in left()])


def left(): return {p for p in Path(tempfile.gettempdir()).glob("is-*.tmp")}


before, t0 = left(), time.time(); assert not windows(), "a setup window is already open"
p = subprocess.Popen([str(Path(sys.argv[1]).resolve())])
try:
    while not windows():
        assert p.poll() is None, "the .exe ended early with %s" % p.returncode
        assert time.time() - t0 < 180, "no setup window after 3 minutes. On screen:\n" + screen()
        time.sleep(0.5)
    print("the setup window opened after %.0f s" % (time.time() - t0)); time.sleep(2)
    for h in windows(): U.PostMessageW(h, 0x10, 0, 0)
    code = p.wait(60)
finally:
    if p.poll() is None: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True)
assert code == 0, "exit code %d" % code
assert not left() - before, "left behind: %s" % (left() - before)
print("PASS: it closed and removed its temporary files")
