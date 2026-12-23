/* In-window launcher (--launcher, r3.exe only): a small pad/keyboard menu for the graphics options (gfx.h),
 * shown on the presenter's window before the game boots.
 *
 * It runs after present_open and input_sdl_open and before live_init / boot_run (r3.c), because live.c's HANG
 * watchdog counts its first deadline from live_init: a menu after that would raise a false HANG. It never calls
 * input_provider (that is the recorded pad stream, and menu presses must not land in input.txt): the pad state
 * comes from input_sdl_state, which uses the same bindings as play, so confirm is the PS1 Cross position even
 * when a bindings file swaps Circle and Square. On Start it waits until Cross and Start are released, so the Start
 * press never reaches the game's first frame. Esc or the window's close button quits cleanly (nothing booted).
 *
 * F-LAUNCH (r3 --launch-options FILE): the Start row shows "Start  < label >" and Left/Right cycle the choices (where to
 * start: Continue, a memory card, a crash resume). launcher_run only reports the pick; r3 --launch-choice FILE writes it
 * and exits before booting, and the caller starts the chosen session. Without the flag nothing here changes.
 *
 * TEST ONLY: TOF_LAUNCHER_AUTOCHOICE=ID selects that launch option on open (an unknown id warns and keeps the first),
 * TOF_LAUNCHER_AUTOSTART_MS=N presses Start by itself after N ms (a gate cannot press buttons), and
 * TOF_LAUNCHER_AUTOASSIST=AB[C[D]] (each 0 or 1) sets the Platform assist, Skip Atelier games, Developer mode and Maya on the
 * select screen rows by itself. The dialogue rows (Text speed, Dialogue auto, Cutscene skip) are not part of that
 * digit string: they start from, and are written back to, g_assist (profile / CLI) like the other rows, so the string
 * stays as it was. "Clear seen history" asks for a second Cross (the row shows "Cross to confirm") and then calls
 * dialog_seen_clear(); any other press in between cancels. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "assist.h"
#include "dialog.h"
#include "gameui.h"
#include "gfx.h"
#include "input.h"
#include "live.h"
#include "present.h"
#include "qmenu.h"

int input_sdl_state(PadInput *in); /* input_sdl.c */

#define REPEAT_FIRST_MS 400u
#define REPEAT_NEXT_MS 120u
#define RELEASE_STABLE_POLLS 6
#define RELEASE_MAX_MS 10000u
#define QUIT_HOLD_MS 3000u
#define QUIT_MASK (PAD_L1 | PAD_R1 | PAD_L2) /* r3's --pad-quit chord (R2 drops out over Steam Link) */
#define GO_MASK (PAD_CROSS | PAD_START)

typedef struct Key {
    unsigned pad;     /* PAD_* bit */
    unsigned menu;    /* GFXB_* press */
    int repeats;
    Uint64 down_at, last_fire;
    int held;
} Key;

/* Game-styled (gameui.h): the rows sit in a tan panel at a 22 px pitch; VIS_ROWS are shown and the list scrolls. */
#define ROW_PITCH 22.0f
#define VIS_ROWS 14

/* The help text of the rows that need one (NULL = the generic key help). */
static const char *row_note(const GfxMenu *m, int row) {
    int has_choices = m->launch.n;
    switch (row) {
    case ROW_START:
        if (gfx_menu_is_resume(m))
            return "Crash resumes replay with the crashed session's own settings. The options below apply to fresh starts.";
        return has_choices ? "Left/Right: where to start. Crash resumes start as recorded." : NULL;
    case ROW_RENDERER: return "Hardware: the graphics card draws the picture. Falls back to software if it cannot start.";
    case ROW_RES: return "Hardware renderer's internal resolution. Auto fits the window. Above 1x dithering is off.";
    case ROW_HD: return "AI-upscaled textures (hardware renderer). Pages without one draw as before.";
    case ROW_WIDE: return "Fills a 16:9 screen and shows more of the scene at both sides.";
    case ROW_DEV:
        if (m->tools) return "For reporting a problem: records this session on this PC, and adds Warp and Mark to the menu.";
        return "Developers' map select: Up/Down map, Tri Mint/Rue, X go";
    case ROW_SPEED: return "How fast dialogue text prints. Fast and Instant never skip a message, only the typing.";
    case ROW_AUTO: return "Skip seen: messages you already read advance by themselves. Full auto: all of them.";
    case ROW_CSKIP: return "Start during a cutscene pauses and offers to skip it";
    case ROW_CLEAR: return "Forgets which messages you have read (Skip seen). Cross twice to confirm.";
    default: return NULL;
    }
}

