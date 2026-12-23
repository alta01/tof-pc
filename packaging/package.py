"""Make the installer folder from this repository and public downloads: python packaging/package.py OUT   (Windows, Python 3.12 or newer)

OUT/app is then complete: OUT/app/Install.cmd opens the setup. The compiler, SDL, Python, numpy and the upscaler come from their makers'
own pages; parts.json holds each address and SHA-256, and a file that does not match is refused. Downloads are kept in OUT/parts.
setup.iss turns OUT/app into the single .exe of a release (Inno Setup)."""
import concurrent.futures as cf, hashlib, json, os, re, shutil, subprocess, sys, tarfile, urllib.request, zipfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
SOURCE = ("engine", "recipe", "runtime", "LICENSES", "README.md", "LICENSE", "Install.cmd", "Play.cmd")
GNU = ["-target", "x86_64-windows-gnu", "-mcpu=x86_64_v2"]


def part(name, cache):
    """A download from parts.json, checked and unpacked -> its folder."""
    p = json.loads((HERE / "parts.json").read_text())[name]; f, to = cache / p["url"].rsplit("/", 1)[1], cache / ("%s-%s" % (name, p["sha256"][:12]))
    if to.is_dir(): return to
    cache.mkdir(parents=True, exist_ok=True)
    if not f.is_file():
        print("downloading", p["url"], flush=True); t = f.with_name(f.name + ".tmp")
        with urllib.request.urlopen(p["url"], timeout=60) as r, open(t, "wb") as o: shutil.copyfileobj(r, o)
        os.replace(t, f)
    with open(f, "rb") as i: got = hashlib.file_digest(i, "sha256").hexdigest()
    if got != p["sha256"]: sys.exit("%s is not the file parts.json names (sha256 %s)" % (f, got))
    t = to.with_name(to.name + ".tmp"); shutil.rmtree(t, ignore_errors=True)
    if f.name.endswith(".tar.gz"):
        with tarfile.open(f) as z: z.extractall(t, filter="data")
    else:
        with zipfile.ZipFile(f) as z: z.extractall(t)
    os.replace(t, to); return to


def inside(folder):
    """The one folder that an archive holds."""
    d, = [p for p in folder.iterdir() if p.is_dir()]; return d


def toolchain(zig, to):
    """Zig's C compiler with only what a Windows program needs."""
    (to / "lib/libc/include").mkdir(parents=True)
    for f in ("zig.exe", "LICENSE"): shutil.copy(zig / f, to)
    for n in ("c", "c.zig", "compiler", "compiler_rt", "compiler_rt.zig", "include", "std", "ubsan_rt.zig", "zig.h", "libunwind", "libc/mingw", "libc/include/any-windows-any"):
        a = zig / "lib" / n; shutil.copytree(a, to / "lib" / n) if a.is_dir() else shutil.copy(a, to / "lib" / n)


def libraries(zig, to, work):
    """The start code and Windows import libraries, which Zig builds when it links a first program."""
    if work.exists(): shutil.rmtree(work)
    work.mkdir(parents=True); (work / "a.c").write_text("int main(void) { return 0; }\n")
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(work / "cache"), ZIG_LOCAL_CACHE_DIR=str(work / "cache"))
    subprocess.run([str(zig), "cc", *GNU, "-s", str(work / "a.c"), "-o", str(work / "a.exe")], env=env, check=True); to.mkdir()
    for n in ["crt2.obj"] + (HERE / "libs.txt").read_text().split():
        got = list((work / "cache").rglob(n)); kinds = {f.read_bytes() for f in got}  # it may make the same file twice
        if len(kinds) != 1: sys.exit("Zig made %d different files called %s; one was expected" % (len(kinds), n))
        shutil.copy(got[0], to)


def python(src, numpy, to):
    """A private Python with tkinter and numpy, without tests, pip and developer files."""
    to.mkdir()
    for f in ("python.exe", "pythonw.exe", "python3.dll", "python312.dll", "vcruntime140.dll", "vcruntime140_1.dll", "LICENSE.txt"): shutil.copy(src / f, to)
    skip = shutil.ignore_patterns("test", "idlelib", "turtledemo", "ensurepip", "site-packages", "__pycache__", "lib2to3", "venv")
    shutil.copytree(src / "Lib", to / "Lib", ignore=skip); shutil.copytree(src / "DLLs", to / "DLLs", ignore=shutil.ignore_patterns("_test*", "*.pdb", "*.ico"))
    shutil.copytree(src / "tcl", to / "tcl", ignore=shutil.ignore_patterns("demos", "*.lib", "*.sh"))
    for d in numpy.iterdir(): shutil.copytree(d, to / "Lib/site-packages" / d.name, ignore=shutil.ignore_patterns("tests", "__pycache__", "*.pyi", "*.lib"))


