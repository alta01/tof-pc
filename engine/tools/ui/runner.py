"""Side-view run-cycle silhouettes for the cutscene-skip loading screen -> assets/ui/runner_<hero>.json.

Two sources, both the game's real models:
  model  pose a decoded character bundle (tof/formats/character, character_anim) frame by frame and project it on
         the side view (model z right, -y up), as tools/model/preview.py's second view. Used for Rue
         (assets/disc/files/4586.bin, animation 2, --flip) and works for Maya (0129, animation 2, --flip).
  rip    side views from runtime captures (r3 --rip-at, each built with tools.rip build into <dir>/<frame>/scene.obj)
         of the hero running across the screen. The hero is every OBJ group but the largest by floor extent (the
         scenery), screen_* and 4-vertex groups (drop shadows), keeping those nearest the camera axis (the camera
         follows the player). The floor normal is the area-weighted normal of the scenery faces nearest +y (the built
         OBJ is y-up); the hero is levelled to it and projected along the camera's side axis. Used for Maya (test
         floor 0x268 via TOF_WARP=268@2000 after playtest/mint-continue.txt with the Mint Inn card, RIGHT held from
         video 2400, frames 1700..1734 step 2: one 18-capture cycle).

Output: {"hero", "source", "fps", "frames": [[x0,y0,x1,y1,x2,y2]...]...}. Units: the tallest frame is 1.0 tall; the
feet are at y 0 and y grows down (the figure has y <= 0); x is centred on each frame's vertices; the hero runs right.

    py -3.14 -m tools.ui.runner model BUNDLE ANIM OUT.json --hero rue [--flip]
    py -3.14 -m tools.ui.runner rip SCENES_DIR FIRST,LAST,STEP OUT.json --hero maya [--flip] [--yaw DEG]
"""
import argparse
import json
import math
import os


def _sub(a, b):
    return [a[i] - b[i] for i in range(3)]


def _cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def _norm(a):
    n = math.sqrt(sum(x * x for x in a)) or 1.0
    return [x / n for x in a]


def _dot(a, b):
    return sum(a[i] * b[i] for i in range(3))


def normalise(frames, flip):
    """frames: [[(x, y_up) * 3n]] -> the output units (see the module docstring)."""
    ys = [p[1] for fr in frames for p in fr]
    h = (max(ys) - min(ys)) or 1.0
    out = []
    for fr in frames:
        foot = min(p[1] for p in fr)
        cx = sum(p[0] for p in fr) / len(fr)
        tris = []
        for i in range(0, len(fr) - 2, 3):
            tris.append([round(v, 4) for p in fr[i:i + 3]
                         for v in (((cx - p[0]) if flip else (p[0] - cx)) / h, -(p[1] - foot) / h)])
        out.append(tris)
    return out


def from_model(bundle, anim):
    from tof.formats import character, character_anim
    from tools.model.preview import triangles
    d = open(bundle, "rb").read()
    m = character.parse(d)
    an = character_anim.parse(d)["anims"][anim]
    frames = []
    for f in range(1, an["frames"] + 1):
        verts = character.rest_vertices(m, character_anim.frame_pose(m, an, f))
        frames.append([(p[2], -p[1]) for t in triangles(m, verts) for p in t[:3]])
    return frames


def _load_obj(path):
    V, faces, g = [], [], None
    for line in open(path):
        p = line.split()
        if not p:
            continue
        if p[0] == "v":
            V.append(tuple(map(float, p[1:4])))
        elif p[0] == "g":
            g = p[1]
        elif p[0] == "f":
            faces.append((g, [int(t.split("/")[0]) - 1 for t in p[1:]]))
    return V, faces