/* The help of the Mods screen's Game rows (gfx.h GFX_GAME_ROWS). */
static const char *game_note(const GfxMenu *m, int row) {
    if (gfx_menu_is_resume(m)) return "Crash resumes replay with the crashed session's own settings.";
    switch (row) {
    case MROW_ASSIST: return "Jumps pressed a moment early, or just after a ledge, still count.";
    case MROW_ATELIER: return "A blue Poppul Purrel by the door offers to skip the games. Rue checked; Mint not tested.";
    case MROW_MAYA: return "Adds Maya as a third slot on New Game. She plays Mint's story.";
    case MROW_MINT: return "Christmas: a Santa hat and a red coat, same moves.";
    case MROW_AIRFORM: return "Rue can open the form menu and change while he jumps or falls.";
    default: return "B: Rue without his hat. Ask: choose at New Game. Christmas: Santa outfit.";
    }
}

/* The key help lines (one line each in the help band). */
#define KEYS_MAIN "Up/Down Move   Left/Right Change   Tri Mods"
#define KEYS_MAIN2 " Select   START Play now   Esc Quit"
#define KEYS_MODS "X on/off   Left/Right load order (top first)"
#define KEYS_MODS2 "Tri back"
#define HELP_W (560.0f - 24.0f) /* the help band's text width: panel width pw less its margins */

/* Word-wrap note into at most 2 lines no wider than w (game font); l1/l2 hold the lines. */
static void wrap2(const char *note, float w, char *l1, char *l2, size_t n) {
    size_t len = strlen(note), cut = len;
    l1[0] = l2[0] = 0;
    if (gameui_text_w(note) > w) {
        char tmp[256];
        cut = 0;
        for (size_t k = 1; k <= len && k < sizeof tmp; k++) {
            if (note[k] != ' ' && note[k] != 0) continue;
            snprintf(tmp, sizeof tmp, "%.*s", (int)k, note);
            if (gameui_text_w(tmp) > w) break;
            cut = k;
        }
        if (!cut) cut = len < n - 1 ? len : n - 1;
    }
    snprintf(l1, n, "%.*s", (int)cut, note);
    snprintf(l2, n, "%s", note[cut] == ' ' ? note + cut + 1 : note + cut);
}

static void draw(SDL_Renderer *r, const GfxMenu *m) {
    static int top;
    GfxMenuRow rows[GFXM_ROWS];
    const float px = 56.0f, py = 56.0f, pw = 560.0f, tx = px + 50.0f;
    float y = py + 8.0f, ph = ROW_PITCH * VIS_ROWS + 12.0f, by = py + ph + 8.0f;
    gfx_menu_rows(m, rows);
    if (m->cursor < top) top = m->cursor;
    if (m->cursor >= top + VIS_ROWS) top = m->cursor - VIS_ROWS + 1;
    if (top > GFXM_ROWS - VIS_ROWS) top = GFXM_ROWS - VIS_ROWS;
    if (top < 0) top = 0;
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    gameui_header(r, px - 16.0f, 14.0f, 300.0f, "Threads of Fate");
    gameui_panel(r, px, py, pw, ph);
    for (int i = top; i < GFXM_ROWS && i < top + VIS_ROWS; i++, y += ROW_PITCH) {
        int sel = i == m->cursor, style = rows[i].selectable ? GUI_TEXT_MENU : GUI_TEXT_DIM;
        float lw;
        if (sel) gameui_selbar(r, px + 6.0f, y - 1.0f, pw - 12.0f, ROW_PITCH - 2.0f);
        lw = gameui_text(r, tx, y, rows[i].label, style);
        if (rows[i].value[0]) { /* the value right-aligned, cut to the room left after the label */
            float room = px + pw - 14.0f - (tx + lw + 16.0f), vw = gameui_text_w(rows[i].value);
            gameui_text_fit(r, vw > room ? tx + lw + 16.0f : px + pw - 14.0f - vw, y, rows[i].value, style, room);
        }
        if (sel) gameui_cursor(r, tx, y);
    }
    if (top > 0) gameui_text(r, px + pw - 22.0f, py - 18.0f, "^", GUI_TEXT_WHITE);
    if (top + VIS_ROWS < GFXM_ROWS) gameui_text(r, px + pw - 22.0f, py + ph - 4.0f, "v", GUI_TEXT_WHITE);
    {
        const char *note = row_note(m, m->cursor);
        char l1[160], l2[160];
        gameui_panel(r, px, by, pw, 54.0f);
        if (note) { /* what the row does, in up to 2 lines */
            wrap2(note, pw - 24.0f, l1, l2, sizeof l1);
            gameui_text_fit(r, px + 12.0f, by + 6.0f, l1, GUI_TEXT_NOTE, pw - 24.0f);
            gameui_text_fit(r, px + 12.0f, by + 28.0f, l2, GUI_TEXT_NOTE, pw - 24.0f);
        } else { /* the Mods count is on the Mods screen: this line must fit the handheld's band */
            gameui_text_fit(r, px + 12.0f, by + 6.0f, KEYS_MAIN, GUI_TEXT_MENU, pw - 24.0f);
            gameui_text_fit(r, px + 12.0f, by + 28.0f, KEYS_MAIN2, GUI_TEXT_MENU, pw - 24.0f);
        }
    }
    gameui_shot(r, "launcher");
    SDL_RenderPresent(r);
}

