<p align="center"><img src="docs/art/dewprism.png" width="320" alt="A turning crystal globe with a rainbow in it, inside three studded bronze bands"></p>

# Threads of Fate PC

Play Threads of Fate on Windows from your own disc. The installer reads your disc image and builds a Windows program from it on your PC.

**This download contains no part of the game.** You need your own copy of Threads of Fate (USA, Canada). Setup does not support other versions of the disc.

This is an unofficial fan project. Square Enix did not make it and did not approve it.

## <a id="install"></a><img src="docs/art/install.svg" width="100%" alt="Install">

You need these things:

- An unmodified disc image: a `.bin` file, or a `.cue` file that names one `.bin`.
- 64-bit Windows 10 or 11.
- A graphics card with Direct3D 12.
- About 700 MB of free space.

To install the game:

1. Download [ThreadsOfFatePC-Setup.exe](../../releases/latest/download/ThreadsOfFatePC-Setup.exe) and run it.
2. If Windows shows "Windows protected your PC", select **More info**, then **Run anyway**. Windows shows this message because the program is new and has no signature.
3. Select your disc image and a folder.
4. Press **Install**. The installation takes a few minutes.
5. Press **Play**.

Later, use the desktop shortcut, or `Play.cmd` in the game's folder.

If **Run anyway** is not there, Smart App Control is on and blocks the program.

HD textures are optional. Setup makes them on your PC, and they need about 4.6 GB more. They also need the free [Visual C++ runtime](https://aka.ms/vc14/vc_redist.x64.exe) from Microsoft. Most PCs have it.

### One PC for each installation

The game runs only on the PC where Setup built it. On another PC, it shows a message and stops. Run Setup on each PC, with a disc image on that PC.

Setup uses the ID that Windows gives your PC. A new installation of Windows changes the ID. If you install Windows again, run Setup again.

This lock prevents casual sharing. It is not copy protection, because the code is open and anyone can remove the check. HD textures have no lock.

## <a id="update-and-saves"></a><img src="docs/art/files.svg" width="100%" alt="Update and saves">

**To update,** run the newer Setup and press **Update**. Setup finds your copy and keeps your saves and settings. If the power fails during an update, run Setup again.

If you put version 0.1.4 in your own folder, select that folder one more time. Setup cannot find it.

| Files | Location |
|---|---|
| Saves | `Documents\My Games\Threads of Fate PC`. You can select another folder in Setup, at **Save games in**. |
| Settings and logs | The `user` folder in the game's folder |

- Before you install Windows again, make a copy of your save folder.
- If you select another save folder later, copy your old saves to it. Setup does not move them.
- The first start moves saves from an older version to the new folder. It does not overwrite a different save. It keeps both and tells you where they are.

### Autosave

The game makes an autosave after each minute of play. It has its own file and does not use one of the four save slots.

To load it, open the quick menu and select **Auto** in the load list. To open the quick menu, hold L3 and R3 for one second, or press Tab.

If the game stops unexpectedly, the launcher asks if you want to continue from the autosave. It also keeps the autosave and the log in `savestates\crashfiles`, in your save folder. It keeps the newest five crash folders.

## <a id="options"></a><img src="docs/art/options.svg" width="100%" alt="Options">

The launcher opens before the game. Each option is your choice:

| Option | What it does |
|---|---|
| Resolution scale | Draws the game at up to 9 times the original resolution. Automatic fits your screen. |
| Widescreen | Shows more of the scene at both sides, in 16:9. It is off at first. |
| PGXP | Makes the 3D picture steadier |
| Post filter | Makes the picture look like an old television (CRT) |
| HD textures | Uses the textures that Setup made on your PC |
| Text speed, Dialogue auto, Cutscene skip | Show text faster, continue text automatically, or skip a scene with Start |
| Platform assist | Makes jumps easier |
| Skip Atelier games | Lets you skip the three minigames at Mel's Atelier |
| Mods | Play as Maya, change Rue's outfit, or use Christmas costumes with a snowy forest |

## <a id="help"></a><img src="docs/art/help.svg" width="100%" alt="Help">

To report a problem:

1. Turn on **Debug tools** in the launcher.
2. Make the problem happen again.
3. Open an issue and say what you did.

Do not attach disc files, saves, save states or memory dumps.

You can also correct a problem or add a feature. [CONTRIBUTING.md](CONTRIBUTING.md) tells you how to build and send a change.

## <a id="license"></a><img src="docs/art/license.svg" width="100%" alt="License">

The code of this project has the [MIT License](LICENSE). You can use, change, share and sell it. Keep the license text with it.

Parts from other people keep their own licenses. They are in the `LICENSES` folder.

These licenses do not include the game. Threads of Fate belongs to Square Enix, and so does the program that Setup builds from your disc. Do not share that program.