def _hero(V, faces):
    groups = {}
    for g, idx in faces:
        groups.setdefault(g, set()).update(idx)

    def extent(ix):
        xs = [V[i][0] for i in ix]
        zs = [V[i][2] for i in ix]
        return (max(xs) - min(xs)) * (max(zs) - min(zs))
    big = max((g for g in groups if not g.startswith("screen")), key=lambda k: extent(groups[k]))
    cand = {}
    for g, ix in groups.items():
        if g == big or g.startswith("screen") or len(ix) <= 4:
            continue
        c = [sum(V[i][k] for i in ix) / len(ix) for k in range(3)]
        cand[g] = abs(c[0] / c[2]) if c[2] else 9.0
    best = min(cand.values())
    keep = {g for g, d in cand.items() if d <= best + 0.08}
    acc = [0.0, 0.0, 0.0]
    for g, idx in faces:
        if g == big:
            p = [V[i] for i in idx]
            c = _cross(_sub(p[1], p[0]), _sub(p[2], p[0]))
            if c[1] < 0:
                c = [-x for x in c]
            if _norm(c)[1] > 0.5:
                acc = [acc[k] + c[k] for k in range(3)]
    return [idx for g, idx in faces if g in keep], _norm(acc)


def from_rips(scenes, first, last, step, yaw_deg=0.0):
    names = [str(n) for n in range(first, last + 1, step)]
    loaded = [_load_obj(os.path.join(scenes, n, "scene.obj")) for n in names]
    up = None
    raw = []
    for V, faces in loaded:
        hf, floor = _hero(V, faces)
        up = up or floor
        raw.append((V, hf))
    side = _norm(_sub([1, 0, 0], [up[i] * up[0] for i in range(3)]))
    fwd = _cross(up, side)
    yaw = math.radians(yaw_deg)
    side = [math.cos(yaw) * side[i] + math.sin(yaw) * fwd[i] for i in range(3)]
    frames = []
    for V, hf in raw:
        pts = []
        for idx in hf:
            q = [(_dot(V[i], side), _dot(V[i], up)) for i in idx]
            for k in range(1, len(q) - 1):
                pts += [q[0], q[k], q[k + 1]]
        # drop stray polygons: any vertex far outside the body's central 90% box
        xs, ys = sorted(p[0] for p in pts), sorted(p[1] for p in pts)
        lx, hx = xs[len(xs) // 20], xs[-len(xs) // 20 - 1]
        ly, hy = ys[len(ys) // 20], ys[-len(ys) // 20 - 1]
        m = 0.35 * (hy - ly)
        keep = []
        for i in range(0, len(pts), 3):
            t = pts[i:i + 3]
            if all(lx - m <= p[0] <= hx + m and ly - m <= p[1] <= hy + m for p in t):
                keep += t
        frames.append(keep)
    return frames


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m tools.ui.runner", description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    a1 = sub.add_parser("model")
    a1.add_argument("bundle")
    a1.add_argument("anim", type=int)
    a1.add_argument("out")
    a2 = sub.add_parser("rip")
    a2.add_argument("scenes")
    a2.add_argument("range")
    a2.add_argument("out")
    a2.add_argument("--yaw", type=float, default=0.0)
    for p in (a1, a2):
        p.add_argument("--hero", required=True)
        p.add_argument("--flip", action="store_true")
        p.add_argument("--fps", type=int, default=30)
    a = ap.parse_args(argv)
    if a.cmd == "model":
        frames, src = from_model(a.bundle, a.anim), "%s animation %d" % (a.bundle.replace("\\", "/"), a.anim)
    else:
        f, l, s = (int(x) for x in a.range.split(","))
        frames, src = from_rips(a.scenes, f, l, s, a.yaw), "rips %s frames %s" % (a.scenes.replace("\\", "/"), a.range)
    data = {"hero": a.hero, "source": src, "fps": a.fps, "frames": normalise(frames, a.flip)}
    with open(a.out, "w") as fh:
        json.dump(data, fh, separators=(",", ":"))
    print(a.out, len(data["frames"]), "frames, triangles per frame", [len(f) for f in data["frames"]][:4])


if __name__ == "__main__":
    main()