/* One value-carrying row: label left, value right-aligned and cut to the room after the label (as draw does). */
static void value_row(SDL_Renderer *r, float px, float pw, float tx, float y, const char *label, const char *value, int style,
                      int sel, float label_w) {
    float lw, vw, room;
    if (sel) gameui_selbar(r, px + 6.0f, y - 1.0f, pw - 12.0f, ROW_PITCH - 2.0f);
    lw = gameui_text_fit(r, tx, y, label, style, label_w);
    vw = gameui_text_w(value);
    room = px + pw - 14.0f - (tx + lw + 16.0f);
    gameui_text_fit(r, vw > room ? tx + lw + 16.0f : px + pw - 14.0f - vw, y, value, style, room);
    if (sel) gameui_cursor(r, tx, y);
}

/* The Mods screen (plan 011 D14, item 5.7): section "Game" (the gameplay toggles, gfx_game_rows), then section "Custom
 * scenes" (the user's scene projects in load order, the first applied first and a later one winning a step both
 * change). Triangle on the main menu opens it; Triangle, Circle or Start closes it. mm may be NULL (no project list).
 * Lines: 0 "Game", 1-5 the Game rows, 6 "Custom scenes", 7.. the projects (or "No saved scenes yet"). */
static void draw_mods(SDL_Renderer *r, const GfxMenu *m, const GfxMods *mm) {
    static int top;
    const float px = 56.0f, py = 56.0f, pw = 560.0f, tx = px + 50.0f, hx = px + 20.0f;
    float y = py + 8.0f, ph = ROW_PITCH * VIS_ROWS + 12.0f, by = py + ph + 8.0f;
    char note[200], l1[160], l2[160], head[48];
    GfxMenuRow game[GFX_GAME_ROWS];
    int np = mm ? mm->n : 0, nlines = 1 + GFX_GAME_ROWS + 1 + (np ? np : 1);
    int on_project = m->mcursor >= GFX_GAME_ROWS, p = m->mcursor - GFX_GAME_ROWS;
    int line = on_project ? 2 + m->mcursor : 1 + m->mcursor;
    gfx_game_rows(m, game);
    if (line - 1 < top) top = line - 1 < 0 ? 0 : line - 1; /* keep a section heading above its first row in view */
    if (line >= top + VIS_ROWS) top = line - VIS_ROWS + 1;
    if (top > nlines - VIS_ROWS) top = nlines - VIS_ROWS > 0 ? nlines - VIS_ROWS : 0;
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    gameui_header(r, px - 16.0f, 14.0f, 300.0f, "Mods");
    gameui_panel(r, px, py, pw, ph);
    snprintf(head, sizeof head, "Custom scenes (%d on)", mm ? gfx_mods_count_on(mm) : 0);
    for (int i = top; i < nlines && i < top + VIS_ROWS; i++, y += ROW_PITCH) {
        if (i == 0) gameui_text(r, hx, y, "Game", GUI_TEXT_NOTE);
        else if (i <= GFX_GAME_ROWS) {
            const GfxMenuRow *g = &game[i - 1];
            value_row(r, px, pw, tx, y, g->label, g->value, g->selectable ? GUI_TEXT_MENU : GUI_TEXT_DIM, m->mcursor == i - 1,
                      pw - 120.0f);
        } else if (i == GFX_GAME_ROWS + 1) gameui_text(r, hx, y, head, GUI_TEXT_NOTE);
        else if (!np) gameui_text(r, tx, y, "None yet: save one in the Scene Studio", GUI_TEXT_DIM);
        else {
            int k = i - GFX_GAME_ROWS - 2;
            const GfxMod *md = &mm->mod[k];
            char value[48];
            snprintf(value, sizeof value, "%s%s  %s", gfx_mods_conflict(mm, k) >= 0 ? "conflict  " : "",
                     md->scene ? "scene" : "edit", md->on ? "on" : "off");
            value_row(r, px, pw, tx, y, md->name, value, md->on ? GUI_TEXT_MENU : GUI_TEXT_DIM, m->mcursor == GFX_GAME_ROWS + k,
                      pw - 200.0f);
        }
    }
    if (top > 0) gameui_text(r, px + pw - 22.0f, py - 18.0f, "^", GUI_TEXT_WHITE);
    if (top + VIS_ROWS < nlines) gameui_text(r, px + pw - 22.0f, py + ph - 4.0f, "v", GUI_TEXT_WHITE);
    gameui_panel(r, px, by, pw, 54.0f);
    note[0] = 0;
    if (!on_project) snprintf(note, sizeof note, "%s", game_note(m, m->mcursor)); /* a Game row: what it does */
    else {
        int c = gfx_mods_conflict(mm, p);
        if (c >= 0)
            snprintf(note, sizeof note, "Changes a step that %s changes too. The lower one in this list wins.", mm->mod[c].name);
    }
    if (note[0]) { /* in up to 2 lines */
        wrap2(note, pw - 24.0f, l1, l2, sizeof l1);
        gameui_text_fit(r, px + 12.0f, by + 6.0f, l1, GUI_TEXT_NOTE, pw - 24.0f);
        gameui_text_fit(r, px + 12.0f, by + 28.0f, l2, GUI_TEXT_NOTE, pw - 24.0f);
    } else { /* a project row: the keys */
        gameui_text_fit(r, px + 12.0f, by + 6.0f, KEYS_MODS, GUI_TEXT_MENU, pw - 24.0f);
        gameui_text_fit(r, px + 12.0f, by + 28.0f, KEYS_MODS2, GUI_TEXT_MENU, pw - 24.0f);
    }
    gameui_shot(r, "mods");
    SDL_RenderPresent(r);
}

