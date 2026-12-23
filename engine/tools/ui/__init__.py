"""Game-styled host UI assets for r3 (F-UI): the game's font, its menu sounds, the feather cursor and the loading-screen
runners. Everything is kept under assets/ui/ (the assets repo); `python -m tools.ui.header OUT.h` turns it into the C
header native/gameui.c embeds (native/build.ps1 runs it).

  glyphs.py   the glyph table of the dialogue font sheets (assets/textures/fonts/dialogue_p*.png)
  font_hd.py  4x AI upscale of those sheets with smooth glyph edges  -> assets/ui/font_hd_p*.png
  sfx.py      render one sound effect from an r3 --spu-log capture    -> assets/ui/sfx_*.wav
  runner.py   side-view run-cycle silhouettes (decoded model or rip)  -> assets/ui/runner_*.json
  header.py   assets/ui + the glyph table -> generated C header
"""
