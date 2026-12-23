"""The installer without a window: python engine/setup.py DISC [--to DIR] [--textures off|background|now] [--jobs N] [--link DIR] [--steam] --yes"""
import argparse, sys, time
import install as I


class Console:
    def step(self, name, k, names): print("[%d/%d] %s" % (k + 1, len(names), name), flush=True)
    def say(self, text): print("      " + text, flush=True)
    def part(self, done, total): pass
    def check(self): pass


ap = argparse.ArgumentParser(); ap.add_argument("disc"); ap.add_argument("--to", default=str(I.documents())); ap.add_argument("--jobs", type=int)
ap.add_argument("--textures", choices=("off", "background", "now"), default="off"); ap.add_argument("--link", action="append", default=[]); ap.add_argument("--steam", action="store_true"); ap.add_argument("--yes", action="store_true"); a = ap.parse_args()
try:
    if not a.yes: raise I.Stop("Add --yes to say that you own the game and made this disc image from your own copy.")
    to, secs, note = I.install(I.find_disc(a.disc), a.to, Console(), a.jobs, a.textures, a.link, a.steam)
    print("\nReady in %.0f s: %s\n%s" % (secs, to, note))
except I.Stop as e: print("\n" + str(e)); sys.exit(1)