/* Until Cross and Start are up for a few polls in a row (the press must not reach the game's frame 1).
 * Only those two: over Steam Link the G Cloud's R2 can read as held for minutes (live session
 * 20261115-162659), and waiting for every button made Cross look dead for 10 s. 1 = the user quit meanwhile. */
static int wait_release(void) {
    Uint64 t0 = SDL_GetTicks();
    int stable = 0;
    while (stable < RELEASE_STABLE_POLLS) {
        PadInput pi;
        live_keepalive(); /* the resume prompt calls this after live_init; before it, a harmless store */
        if (present_pump()) return 1;
        if (input_sdl_state(&pi) || !(pi.buttons & GO_MASK)) stable++;
        else stable = 0;
        if (SDL_GetTicks() - t0 > RELEASE_MAX_MS) {
            fprintf(stderr, "r3: warning: a button is still held after %u s; starting anyway\n", RELEASE_MAX_MS / 1000u);
            break;
        }
        SDL_Delay(16);
    }
    return 0;
}

/* ---- resume screens (r3 --handoff-at, windowed) ----
 * TEST ONLY: TOF_HANDOFF_AUTOSTART_MS=N continues the prompt by itself after N ms, and TOF_FF_SHOT=file.bmp saves
 * the progress screen once it passes 50% (a gate cannot press buttons or screenshot a window). */

