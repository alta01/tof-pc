/* R3 presenter (Track E): shows gpu_display's VRAM rectangle. Headless functions need no SDL;
 * the window functions live in present.c, which is only built into r3.exe. */
#ifndef TOF_PRESENT_H
#define TOF_PRESENT_H

#include "gp0.h"

/* The displayed rectangle as 24-bit RGB rows (w*h*3 bytes into out, cap bytes). Returns the
 * number of bytes written, or -1 (display off, rgb24/interlace refused, rect outside VRAM). */
int present_capture(u8 *out, size_t cap, s32 *w, s32 *h);
int present_dump_ppm(const char *path);   /* present_capture -> binary PPM; 0 ok */

int present_open(int scale, int fullscreen); /* SDL window (fullscreen: desktop-sized, no cursor); 0 ok */
/* 16:9: the game picture fills a 854 x 480 area; menus and prompts keep their 640 x 480 one, centred. Resizes the window
 * (not a fullscreen one). Call it before the game boots (rt.h rt_wide). */
void present_set_wide(int scale);
int present_frame(void);                  /* upload + show + pump events; 1 = user asked to quit */
int present_pump(void);                   /* events only, no drawing (fast-forward); 1 = quit */
void present_close(void);
/* Resume prompt (launcher.c): a text band drawn over the game picture by present_frame (NULL = none), and
 * whether a mouse button (or a tap streamed as one) went down since the last call. */
void present_set_banner(const char *line1, const char *line2);
int present_take_click(void);
/* Quit countdown (presenter-only: it stores two ints and the draw reads nothing else). held = frames or ms the quit
 * chord has been down, total = how long it takes to quit; held < 0 hides it. present_frame draws it over the picture
 * (replacing the resume banner); present_draw_quit_hold draws it on a renderer (launcher_ff_progress's own screen).
 * Safe headless: no window needed to set it. Returns 1 if something was drawn. */
void present_set_quit_hold(int held, int total);
int present_draw_quit_hold(void *sdl_renderer);
/* Quick menu (qmenu.c). present_set_overlay: fn(SDL_Renderer*) is called by present_frame after everything else is drawn
 * and before the present (NULL = none); the picture under it is the last game frame, redrawn from VRAM each call.
 * present_set_esc_capture(1): Esc no longer quits (present_frame/present_pump keep returning 0 for it); it is
 * reported by present_take_esc instead. present_take_tab: Tab went down since the last call (opens the menu). */
void present_set_overlay(void (*fn)(void *sdl_renderer));
void present_set_esc_capture(int on);
int present_take_esc(void);
int present_take_tab(void);

#endif
