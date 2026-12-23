/* Game-styled host UI for r3.exe (F-UI): the game's own font (AI-upscaled 4x), its Start-menu panel colours, its feather
 * cursor and menu sounds, and the cutscene-skip "Now Loading" screen with a run-cycle silhouette of the hero.
 *
 * Used by the launcher (launcher.c), the quick menu and the Start-in-cutscene prompt (qmenu.c) and the skip screen
 * (launcher_skip_screen). Everything is drawn in the presenter's logical 640x480 coordinates with render scale 1; text is
 * 20 px tall (the game font at 1:1, the size the game's own menu text has on screen). Host only: nothing here writes
 * guest state. gameui_hero reads guest RAM (the scene player's character id), nothing else.
 * The data (glyph atlas, feather, sounds, runner triangles) is generated at build time from assets/ui by tools/ui/header.py
 * (native/build.ps1). r3.exe only: SDL. */
#ifndef GAMEUI_H
#define GAMEUI_H

/* GUI_SFX_DENY: a press that did nothing (plan 011 item 5.7). It plays assets/ui/sfx_deny.wav when the build has one
 * (GUI_HAVE_SFX_DENY, a capture of the game's own sound like the others) and is silent until then: never the confirm. */
enum { GUI_SFX_OPEN, GUI_SFX_MOVE, GUI_SFX_SELECT, GUI_SFX_DENY };
enum { GUI_TEXT_MENU, GUI_TEXT_DIM, GUI_TEXT_NOTE, GUI_TEXT_WHITE };
enum { GUI_HERO_NONE, GUI_HERO_RUE, GUI_HERO_MINT, GUI_HERO_MAYA };

#define GUI_TEXT_H 20.0f /* text line height in logical pixels */

/* The menu panel colours, sampled from the game's Start menu (frame_v7230 of rue-opening, 2026-11-29). */
#define GUI_PANEL_R 0xD6
#define GUI_PANEL_G 0xBD
#define GUI_PANEL_B 0x7B

void gameui_set_mute(int on);          /* r3 --mute: no menu sounds */
void gameui_sfx(int id);               /* plays at once over any earlier one; no-op if audio cannot open */

float gameui_text(void *r, float x, float y, const char *s, int style); /* -> its width; unknown characters are spaces */
#define GUI_SQUARE "\x05" /* the Square button: the font has circle, triangle and cross only (4 is its yen sign), so gameui.c draws it */
float gameui_text_w(const char *s);
/* As gameui_text, but cut (with "..") to at most max_w pixels wide. */
float gameui_text_fit(void *r, float x, float y, const char *s, int style, float max_w);

void gameui_panel(void *r, float x, float y, float w, float h);         /* tan box with a 2 px dark border */
void gameui_header(void *r, float x, float y, float w, const char *title); /* the game's title tab */
void gameui_selbar(void *r, float x, float y, float w, float h);        /* the highlighted row */
void gameui_cursor(void *r, float text_x, float y);                     /* the feather, its tip just left of text_x */
void gameui_shot(void *r, const char *tag); /* TEST ONLY: TOF_UI_SHOT=PREFIX saves PREFIX_<tag>.bmp once per tag */

int gameui_hero(void); /* GUI_HERO_* of the scene player now (guest RAM), NONE if there is none */
/* The cutscene-skip screen: black, "Now Loading..." and the hero's run cycle (none for MINT/NONE: text only).
 * colour 0/1 picks the hero's first or second colour (Rue green/brown, Maya navy/orange). */
void gameui_loading(void *r, int hero, int colour, unsigned long long elapsed_ms);

#endif