/* 1 once the quit chord has been held QUIT_HOLD_MS; *since is the hold start (0 = not held). */
static int quit_hold(unsigned buttons, Uint64 now, Uint64 *since) {
    if ((buttons & QUIT_MASK) != QUIT_MASK) {
        *since = 0;
        present_set_quit_hold(-1, QUIT_HOLD_MS);
        return 0;
    }
    if (!*since) *since = now ? now : 1;
    present_set_quit_hold((int)(now - *since), QUIT_HOLD_MS); /* on-screen countdown; presenter-only */
    return now - *since >= QUIT_HOLD_MS;
}

int launcher_ff_quit_held(void) {
    static Uint64 since;
    PadInput pi;
    if (input_sdl_state(&pi)) return 0;
    return quit_hold(pi.buttons, SDL_GetTicks(), &since);
}

void launcher_ff_progress(unsigned frame, unsigned handoff, unsigned long long elapsed_ms) {
    SDL_Renderer *r = (SDL_Renderer *)present_sdl_renderer();
    SDL_FRect box = {16.0f, 116.0f, 288.0f, 12.0f}, fill;
    char pct_line[64], eta[48];
    float pct;
    static int shot_done;
    const char *shot = getenv("TOF_FF_SHOT");
    if (!r || !handoff) return;
    pct = frame >= handoff ? 1.0f : (float)frame / (float)handoff;
    if (frame == 0 || elapsed_ms < 3000u) snprintf(eta, sizeof eta, "estimating time left");
    else {
        unsigned long long left = elapsed_ms * (unsigned long long)(handoff - (frame < handoff ? frame : handoff)) / frame;
        if (left < 60000u) snprintf(eta, sizeof eta, "under a minute left");
        else snprintf(eta, sizeof eta, "about %llu min left", (left + 30000u) / 60000u);
    }
    snprintf(pct_line, sizeof pct_line, "%3d%%   %s", (int)(pct * 100.0f), eta);
    SDL_SetRenderDrawColor(r, 16, 16, 32, 255);
    SDL_RenderClear(r);
    SDL_SetRenderScale(r, 2.0f, 2.0f);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
    SDL_RenderDebugText(r, 16.0f, 72.0f, "Resuming: replaying the session");
    SDL_SetRenderDrawColor(r, 150, 150, 170, 255);
    SDL_RenderDebugText(r, 16.0f, 88.0f, "up to just before the crash");
    SDL_SetRenderDrawColor(r, 230, 230, 230, 255);
    SDL_RenderRect(r, &box);
    fill = box;
    fill.x += 2.0f;
    fill.y += 2.0f;
    fill.h -= 4.0f;
    fill.w = (box.w - 4.0f) * pct;
    SDL_SetRenderDrawColor(r, 255, 224, 64, 255);
    SDL_RenderFillRect(r, &fill);
    SDL_SetRenderDrawColor(r, 230, 230, 230, 255);
    SDL_RenderDebugText(r, 16.0f, 140.0f, pct_line);
    SDL_SetRenderDrawColor(r, 150, 150, 170, 255);
    SDL_RenderDebugText(r, 16.0f, 204.0f, "It waits for you at the end.");
    SDL_RenderDebugText(r, 16.0f, 220.0f, "Hold L1+R1+L2 for 3 s to quit");
    SDL_SetRenderScale(r, 1.0f, 1.0f);
    present_draw_quit_hold(r); /* the quit countdown over the bottom of this screen, while the chord is held */
    if (shot && !shot_done && pct >= 0.5f) { /* TEST ONLY */
        SDL_Surface *s = SDL_RenderReadPixels(r, NULL);
        shot_done = 1;
        if (!s || !SDL_SaveBMP(s, shot)) fprintf(stderr, "r3: ff shot failed: %s\n", SDL_GetError());
        SDL_DestroySurface(s);
    }
    SDL_RenderPresent(r);
}