def objects(app, work):
    """Compile the runtime once here, so that the player's PC compiles only the game."""
    sys.path.insert(0, str(app / "engine")); import install as S; S.ZIG = app / "toolchain/zig.exe"; rt = app / "runtime"; (rt / "obj").mkdir()
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(work / "cache"), ZIG_LOCAL_CACHE_DIR=str(work / "cache")); inc = ["-I" + str(rt / d) for d in ("native", "gen", "sdl/include")]
    def one(c): S.zig(["cc", *S.FLAGS, *inc, "-c", str(c), "-o", str(rt / "obj" / (c.stem + ".o"))], env)
    with cf.ThreadPoolExecutor(4) as ex: list(ex.map(one, [c for c in sorted((rt / "native").glob("*.c")) if c.stem not in ("gameui", "lock")]))  # gameui needs art from the player's disc, lock the player's PC


def neutral(files, roots):
    """The build PC's folder names, which compilers write into objects, become a made-up name of the same length."""
    fake = "C:/build" + "/tofpc" * 60
    for f in files:
        b = f.read_bytes()
        for r in sorted({str(r) for r in roots}, key=len, reverse=True):
            for v in (r, r.replace("\\", "/"), r.replace("\\", "\\\\")): b = re.sub(re.escape(v.encode()), fake[:len(v)].encode(), b, flags=re.I)
        f.write_bytes(b)


def finish(app, cache):
    """Add everything that is not this project's own source to a folder that holds SOURCE."""
    app, cache = Path(app).resolve(), Path(cache).resolve(); work = cache / "work"; rt = app / "runtime"
    with cf.ThreadPoolExecutor(5) as ex: zig, sdl, py, numpy, up = ex.map(lambda n: part(n, cache), ("zig", "sdl", "python", "numpy", "upscaler"))
    zig, sdl, py = inside(zig), inside(sdl), inside(py)
    toolchain(zig, app / "toolchain"); libraries(app / "toolchain/zig.exe", rt / "lib", work); python(py, numpy, app / "python")
    (rt / "sdl").mkdir(); shutil.copytree(sdl / "include", rt / "sdl/include")
    for f in ("SDL3.lib", "SDL3.dll"): shutil.copy(sdl / "lib/x64" / f, rt / "sdl")
    u = app / "upscaler"; (u / "models").mkdir(parents=True); shutil.copy(up / "realesrgan-ncnn-vulkan.exe", u)  # not its vcomp140.dll: see hd.ready
    for f in (up / "models").glob("realesrgan-x4plus-anime.*"): shutil.copy(f, u / "models")
    subprocess.run([str(app / "toolchain/zig.exe"), "cc", *GNU, "-O2", "-municode", "-s", "-o", str(u / "texprep.exe"), str(HERE / "texprep.c")], check=True,
                   env=dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(work / "cache"), ZIG_LOCAL_CACHE_DIR=str(work / "cache")))
    objects(app, work); neutral([*(rt / "obj").iterdir(), *(rt / "lib").iterdir(), u / "texprep.exe"], (app, cache, HERE.parent, Path.cwd()))
    Z = app / "LICENSES"
    for a, b in ((zig / "LICENSE", "zig.txt"), (sdl / "LICENSE.txt", "SDL3.txt"), (py / "LICENSE.txt", "python.txt")): shutil.copy(a, Z / b)
    for f in numpy.glob("*.dist-info/licenses/**/LICENSE.txt"): shutil.copy(f, Z / ("numpy-%s.txt" % f.parent.name))
    for d in list(app.rglob("__pycache__")): shutil.rmtree(d)


def main(argv):
    if len(argv) != 1: print(__doc__); return 2
    out = Path(argv[0]).resolve(); root, app = HERE.parent, out / "app"
    if app.exists() and not (app / "engine/install.py").is_file(): sys.exit("%s holds something else" % app)
    shutil.rmtree(app, ignore_errors=True); app.mkdir(parents=True)
    for s in SOURCE: shutil.copytree(root / s, app / s, ignore=shutil.ignore_patterns("__pycache__")) if (root / s).is_dir() else shutil.copy(root / s, app)
    finish(app, out / "parts"); print("%d files in %s" % (sum(p.is_file() for p in app.rglob("*")), app)); return 0


if __name__ == "__main__": sys.exit(main(sys.argv[1:]))
