# Threads of Fate PC

Play Threads of Fate on Windows from your own disc. The installer reads your disc image, translates the game on your PC and builds a Windows program from it.

**This download contains no part of the game.** You need your own copy of Threads of Fate (USA, Canada) as a `.bin` file, or a `.cue` that names one `.bin`. Other versions of the disc are not supported yet.

This is an unofficial fan project. It is not made or approved by Square Enix.

## Install

1. Download [ThreadsOfFatePC-Setup.exe](../../releases/latest/download/ThreadsOfFatePC-Setup.exe) and run it.
2. Choose your disc image and a folder, then press Install. It takes a few minutes.
3. Press Play. Later, use the desktop shortcut, or `Play.cmd` in the game's folder.

To update, run a newer setup and choose the same folder. Your saves and settings stay.

Windows may say "Windows protected your PC", because the program is new and unsigned. Choose More info, then Run anyway. If there is no such button, Smart App Control is on and blocks it.

You need 64-bit Windows 10 or 11, a graphics card with Direct3D 12 and about 700 MB of space. HD textures need more; the installer shows how much. They also need Microsoft's free [Visual C++ runtime](https://aka.ms/vc14/vc_redist.x64.exe), which most PCs already have.

## What you can change

The launcher opens before the game. All of these are optional:

- **Resolution:** follows your screen, up to 9 times the original at 4K.
- **Widescreen:** 16:9, with more of the scene at both sides. Off at first.
- **Steadier 3D (PGXP)**, a CRT look, and HD textures made on your own PC.
- **Help with platforming**, and skipping the Atelier minigames.
- **Mods:** play as Maya, a different outfit for Rue, and Christmas costumes with a snowy forest.

Your saves and settings are in the `user` folder of the game.

## Reporting a problem

Turn on "Debug tools" in the launcher, make the problem happen again, and say what you did. Please never attach disc files, saves, save states or memory dumps.

## Change it, or help

Fork it and do what you like. Fixes and new features are welcome as pull requests; [CONTRIBUTING.md](CONTRIBUTING.md) says how to build your changes and what happens to a pull request.

## Licenses

This project's own code is under the [MIT License](LICENSE): use it, change it, share it, fork it, sell it. Keep the license text with it.

Parts made by others keep their own licenses; see the `LICENSES` folder. None of this covers the game itself. Threads of Fate belongs to Square Enix, and so does the game program the installer builds from your disc: please do not share that.