void launcher_skip_screen(int hero, int colour, unsigned long long elapsed_ms) {
    SDL_Renderer *r = (SDL_Renderer *)present_sdl_renderer();
    static int shot_done;
    const char *shot = getenv("TOF_SKIP_SHOT");
    if (!r) return;
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    if (elapsed_ms) {
        gameui_loading(r, hero, colour, elapsed_ms);
        if (shot && !shot_done && elapsed_ms >= 500u) { /* TEST ONLY */
            SDL_Surface *s = SDL_RenderReadPixels(r, NULL);
            shot_done = 1;
            if (!s || !SDL_SaveBMP(s, shot)) fprintf(stderr, "r3: skip shot failed: %s\n", SDL_GetError());
            SDL_DestroySurface(s);
        }
    }
    present_draw_quit_hold(r);
    SDL_RenderPresent(r);
}

int launcher_handoff_wait(void) {
    const char *auto_env = getenv("TOF_HANDOFF_AUTOSTART_MS");
    Uint64 t0 = SDL_GetTicks(), auto_ms = auto_env ? (Uint64)strtoull(auto_env, NULL, 10) : 0, quit_since = 0;
    PadInput pi;
    int held = 1; /* a button already down when the prompt opens is not a press: wait for it to go up first */
    if (!present_sdl_renderer()) return 0;
    present_take_click(); /* a click from the fast-forward is stale */
    present_set_banner("Ready - press Cross or Start", "(or tap / click) to continue");
    for (;;) {
        int go;
        live_keepalive(); /* paused on purpose: not a HANG */
        if (present_frame()) { /* draws the paused game with the banner and pumps events */
            present_set_banner(NULL, NULL);
            return 1;
        }
        if (input_sdl_state(&pi)) pi.buttons = 0;
        go = present_take_click();
        if (pi.buttons & GO_MASK) {
            if (!held) go = 1;
        } else held = 0;
        if (!go && auto_ms && SDL_GetTicks() - t0 >= auto_ms) go = 1; /* TEST ONLY */
        if (quit_hold(pi.buttons, SDL_GetTicks(), &quit_since)) {
            present_set_banner(NULL, NULL);
            return 1;
        }
        if (go) break;
        SDL_Delay(16);
    }
    present_set_banner(NULL, NULL);
    return wait_release(); /* the press must not reach the game (bounded, like the menu's) */
}

/* The HD textures row's choices: the subdirectories of root that hold keys.txt, sorted by name. */
static SDL_EnumerationResult SDLCALL hd_model_cb(void *ud, const char *dir, const char *name) {
    char **list = (char **)ud, path[1200];
    int n = 0;
    SDL_PathInfo pi;
    while (n < 16 && list[n]) n++;
    size_t dl = strlen(dir);
    snprintf(path, sizeof path, "%s%s%s/keys.txt", dir, dl && (dir[dl - 1] == '/' || dir[dl - 1] == '\\') ? "" : "/", name);
    if (n < 16 && SDL_GetPathInfo(path, &pi) && pi.type == SDL_PATHTYPE_FILE) list[n] = SDL_strdup(name);
    return SDL_ENUM_CONTINUE;
}

static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void hd_models(GfxMenu *m, const char *root) {
    char *list[17] = {0};
    int n = 0;
    SDL_EnumerateDirectory(root ? root : "assets/textures/hd", hd_model_cb, list);
    while (n < 16 && list[n]) n++;
    qsort(list, (size_t)n, sizeof list[0], cmp_name);
    gfx_menu_set_hd_models(m, (const char *const *)list, n);
    for (int i = 0; i < n; i++) SDL_free(list[i]);
}

/* Plan 011 item 5.7 (D6): every fixed help text must fit its band, a key line on one line and a note on two (the
 * handheld showed "Tri Mods (0 o.."). Checked once per launch, so a text the cursor never reaches is checked too;
 * tests/test_mods.py gate_mods_launcher_states fails on either warning. */
static void check_help_fits(const GfxMenu *m) {
    static const char *const keys[] = {KEYS_MAIN, KEYS_MAIN2, KEYS_MODS, KEYS_MODS2};
    char l1[160], l2[160];
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (gameui_text_w(keys[i]) > HELP_W) fprintf(stderr, "r3: warning: launcher help line too wide: %s\n", keys[i]);
    for (int row = 0; row < GFXM_ROWS + GFX_GAME_ROWS; row++) {
        const char *note = row < GFXM_ROWS ? row_note(m, row) : game_note(m, row - GFXM_ROWS);
        if (!note) continue;
        wrap2(note, HELP_W, l1, l2, sizeof l1);
        if (gameui_text_w(l2) > HELP_W) fprintf(stderr, "r3: warning: launcher help note longer than two lines: %s\n", note);
    }
}

