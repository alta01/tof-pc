# Contributing

Bug reports, corrections and new features are welcome. You do not have to ask first. For a large change, open an issue before you start.

## The rules

1. **Do not send anything from the game.** This rule includes disc images, extracted files, textures, sound, text, translated code, saves, save states and memory dumps. It applies to the change and to the discussion. You may send your own code that reads these things from the player's disc.
2. **Send only code that you may give away.** Your pull request gets the [MIT License](LICENSE) of this project.
   - Do not copy or closely rewrite code from emulators such as DuckStation, Mednafen or PCSX. Their licenses do not permit it.
   - You may use hardware documentation such as [psx-spx](https://psx-spx.consoledev.net/).
   - If you add code from another person, say where it is from and put its license in `LICENSES/`.
3. **Say what you tested.** Give the Windows version and the graphics card.

You may use AI tools. You are responsible for the result.

## Where things are

| Folder | Holds |
|---|---|
| `engine/` | The installer, the translator and the mod tools (Python) |
| `runtime/native/` | The program that runs the translated game (C) |
| `runtime/native/shaders/` | The shader source (HLSL). `runtime/gen/` holds the compiled shaders. |
| `recipe/` | The start and end address of each game function |
| `packaging/` | The scripts that make the installer |
| `docs/art/` | The pictures of the README. They are original work. |

Tools outside this repository make `recipe/`, `runtime/gen/`, `runtime/stub/`, `engine/winter/` and `docs/art/`. To change one of them, open an issue.

## Build and try a change

You need Windows and Python 3.12 or newer. Do these steps in your checkout:

1. Make the installer folder: `python packaging/package.py C:\tof-build`. The first run downloads about 210 MB: the compiler, Python, SDL and the upscaler.
2. Open Setup: `C:\tof-build\app\Install.cmd`.

To install without a window, run this command:

```powershell
C:\tof-build\app\python\python.exe -E -s C:\tof-build\app\engine\setup.py "your disc.bin" --to "a folder" --yes
```

After each change, do both steps again.

Before you open a pull request, run `python leakcheck.py text .` in your checkout. GitHub runs the same check. It also builds a test `.exe` that you can download from the checks of the pull request.

## What happens to a pull request

The main work is in a private repository, because it holds research that nobody may share. This public repository is a copy of a part of it.

1. We review your pull request here.
2. We try the change in the private repository, with tests that need the disc.
3. If it works, we merge it there. Then we merge your pull request here, under your name. The merge makes a new release.

If it does not work, we tell you why. This is a hobby project, so an answer can take some time.
