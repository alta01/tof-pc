"""The optional Steam shortcut: one non-Steam game entry in the last used Steam account. Steam must be closed, because it rewrites its
list when it exits. This never starts or closes Steam. A copy of the old list is kept, and a list that cannot be reproduced exactly is left alone."""
import os, shutil, struct, subprocess, time, zlib
from pathlib import Path
import places


class SteamError(Exception): pass


def root():
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as k: p = Path(winreg.QueryValueEx(k, "SteamPath")[0])
    except OSError: return None
    return p if (p / "userdata").is_dir() else None


def running():
    return "steam.exe" in subprocess.run([places.system("tasklist.exe"), "/FI", "IMAGENAME eq steam.exe", "/NH"], capture_output=True, text=True, creationflags=0x08000000).stdout.lower()


def account(steam):
    """The config folder of the account used last, or None."""
    seen = [d / "config" for d in (steam / "userdata").iterdir() if d.name.isdigit() and d.name != "0" and (d / "config").is_dir()]
    used = lambda c: (c / "localconfig.vdf").stat().st_mtime if (c / "localconfig.vdf").is_file() else 0
    return max(seen, key=used, default=None)


def parse(b, i=0):
    items = []
    while b[i] != 8:
        t = b[i]; j = b.index(0, i + 1); key = b[i + 1:j].decode("utf-8", "surrogateescape"); i = j + 1
        if t == 0: v, i = parse(b, i)
        elif t == 1: j = b.index(0, i); v, i = b[i:j].decode("utf-8", "surrogateescape"), j + 1
        elif t == 2: v = struct.unpack_from("<i", b, i)[0]; i += 4
        else: raise ValueError("unknown entry type %d" % t)
        items.append([t, key, v])
    return items, i + 1


def dump(items):
    text = lambda s: s.encode("utf-8", "surrogateescape") + b"\0"
    return b"".join(bytes([t]) + text(k) + (dump(v) if t == 0 else text(v) if t == 1 else struct.pack("<i", v)) for t, k, v in items) + b"\x08"


def entry(name, exe, folder, options, icon):
    appid = struct.unpack("<i", struct.pack("<I", zlib.crc32((exe + name).encode("utf-8")) | 0x80000000))[0]
    return [[2, "appid", appid], [1, "AppName", name], [1, "Exe", exe], [1, "StartDir", folder], [1, "icon", icon], [1, "ShortcutPath", ""], [1, "LaunchOptions", options],
            [2, "IsHidden", 0], [2, "AllowDesktopConfig", 1], [2, "AllowOverlay", 1], [2, "OpenVR", 0], [2, "Devkit", 0], [1, "DevkitGameID", ""], [2, "DevkitOverrideAppID", 0],
            [2, "LastPlayTime", 0], [1, "FlatpakAppID", ""], [1, "sortas", ""], [0, "tags", []]]


def add(config, name, exe, folder, options, icon):
    """Add the entry, or refresh ours if this folder's one is there already -> the file written."""
    path = Path(config) / "shortcuts.vdf"; raw = path.read_bytes() if path.is_file() else dump([[0, "shortcuts", []]]) + b"\x08"
    try:
        top, end = parse(raw); games = next(v for t, k, v in top if t == 0 and k.lower() == "shortcuts")
    except (ValueError, IndexError, StopIteration, struct.error): raise SteamError("Steam's list of games could not be read, so it was left alone.")
    if dump(top) + raw[end:] != raw: raise SteamError("Steam's list of games has a form this setup does not know, so it was left alone.")
    new = entry(name, '"%s"' % exe, '"%s"' % folder, options, str(icon)); get = lambda g, key: next((f for f in g if f[1].lower() == key.lower()), [0, 0, None])
    mine = [g for t, k, g in games if t == 0 and get(g, "AppName")[2] == name and str(get(g, "StartDir")[2]).strip('"').lower() == str(folder).lower()]
    if mine:
        for key in ("Exe", "LaunchOptions", "icon"):
            if get(mine[0], key)[2] is not None: get(mine[0], key)[2] = get(new, key)[2]
    else: games.append([0, str(max((int(k) for t, k, v in games if k.isdigit()), default=-1) + 1), new])
    out = dump(top) + raw[end:]
    if out == raw: return path
    if path.is_file(): shutil.copy2(path, path.with_name("shortcuts.vdf.tof-%s.bak" % time.strftime("%Y%m%d-%H%M%S")))
    tmp = path.with_name("shortcuts.vdf.tof-new"); tmp.write_bytes(out); os.replace(tmp, path); return path


def shortcut(name, home):
    steam = root(); config = account(steam) if steam else None
    if not config: raise SteamError("No Steam account was found on this PC.")
    if running(): raise SteamError("Steam is open, so its shortcut was not added. Exit Steam and run Setup again.")
    home = Path(home); return add(config, name, home / "python" / "pythonw.exe", home, '-E -s "%s"' % (home / "engine" / "play.py"), home / "game" / "r3.exe")
