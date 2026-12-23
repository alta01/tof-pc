# Contributing

Bug reports, fixes and new features are welcome. You do not need to ask first, but for a big change an issue saves work.

## The rules

1. **Nothing from the game.** No disc images, extracted files, textures, sound, game text, translated or decompiled code, saves, save states or memory dumps, in the change or in the discussion. Your own code that reads such things from the player's disc is fine.
2. **Only code you may give away.** Your pull request is under this project's [MIT License](LICENSE). Do not copy or closely rewrite code from emulators such as DuckStation, Mednafen or PCSX: their licenses do not allow it here. Hardware documentation such as [psx-spx](https://psx-spx.consoledev.net/) is fine as a source. If you add someone else's code, say where it is from and add its license to `LICENSES/`.
3. **Say what you tested**, on which Windows version and graphics card.

AI tools are fine to use. You answer for the result.

## Where things are

| Folder | What it holds |
|---|---|
| `engine/` | The installer, the translator and the mod tools (Python) |
| `runtime/native/` | The program the translated game runs in (C) |
| `runtime/native/shaders/` | Shader source (HLSL). `runtime/gen/` holds it compiled |
| `recipe/` | Where the game's functions start and end. Addresses only |

`recipe/`, `runtime/gen/`, `runtime/stub/` and `engine/winter/` are made by tools outside this repository. Please describe a change to them in an issue instead.

## Build and try a change

The compiler, Python, SDL and the upscaler are not in git. They come with the release zip:

1. Unzip a release.
2. Copy `engine`, `recipe` and `runtime` from your checkout over the unzipped folders.
3. If you changed anything in `runtime/native`, delete the unzipped `runtime/obj` folder. It holds ready-made parts of the old code; without it the installer compiles yours.
4. Run `Install.cmd`, or without a window: `python\python.exe -E -s engine\setup.py "your disc.bin" --to "a folder" --yes`

Before you open the pull request, run `python leakcheck.py text .` in your checkout. GitHub runs it too.

## What happens to a pull request

The work on this project happens in a private repository, because it also holds research on the game that cannot be shared. This one is filled from it. So a pull request takes these steps:

1. It is reviewed here.
2. The change is tried in the private repository, with tests that need the disc.
3. If it works, it is merged there, and then your pull request is merged here, under your name.

If it does not work out, you get the reason here. This is a hobby project, so an answer can take a while.
