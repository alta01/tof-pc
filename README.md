# Threads of Fate PC

Play Threads of Fate on Windows from your own disc. The installer reads your disc image, translates the game on your PC and builds a Windows program from it.

**This download contains no part of the game.** You need your own copy of Threads of Fate (USA, Canada) as a `.bin` file, or a `.cue` that names one `.bin`. Other versions of the disc are not supported yet.

This is an unofficial fan project. It is not made or approved by Square Enix.

## Install

1. Download [ThreadsOfFatePC-Setup.exe](../../releases/latest/download/ThreadsOfFatePC-Setup.exe) and run it.
2. Choose your disc image and a folder, then press Install. It takes a few minutes. New installs go to your own user folder in `AppData\Local\Programs`, not to Documents.
3. Press Play. Later, use the desktop shortcut, or `Play.cmd` in the game's folder.

Windows may say "Windows protected your PC", because the program is new and unsigned. Choose More info, then Run anyway. If there is no such button, Smart App Control is on and blocks it.

You need 64-bit Windows 10 or 11, a graphics card with Direct3D 12 and about 700 MB of space. HD textures need more; the installer shows how much. They also need Microsoft's free [Visual C++ runtime](https://aka.ms/vc14/vc_redist.x64.exe), which most PCs already have.

## Update

Run a newer setup. It finds the copy already on your PC and fills in your choices. The button says Update. Press it.

Your saves stay where they are. Your settings stay too. The update replaces the game's own files, so no old files remain.

If you installed version 0.1.4 into a folder you chose yourself, choose that folder once more. Setup cannot find it by itself.

If the power goes off during an update, run Setup again.

## Where your files are

- **Save games:** in the `My Games` folder, inside `Threads of Fate PC`, inside your Documents folder. Setup has a row called Save games in, where you can choose another folder.
- **Settings and logs:** in the `user` folder of the game.

If you had saves from an older version, the game moves them to the new folder the first time you start it. It copies each save and checks the copy. It keeps the old file under a new name. It never writes over a save you already have. If a different save already sits in the new folder, the older one is kept beside it, and the game tells you where.

If you choose another save folder in a later Setup, the saves you already have stay in the old one. Copy them over yourself if you want them in the new one.

## About the PC lock

The game runs only on the PC where Setup built it, from a disc image on that PC. If you copy the installed folder to another PC, the game stops with a message. Each PC needs its own Setup and its own disc image.

Windows gives each PC an ID, and Setup ties the game to it. The game's program does not contain the ID itself. If you install Windows again, the ID changes: run Setup again. Back up your save folder before you reinstall Windows.

This keeps casual sharing out. It is not copy protection. The program's code is open, so someone who edits the code can remove the check.

HD textures are not locked.

## Autosave and crashes

The game saves an autosave every minute of play, into one file. The autosave is not one of the four save slots. Load it from the quick menu, under the row called Auto. To open the quick menu, hold L3 and R3 for a second, or press Tab. Time on the title screen does not count, so starting the game does not replace your last autosave.

If the game stops unexpectedly, the launcher keeps the autosave and the log in a new folder in `savestates\crashfiles` inside your save folder. It then asks whether to continue from the autosave. Choose Yes to start from that copy. The newest five crash folders are kept.

## What you can change

The launcher opens before the game. All of these are optional:

- **Resolution:** follows your screen, up to 9 times the original at 4K.
- **Widescreen:** 16:9, with more of the scene at both sides. Off at first.
- **Steadier 3D (PGXP)**, a CRT look, and HD textures made on your own PC.
- **Help with platforming**, and skipping the Atelier minigames.
- **Mods:** play as Maya, a different outfit for Rue, and Christmas costumes with a snowy forest.

## Reporting a problem

Turn on "Debug tools" in the launcher, make the problem happen again, and say what you did. Please never attach disc files, saves, save states or memory dumps.

## Change it, or help

Fork it and do what you like. Fixes and new features are welcome as pull requests; [CONTRIBUTING.md](CONTRIBUTING.md) says how to build your changes and what happens to a pull request.

## Licenses

This project's own code is under the [MIT License](LICENSE): use it, change it, share it, fork it, sell it. Keep the license text with it.

Parts made by others keep their own licenses; see the `LICENSES` folder. None of this covers the game itself. Threads of Fate belongs to Square Enix, and so does the game program the installer builds from your disc: please do not share that.
