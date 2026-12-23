"""The installer without a window: python engine/setup.py [DISC] [--to DIR] [--saves DIR] [--textures off|background|now] [--jobs N] [--link DIR] [--steam] --yes
An install that is there is found and updated, and what was chosen for it is kept."""
import argparse, io, sys, time
import install as I, places


class Console:
    def step(self, name, k, names): print("[%d/%d] %s" % (k + 1, len(names), name), flush=True)
    def say(self, text): print("      " + text, flush=True)
    def part(self, done, total): pass
    def check(self): pass


if isinstance(sys.stdout, io.TextIOWrapper): sys.stdout.reconfigure(errors="replace")  # a path this console cannot show must not stop the install
ap = argparse.ArgumentParser(); ap.add_argument("disc", nargs="?"); ap.add_argument("--to"); ap.add_argument("--jobs", type=int)
ap.add_argument("--saves", help='folder for the save games; "" for My Games in Documents')
ap.add_argument("--textures", choices=("off", "background", "now")); ap.add_argument("--link", action="append", default=[]); ap.add_argument("--steam", action="store_true"); ap.add_argument("--yes", action="store_true"); a = ap.parse_args()
try:
    if not a.yes: raise I.Stop("Add --yes to say that you own the game and made this disc image from your own copy.")
    old = places.previous(); to = I.destination(a.to or old or places.default_home())
    rec = I.record(to) or (I.record(old) if old else {})  # a move keeps what was chosen for the old install
    disc = a.disc or rec.get("disc")
    if not disc: raise I.Stop("Name your disc image: the .bin or .cue file.")
    saves = a.saves if a.saves is not None else rec.get("saves") or ""
    to, secs, note = I.install(I.find_disc(disc), to, Console(), a.jobs, a.textures or rec.get("textures"), a.link, a.steam, saves)
    print("\nReady in %.0f s: %s\n%s" % (secs, to, note))
except I.Stop as e: print("\n" + str(e)); sys.exit(1)
