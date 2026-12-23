# Contributing

This repository is exported from a private one, where the work happens. A change made here directly is overwritten by the next export, so accepted pull requests are applied there first and come back with it.

Never add anything from the game: disc images, extracted files, textures, sound, text, translated code, saves or memory dumps. Every pull request runs `leakcheck.py text .`, which refuses the common cases. Before a release, a second check compares every file with a real disc.

| Folder | What it holds |
|---|---|
| `engine/` | The installer, the translator and the mod tools (Python) |
| `recipe/` | Where the game's functions start and end. Addresses only |
| `runtime/` | The program the translated game runs in (C) |

The compiler, Python, SDL and the upscaler are only in the release zip.
