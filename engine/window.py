"""The setup window: choose the disc and the folder, tick what you want, watch it being built. All the work is in install.py.
An install that is there already fills in what was chosen for it, and is updated."""
import ctypes, os, queue, shutil, subprocess, sys, threading, tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk
import hd, install as I, places, steam
OWN = ("I own a legal copy of Threads of Fate, and this disc image was made from it. This project includes no game code, art or music. "
       "It is not affiliated with or endorsed by the game's publisher. The disc image stays on this PC.")
HD_GB = 4.6  # 3,288 scenery pages at 1.4 MB, from a sample of 30 (2026-12-22)


class App(tk.Tk):
    def __init__(self):
        super().__init__(); self.title("Threads of Fate PC Setup"); self.resizable(False, False); self.protocol("WM_DELETE_WINDOW", self.close)
        self.q, self.cancel, self.worker, self.done_to = queue.Queue(), threading.Event(), None, None
        self.disc, self.to, self.status, self.room = tk.StringVar(), tk.StringVar(value=str(places.previous() or places.default_home())), tk.StringVar(), tk.StringVar()
        self.saves = tk.StringVar(value=str(places.save_home()))
        self.link, self.steam, self.hd, self.when, self.own = tk.BooleanVar(value=True), tk.BooleanVar(), tk.BooleanVar(), tk.StringVar(value="background"), tk.BooleanVar()
        self.seen, self.shown = None, {"disc": "", "saves": self.saves.get(), "textures": (False, "background")}  # what setup filled in itself
        self.body = ttk.Frame(self, padding=20); self.body.grid(); self.options(); self.refresh()

    def head(self, row, text, top=16): ttk.Label(self.page, text=text, font=("Segoe UI Semibold", 11)).grid(row=row, column=0, columnspan=2, sticky="w", pady=(top, 4))

    def options(self):
        self.page = p = ttk.Frame(self.body); p.grid(); p.columnconfigure(0, weight=1); W = 560
        self.head(0, "Your disc image", 0)
        ttk.Label(p, text="North America (USA, Canada)").grid(row=1, column=0, sticky="w")
        ttk.Entry(p, textvariable=self.disc, state="readonly", width=72).grid(row=2, column=0, sticky="we"); ttk.Button(p, text="Browse...", command=self.pick_disc).grid(row=2, column=1, padx=(8, 0))
        ttk.Label(p, textvariable=self.status, wraplength=W).grid(row=3, column=0, columnspan=2, sticky="w", pady=(2, 6))
        ttk.Label(p, text="Japan (Dewprism): not supported yet", state="disabled").grid(row=4, column=0, sticky="w"); ttk.Button(p, text="Browse...", state="disabled").grid(row=4, column=1, padx=(8, 0))
        self.head(5, "Install to")
        ttk.Entry(p, textvariable=self.to, state="readonly", width=72).grid(row=6, column=0, sticky="we"); ttk.Button(p, text="Change...", command=self.pick_to).grid(row=6, column=1, padx=(8, 0))
        ttk.Label(p, textvariable=self.room, wraplength=W).grid(row=7, column=0, columnspan=2, sticky="w", pady=(2, 0))
        self.head(8, "Save games in")
        ttk.Entry(p, textvariable=self.saves, state="readonly", width=72).grid(row=9, column=0, sticky="we"); ttk.Button(p, text="Change...", command=self.pick_saves).grid(row=9, column=1, padx=(8, 0))
        self.head(10, "Options")
        ttk.Checkbutton(p, text="Put a shortcut on the desktop", variable=self.link).grid(row=11, column=0, columnspan=2, sticky="w")
        if steam.root(): ttk.Checkbutton(p, text="Add it to Steam (exit Steam first)", variable=self.steam).grid(row=12, column=0, columnspan=2, sticky="w", pady=(4, 0))
        ttk.Checkbutton(p, text="Install HD textures (about %.1f GB, made on this PC from your disc)" % HD_GB, variable=self.hd, command=self.refresh).grid(row=13, column=0, columnspan=2, sticky="w", pady=(4, 0))
        self.radios = [ttk.Radiobutton(p, text=t, value=v, variable=self.when, command=self.refresh) for v, t in (
            ("background", "In the background: play as soon as the game is ready, textures follow"), ("now", "Now, as part of this setup: about 15 to 35 minutes more on a mid-range graphics card"))]
        for k, r in enumerate(self.radios): r.grid(row=14 + k, column=0, columnspan=2, sticky="w", padx=(28, 0))
        self.head(16, "Before you install")
        ttk.Checkbutton(p, variable=self.own, command=self.refresh).grid(row=17, column=0, sticky="nw"); t = ttk.Label(p, text=OWN, wraplength=W - 20); t.grid(row=17, column=0, columnspan=2, sticky="w", padx=(24, 0))
        t.bind("<Button-1>", lambda e: (self.own.set(not self.own.get()), self.refresh()))
        self.go = ttk.Button(p, text="Install", command=self.begin); self.go.grid(row=18, column=1, sticky="e", pady=(18, 0))

    def follow(self):
        """The folder under Install to is another one: fill in what the install there was made with. What the player changed stays."""
        to = self.to.get()
        if to == self.seen: return
        self.seen = to; rec = I.record(to)
        if not rec: return
        if self.saves.get() == self.shown["saves"]: self.shown["saves"] = str(places.save_home(rec)); self.saves.set(self.shown["saves"])
        if (self.hd.get(), self.when.get()) == self.shown["textures"]:
            was = rec.get("textures"); self.shown["textures"] = (was in ("background", "now"), "now" if was == "now" else "background")
            self.hd.set(self.shown["textures"][0]); self.when.set(self.shown["textures"][1])
        disc = str(rec.get("disc") or "")
        if self.disc.get() == self.shown["disc"] and os.path.isfile(disc): self.set_disc(disc); self.shown["disc"] = self.disc.get()

    def refresh(self):
        self.follow()
        for r in self.radios: r.state(["!disabled" if self.hd.get() else "disabled"])
        p = Path(self.to.get())
        while not p.exists() and p != p.parent: p = p.parent
        made = (hd.folder(self.to.get()) / "scenery.done").is_file()  # textures that are there need no more room
        need = I.GAME_MB / 1000 + (HD_GB if self.hd.get() and not made else 0); free = shutil.disk_usage(p).free / 1e9 if p.exists() else 0; cloud = os.environ.get("OneDrive")
        text = "Needs about %.1f GB. %.0f GB is free there." % (need, free)
        if free < need: text += " That is not enough room."
        elif cloud and Path(self.to.get()).is_relative_to(cloud): text += " This folder is copied to OneDrive, which would upload the game too. Another folder is better."
        bad = I.swapped_over(self.saves.get(), self.to.get())
        if bad: text = "Choose a save folder outside the game's own folders."
        self.go["text"] = "Update" if (Path(self.to.get()) / "installed.json").is_file() else "Install"
        self.room.set(text); self.go.state(["!disabled" if self.disc.get() and self.own.get() and free >= need and not bad else "disabled"])

    def pick_disc(self):
        f = filedialog.askopenfilename(parent=self, title="Choose your Threads of Fate (USA, Canada) disc image", filetypes=[("PlayStation disc image", "*.bin *.cue"), ("All files", "*.*")])
        if f: self.set_disc(f)

    def set_disc(self, f):
        try: self.disc.set(str(I.find_disc(f))); self.status.set("It is checked first.")
        except I.Stop as e: self.disc.set(""); self.status.set(str(e))
        self.refresh()

    def pick_to(self):
        d = filedialog.askdirectory(parent=self, title="Choose where to install", initialdir=str(Path(self.to.get()).parent))
        if d: self.to.set(str(I.destination(d))); self.refresh()

    def pick_saves(self):
        p = Path(self.saves.get())
        while not p.exists() and p != p.parent: p = p.parent
        d = filedialog.askdirectory(parent=self, title="Choose where the save games go", initialdir=str(p))
        if d: self.saves.set(str(Path(d))); self.refresh()

    # ---- progress
    def begin(self):
        verb = self.go["text"]
        if self.steam.get() and steam.running(): return messagebox.showinfo("Steam is open", "Please exit Steam from its own menu, then press %s again. Or untick the Steam option." % verb, parent=self)
        if self.hd.get() and not hd.ready():
            if messagebox.askyesno("HD textures need one more thing", hd.NEEDS + "\n\nDownload it now? Run it, then press %s again. Or untick the HD textures." % verb, parent=self): os.startfile(hd.RUNTIME)
            return
        self.page.destroy(); self.page = p = ttk.Frame(self.body); p.grid(); p.columnconfigure(0, weight=1)
        self.name, self.what = tk.StringVar(value="Starting"), tk.StringVar()
        ttk.Label(p, textvariable=self.name, font=("Segoe UI Semibold", 13)).grid(sticky="w")
        self.bar = ttk.Progressbar(p, length=640, maximum=1000); self.bar.grid(sticky="we", pady=(10, 4)); ttk.Label(p, textvariable=self.what).grid(sticky="w")
        self.log = tk.Text(p, height=16, width=96, font=("Consolas", 9), wrap="char", state="disabled", relief="solid", borderwidth=1); self.log.grid(sticky="we", pady=(12, 12))
        b = ttk.Frame(p); b.grid(sticky="e"); self.b1 = ttk.Button(b, text="Cancel", command=self.stop); self.b1.grid(row=0, column=1); self.b2 = ttk.Button(b, text="Open folder", command=lambda: os.startfile(self.done_to))
        textures = self.when.get() if self.hd.get() else "off"; links = [self.desktop()] if self.link.get() else []; disc, to, add, saves = Path(self.disc.get()), self.to.get(), self.steam.get(), self.saves.get()
        def work():
            try: self.q.put(("done", I.install(disc, to, self, textures=textures, links=links, steam=add, saves=saves)))
            except I.Stop as e: self.q.put(("failed", str(e)))
            except Exception as e: self.q.put(("failed", "Something unexpected went wrong: %s: %s" % (type(e).__name__, e)))
        self.worker = threading.Thread(target=work, daemon=True); self.worker.start(); self.after(60, self.pump)

    @staticmethod
    def desktop():
        b = ctypes.create_unicode_buffer(260); ctypes.windll.shell32.SHGetFolderPathW(None, 0x10, None, 0, b); return b.value

    # called by the engine, from its own thread
    def check(self):
        if self.cancel.is_set(): raise I.Stop("Stopped. Nothing was changed.")
    def step(self, name, k, names): self.check(); self.q.put(("step", (name, k, len(names))))
    def say(self, text): self.check(); self.q.put(("say", text))
    def part(self, done, total): self.check(); self.q.put(("part", (done, total)))

    def pump(self):
        weights = [w for _, w in I.STEPS] + [600]
        while not self.q.empty():
            kind, v = self.q.get()
            if kind == "step":
                name, k, n = v; self.at = k; self.of = sum(weights[:n]); self.base = sum(weights[:k]); self.span = weights[k]
                self.name.set(name); self.what.set("Step %d of %d" % (k + 1, n)); self.bar["value"] = 1000 * self.base / self.of; self.line("\n" + name)
            elif kind == "say": self.line("  " + v)
            elif kind == "part": self.bar["value"] = 1000 * (self.base + self.span * v[0] / v[1]) / self.of
            elif kind == "done": return self.finish(*v)
            else: self.name.set("Setup did not finish"); self.what.set(""); self.line("\n" + v); self.b1.configure(text="Close", command=self.destroy, state="normal"); self.worker = None; return
        self.after(60, self.pump)

    def line(self, text):
        self.log["state"] = "normal"; self.log.insert("end", text.lstrip("\n") + "\n" if self.log.index("end-1c") == "1.0" else text + "\n"); self.log.see("end"); self.log["state"] = "disabled"

    def finish(self, to, secs, note):
        self.worker, self.done_to = None, to; self.bar["value"] = 1000; self.name.set("Ready to play"); self.what.set(note or "Everything was checked.")
        self.line("\nDone in %d min %02d s. The game is in %s" % (secs // 60, secs % 60, to)); self.b2.grid(row=0, column=0, padx=8); self.b1.configure(text="Play", command=self.play)

    def play(self): subprocess.Popen([str(self.done_to / "python" / "pythonw.exe"), "-E", "-s", str(self.done_to / "engine" / "play.py")], cwd=self.done_to); self.destroy()
    def stop(self): self.cancel.set(); self.name.set("Stopping..."); self.b1["state"] = "disabled"
    def close(self): self.stop() if self.worker else self.destroy()


if __name__ == "__main__":
    ctypes.windll.shcore.SetProcessDpiAwareness(1); App().mainloop()