/* The sound of one press (gfx.h GFXO_*): the refusal tone when it did nothing (plan 011 item 5.7; only for a fresh
 * press, never for a key-repeat of a held button), the cursor tick for a move or a Left/Right change, the confirm
 * sound for the rest. */
static void press_sfx(int fx, unsigned b, int fresh) {
    if (fx == GFXO_NONE) {
        if (fresh) gameui_sfx(GUI_SFX_DENY);
    } else if (fx == GFXO_MOVED || b & (GFXB_LEFT | GFXB_RIGHT)) gameui_sfx(GUI_SFX_MOVE);
    else gameui_sfx(GUI_SFX_SELECT);
}

int launcher_run(GfxOpts *o, const GfxLaunch *launch, char *chosen, size_t chosen_n, const char *hd_root, GfxMods *mods) {
    SDL_Renderer *r = (SDL_Renderer *)present_sdl_renderer();
    GfxMenu m;
    Key keys[] = {{PAD_UP, GFXB_UP}, {PAD_DOWN, GFXB_DOWN}, {PAD_LEFT, GFXB_LEFT}, {PAD_RIGHT, GFXB_RIGHT},
                  {PAD_CROSS, GFXB_CONFIRM}, {PAD_START, GFXB_START}, {PAD_TRIANGLE, GFXB_BACK}, {PAD_CIRCLE, GFXB_BACK}};
    const char *auto_env = getenv("TOF_LAUNCHER_AUTOSTART_MS");
    const char *auto_rows = getenv("TOF_LAUNCHER_AUTOASSIST"); /* TEST ONLY: "AB[C[D]]", each 0|1: Platform assist, Skip Atelier, Developer mode, Maya */
    Uint64 t0 = SDL_GetTicks(), auto_ms = auto_env ? (Uint64)strtoull(auto_env, NULL, 10) : 0;
    PadInput pi;
    int auto_done = 0, in_mods = 0;
    if (!r) return -1;
    if (mods && getenv("TOF_LAUNCHER_AUTOMODS")) { /* TEST ONLY: set the list and show the Mods screen (TOF_UI_SHOT "mods") */
        if (gfx_mods_set(mods, getenv("TOF_LAUNCHER_AUTOMODS")))
            fprintf(stderr, "r3: warning: TOF_LAUNCHER_AUTOMODS=%s names a project not in the list\n", getenv("TOF_LAUNCHER_AUTOMODS"));
        in_mods = 1;
    }
    if (auto_rows && !((strlen(auto_rows) >= 2 && strlen(auto_rows) <= 4) && strspn(auto_rows, "01") == strlen(auto_rows)))
        auto_rows = NULL;
    gfx_menu_init(&m, o);
    gfx_menu_set_launch(&m, launch);
    hd_models(&m, hd_root);
    if (chosen && chosen_n) chosen[0] = 0;
    if (launch && launch->n && getenv("TOF_LAUNCHER_AUTOCHOICE") && gfx_menu_pick_id(&m, getenv("TOF_LAUNCHER_AUTOCHOICE"))) /* TEST ONLY */
        fprintf(stderr, "r3: warning: TOF_LAUNCHER_AUTOCHOICE=%s is not one of the launch options\n", getenv("TOF_LAUNCHER_AUTOCHOICE"));
    m.assist = g_assist.on; /* the menu starts from the resolved set (profile / CLI), like the gfx rows */
    m.atelier = g_assist.atelier_skip;
    m.maya = g_assist.maya;
    m.costume = g_assist.rue_costume;
    m.mint = g_assist.mint_costume;
    m.airform = g_assist.air_form;
    m.tools = qmenu_debug_tools() >= 0;
    m.dev = m.tools ? qmenu_debug_tools() : g_assist.dev_mode;
    m.speed = g_assist.text_speed;
    m.dauto = g_assist.dialog_auto;
    m.cskip = g_assist.cutscene_skip;
    m.seen = (int)dialog_seen_count(); /* 0 until the history file is opened (r3 opens it, see the open item in the report) */
    check_help_fits(&m);
    /* A button already down when the menu opens counts as held, not as a press. */
    if (!input_sdl_state(&pi))
        for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) keys[k].held = (pi.buttons & keys[k].pad) != 0;
    gameui_sfx(GUI_SFX_OPEN);
    for (;;) {
        Uint64 now;
        int act = GFXM_NONE;
        if (present_pump()) return 1;
        now = SDL_GetTicks();
        if (input_sdl_state(&pi)) return -1;
        for (size_t k = 0; k < sizeof keys / sizeof keys[0] && act == GFXM_NONE; k++) {
            Key *kk = &keys[k];
            int down = (pi.buttons & kk->pad) != 0, fire = 0, fresh = 0;
            if (down && !kk->held) {
                kk->held = 1;
                kk->down_at = kk->last_fire = now;
                fire = fresh = 1;
            } else if (down && (kk->menu & (GFXB_UP | GFXB_DOWN | GFXB_LEFT | GFXB_RIGHT)) && now - kk->down_at >= REPEAT_FIRST_MS &&
                       now - kk->last_fire >= REPEAT_NEXT_MS) {
                kk->last_fire = now;
                fire = 1;
            } else if (!down) kk->held = 0;
            if (fire && in_mods) { /* the Mods screen takes every press until it closes */
                int fx;
                if (gfx_modscreen_press(&m, mods, kk->menu, &fx)) {
                    in_mods = 0;
                    gameui_sfx(GUI_SFX_SELECT);
                } else press_sfx(fx, kk->menu, fresh);
            } else if (fire && kk->menu == GFXB_BACK) { /* Triangle opens the Mods screen; Circle does nothing here */
                if (kk->pad == PAD_TRIANGLE) {
                    in_mods = 1;
                    gameui_sfx(GUI_SFX_OPEN);
                } else gameui_sfx(GUI_SFX_DENY);
            } else if (fire) {
                int fx;
                act = gfx_menu_press_fx(&m, kk->menu, &fx);
                press_sfx(fx, kk->menu, fresh);
            }
        }
        if (act == GFXM_NONE && !auto_done && auto_rows) { /* TEST ONLY: toggle both assist rows once */
            m.assist = auto_rows[0] == '1';
            m.atelier = auto_rows[1] == '1';
            if (auto_rows[2]) m.dev = auto_rows[2] == '1'; /* optional third digit: Developer mode */
            if (auto_rows[3]) m.maya = auto_rows[3] == '1'; /* optional fourth digit: Maya on the select screen */
            auto_done = 1;
        }
        if (act == GFXM_NONE && auto_ms && now - t0 >= auto_ms) act = GFXM_START; /* TEST ONLY */
        if (act == GFXM_CLEAR) { /* the second Cross on "Clear seen history" (gfx.c armed the row on the first) */
            int rc = dialog_seen_clear();
            if (rc) fprintf(stderr, "r3: warning: could not clear the seen-message history\n");
            m.seen = (int)dialog_seen_count();
            act = GFXM_NONE;
        }
        if (act == GFXM_QUIT) return 1;
        if (act == GFXM_START) {
            *o = m.o;
            if (chosen && chosen_n && gfx_menu_choice(&m)) snprintf(chosen, chosen_n, "%s", gfx_menu_choice(&m));
            g_assist.on = m.assist; /* the choice applies to this run; r3 saves it (--assist-save) */
            g_assist.atelier_skip = m.atelier;
            g_assist.maya = m.maya;
            g_assist.rue_costume = m.costume;
            g_assist.mint_costume = m.mint;
            g_assist.air_form = m.airform;
            if (m.tools) qmenu_set_debug_tools(m.dev);
            else g_assist.dev_mode = m.dev;
            g_assist.text_speed = m.speed;
            g_assist.dialog_auto = m.dauto;
            g_assist.cutscene_skip = m.cskip;
            return wait_release();
        }
        if (in_mods) draw_mods(r, &m, mods);
        else draw(r, &m);
        SDL_Delay(16);
    }
}
