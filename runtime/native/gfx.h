/* r3 graphics options (E0/E1). Opt-in, presenter-only: nothing here reads or writes emulated state.
 * (The one exception is the TEST ONLY --gfx-fault vram-poke, which exists so a gate can prove that the
 * state-equivalence check catches a write. See present.c.)
 *
 * gfx.c is pure C (no SDL, no runtime): flag and profile parsing, resolution, refusals, the ini writer,
 * the gfx.json text and the launcher's menu model. tests/test_gfx.py drives it through native/gfxtest.c.
 * launcher.c (SDL) draws the menu; present.c applies post != none (the SDL GPU render state).
 *
 * Resolution order: vanilla defaults <- preset (CLI --gfx-preset beats a profile's `preset`) <- profile keys
 * <- CLI individual flags. Values that are not built yet are refused where they are read (CLI flag or
 * profile line), so a profile naming one fails with file:line even if a CLI flag would override it. */
#ifndef TOF_GFX_H
#define TOF_GFX_H

#include <stddef.h>

enum { GFX_POST_NONE = 0, GFX_POST_CRT = 1, GFX_POST_CRT_FLAT = 2 };
enum { GFX_PRESET_VANILLA = 0, GFX_PRESET_ENHANCED = 1, GFX_PRESET_CUSTOM = 2 };
enum { GFX_FAULT_NONE = 0, GFX_FAULT_VRAM_POKE = 1 };
/* Who draws the picture (plan 007 E2): the software rasteriser's VRAM (present_capture) or the display-only hardware
 * renderer (native/hwr.c, SDL GPU). The software GPU stays authoritative for the guest either way. */
enum { GFX_RENDERER_SOFTWARE = 0, GFX_RENDERER_HARDWARE = 1 };

/* The resolved values. pgxp (E4, sub-pixel vertex positions from the GTE) is display-only and needs renderer hardware.
 * hd_textures (E5, plan 007 3.3) is "off" or a model: a directory name under the HD root
 * (assets/textures/hd) or a path, holding keys.txt; anything but off needs renderer hardware. */
typedef struct GfxOpts {
    int base;       /* GFX_PRESET_*: the preset the values started from (the one the report is measured against) */
    int post;       /* GFX_POST_* */
    int renderer;   /* GFX_RENDERER_* */
    int res_scale;  /* 1..9, 0 = auto (plan 007 E3); anything but 1 needs renderer hardware */
    int pgxp;       /* 0 or 1; 1 needs renderer hardware */
    int wide;       /* 0 or 1 (16:9, rt.h rt_wide); 1 needs renderer hardware, except headless. The only option the guest
                     * can see (projected x), so a replay of a wide session must be wide too: headless accepts it. */
    char hd[260];   /* "off" | model name | model path */
} GfxOpts;

/* What the command line said. Only the flags that were given are marked. */
typedef struct GfxCli {
    int have_preset, preset;
    int have_post, post;
    int have_renderer, renderer;
    int have_res, res_scale;
    int have_pgxp, pgxp;
    int have_wide, wide;
    int have_hd;
    char hd[260];
    const char *hd_root; /* where model names are looked up (NULL: "assets/textures/hd"); set by the caller, not a flag */
    const char *profile; /* --gfx-profile */
    const char *save;    /* --gfx-save */
    int launcher;        /* --launcher */
    int fault;           /* GFX_FAULT_* (--gfx-fault) */
    const char *launch_options; /* --launch-options (needs --launcher): the Start row's choices, see GfxLaunch */
    const char *launch_choice;  /* --launch-choice (needs --launch-options): write the pick here and exit before booting */
} GfxCli;

/* Tries argv[*i] as a graphics flag (and its value, advancing *i). 1 = consumed, 0 = not a graphics flag,
 * -1 = refused (err holds the full "r3: ..." message; r3 prints it and exits 2). */
int gfx_cli_arg(GfxCli *c, int argc, char **argv, int *i, char *err, size_t errn);

/* Resolves everything and applies the refusals that need the rest of the command line. 0 ok, -1 with the
 * message in err (exit 2). */
int gfx_resolve(const GfxCli *c, int headless, int has_input, GfxOpts *out, char *err, size_t errn);

void gfx_defaults(GfxOpts *o);                       /* vanilla */
int gfx_is_vanilla(const GfxOpts *o); /* wide aside: a headless replay of a wide session may set it */
/* "vanilla" | "enhanced" | "custom": the base preset's name if the values still equal that preset, else "custom"
 * (so `--post crt` alone is "custom", `--gfx-preset enhanced` is "enhanced"). */
const char *gfx_preset_name(const GfxOpts *o);
const char *gfx_post_name(int post);                 /* "none" | "crt" | "crt-flat" */
const char *gfx_renderer_name(int renderer);         /* "software" | "hardware" */

/* The ini text the launcher saves (same format --gfx-profile reads). 0 ok, -1 file error. */
int gfx_save(const char *path, const GfxOpts *o);

/* gfx.json text. renderer: SDL_GetRendererName or "none"; gpu_state: -1 = null, 0 = false, 1 = true. hwr_state: the
 * hardware renderer, -1 = not asked for (null), 0 = asked for but fell back to software (false), 1 = active (true).
 * The JSON keeps "renderer" as the SDL renderer name and reports the option as "renderer_active" ("software" |
 * "hardware": the one actually drawing) and "hwr_ok". res_scale is a number or "auto"; res_active is the internal
 * scale in use (> 0) or null (0: no hardware renderer). hd_textures is the option as given; hd_active (bool) says
 * whether HD textures are being drawn; pgxp_active (bool) says whether PGXP vertices are being drawn;
 * widescreen_active (bool) is what a replay must pass as --widescreen. Returns the length, or -1 if buf is too small. */
int gfx_json(char *buf, size_t n, const GfxOpts *o, const char *renderer, int gpu_state, int hwr_state, int res_active,
             int hd_active, int pgxp_active, int wide_active);

/* The directory of HD model `model` (written to out): a path as given when it has a slash, backslash or colon or starts
 * with '.', else root/model (root NULL: "assets/textures/hd"). 0 when out/keys.txt can be opened, else -1. */
int gfx_hd_dir(const char *root, const char *model, char *out, size_t n);

/* ---- launcher menu model (pure; launcher.c feeds presses and draws the rows) ---- */
enum { GFXM_NONE = 0, GFXM_START, GFXM_QUIT, GFXM_CLEAR }; /* GFXM_CLEAR: the confirmed "Clear seen history" row; launcher.c does the clearing */
enum { GFXB_UP = 1, GFXB_DOWN = 2, GFXB_LEFT = 4, GFXB_RIGHT = 8, GFXB_CONFIRM = 16, GFXB_START = 32,
       GFXB_BACK = 64 /* the Mods screen only: close it (Triangle, Circle) */ };
enum { GFXM_ROWS = 14 };
/* Row indices (cursor values). Selectable rows are everything; Resolution scale, PGXP, HD textures and Widescreen only with
 * renderer hardware. The gameplay rows (Platform assist, Skip Atelier games, Maya, the costumes) are on the
 * Mods screen (plan 011 item 5.7): GFX_GAME_ROWS below. */
enum { ROW_PRESET, ROW_POST, ROW_RENDERER, ROW_RES, ROW_PGXP, ROW_HD, ROW_WIDE, ROW_SPEED, ROW_AUTO, ROW_CSKIP, ROW_CLEAR,
       ROW_START, ROW_QUIT, ROW_DEV };
/* What one press did, so the launcher can sound it (plan 011 item 5.7): nothing (a refusal tone), the cursor moved, or
 * something changed (a value, the Start pick, an armed row, a project or the project order). */
enum { GFXO_NONE, GFXO_MOVED, GFXO_CHANGED };

/* F-LAUNCH: where to start. A --launch-options file is one `<id>	<label>` per line (1..8 lines, id one of
 * continue rue mint resume-rue resume-mint, label 1..30 printable ASCII). The Start row then shows "< label >" and
 * Left/Right cycle it; r3 only picks (--launch-choice), the caller starts the chosen session. */
enum { GFX_LAUNCH_MAX = 8, GFX_LAUNCH_LABEL = 30 };
typedef struct GfxLaunchOpt {
    char id[16];
    char label[GFX_LAUNCH_LABEL + 1];
} GfxLaunchOpt;
typedef struct GfxLaunch {
    int n;
    GfxLaunchOpt opt[GFX_LAUNCH_MAX];
} GfxLaunch;
/* 0 ok, -1 with "r3: FILE:LINE: ..." in err (exit 2). */
int gfx_launch_load(const char *path, GfxLaunch *l, char *err, size_t errn);
/* Writes `choice=<id>
dev_mode=on|off
`. 0 ok, -1 file error. */
int gfx_launch_write(const char *path, const char *id, int dev);

/* The menu also carries the gameplay toggles the Mods screen shows (native/assist.h: "Platform assist", "Skip Atelier
 * games", Maya, the costumes, mid-air transform). They are plain flags here so gfx.c stays free of the runtime;
 * launcher.c copies them from and to g_assist. */
typedef struct GfxMenu {
    GfxOpts o;
    int cursor;  /* row index, always on a selectable row */
    int assist;  /* row "Platform assist": 0 off, 1 on */
    int atelier; /* row "Skip Atelier games": 0 off, 1 on: serves mod M-001, a blue Poppul Purrel by the door offers to
                  * skip the games (Rue checked; Mint not tested) */
    int maya;    /* row "Maya on the select screen": 0 off, 1 on (Mint's route) */
    int costume; /* row "Rue's costume": 0 A (his own), 1 B (hatless), 2 ask on the select screen,
                  * 3 Christmas; launcher.c copies it to g_assist.rue_costume */
    int mint;    /* row "Mint's costume": 0 A (her own), 1 Christmas; g_assist.mint_costume */
    int airform; /* row "Mid-air transform": 0 off, 1 on (g_assist.air_form) */
    int tools;   /* r3 --debug-tools (a player's build): the last row is "Debug tools" instead of "Developer mode" */
    int dev;     /* row "Developer mode" (last, after Quit): 0 off, 1 on; launcher.c copies it to g_assist.dev_mode */
    int speed;   /* row "Text speed": 0 normal, 1 fast, 2 instant (dialog.h DLG_SPEED_*; g_assist.text_speed) */
    int dauto;   /* row "Dialogue auto": 0 off, 1 skip seen, 2 full auto (DLG_AUTO_*; g_assist.dialog_auto) */
    int cskip;   /* row "Cutscene skip": 0 off, 1 on (g_assist.cutscene_skip) */
    int seen;    /* row "Clear seen history": messages read, set by launcher.c (-1 = unknown) */
    GfxLaunch launch; /* the Start row's choices (n == 0: none, the row is the plain "Start game") */
    int pick;    /* index into launch.opt */
    int armed;   /* that row has had its first Cross; the next one returns GFXM_CLEAR. Any other press disarms it. */
    int hd_n;    /* row "HD textures" cycles off, hd_models[0], .., hd_models[hd_n - 1] (gfx_menu_set_hd_models) */
    char hd_models[16][40];
    int mcursor; /* the Mods screen's row: 0 .. GFX_GAME_ROWS - 1 the Game rows, GFX_GAME_ROWS + i project i */
} GfxMenu;

typedef struct GfxMenuRow {
    char label[32];
    char value[40];
    int selectable; /* 0 = greyed (e.g. "needs hardware") */
} GfxMenuRow;

void gfx_menu_init(GfxMenu *m, const GfxOpts *o);
void gfx_menu_set_launch(GfxMenu *m, const GfxLaunch *l); /* NULL or n == 0: no choices */
/* The HD textures row's models (launcher.c lists the model dirs with keys.txt; at most 16, names under 40 characters,
 * longer ones are skipped). */
void gfx_menu_set_hd_models(GfxMenu *m, const char *const *names, int n);
int gfx_menu_pick_id(GfxMenu *m, const char *id);         /* selects that option: 0, or -1 if absent (pick unchanged) */
const char *gfx_menu_choice(const GfxMenu *m);            /* the picked id, or NULL with no choices */
int gfx_menu_is_resume(const GfxMenu *m);                  /* 1 when the pick is a crash resume (id resume-*) */
int gfx_menu_press(GfxMenu *m, unsigned button);     /* one press; returns GFXM_* */
/* gfx_menu_press, and *fx = GFXO_* from what the press changed (GFXO_CHANGED when it returns anything but GFXM_NONE). */
int gfx_menu_press_fx(GfxMenu *m, unsigned button, int *fx);
void gfx_menu_rows(const GfxMenu *m, GfxMenuRow rows[GFXM_ROWS]);

/* ---- Mods screen model (plan 011 D14, item 5.5; launcher.c opens it with Triangle) ----
 * A --mods-options file (written by tools/live from the user's scene projects) is one line per project:
 *   on|off <TAB> edit|scene <TAB> name <TAB> keys
 * in load order (the enabled ones first). name: 1..64 of A-Z a-z 0-9 space _ - (tools/scene/projects.py's rule).
 * keys: the steps the project replaces, deletes or rewords, as comma-separated 8-hex-digit keys, or "-" for none;
 * two enabled projects sharing a key collide and the later in the list wins (plan 011 D13). At most 32 lines, 64
 * keys each. The screen toggles projects and moves them in the order; gfx_mods_write saves the enabled names. */
enum { GFX_MODS_MAX = 32, GFX_MODS_NAME = 64, GFX_MODS_KEYS = 64 };
typedef struct GfxMod {
    char name[GFX_MODS_NAME + 1];
    int on, scene, nkeys;
    unsigned keys[GFX_MODS_KEYS];
} GfxMod;
typedef struct GfxMods {
    int n, cursor;
    GfxMod mod[GFX_MODS_MAX];
} GfxMods;
/* 0 ok, -1 with "r3: FILE:LINE: ..." in err. An empty file is valid (no projects). */
int gfx_mods_load(const char *path, GfxMods *m, char *err, size_t errn);
/* The enabled names in list order, one per line (an empty file when none). 0 ok, -1 file error. */
int gfx_mods_write(const char *path, const GfxMods *m);
/* One press: Up/Down move the cursor (wrapping), Confirm toggles, Left/Right move the project earlier/later (the
 * cursor follows it). Returns 1 on Back or Start (close the screen), else 0. */
int gfx_mods_press(GfxMods *m, unsigned button);
/* For project i: the index of another ENABLED project sharing a step key with it (the nearest one), or -1. Always -1
 * while i is off. */
int gfx_mods_conflict(const GfxMods *m, int i);
int gfx_mods_count_on(const GfxMods *m);
/* TEST ONLY (TOF_LAUNCHER_AUTOMODS): enable exactly the comma-separated names, in that order, before the others.
 * 0 ok, -1 if a name is not in the list (nothing changed). */
int gfx_mods_set(GfxMods *m, const char *csv);

/* The whole Mods screen (plan 011 item 5.7): section "Game", the GFX_GAME_ROWS rows over GfxMenu's flags, then section
 * "Custom scenes", the projects of mods (NULL or n == 0: none). One cursor (GfxMenu.mcursor) runs over both and wraps.
 * Game rows: Left, Right and Confirm toggle (Rue's costume steps A -> B -> Ask -> Christmas -> A); with a crash resume picked they
 * do nothing and show "as recorded" (the resume replays the session's own settings). Project rows: as gfx_mods_press.
 * Returns 1 on Back or Start (close the screen), else 0; *fx = GFXO_*. */
enum { MROW_ASSIST, MROW_ATELIER, MROW_MAYA, MROW_COSTUME, MROW_MINT, MROW_AIRFORM, GFX_GAME_ROWS };
int gfx_modscreen_press(GfxMenu *m, GfxMods *mods, unsigned button, int *fx);
void gfx_game_rows(const GfxMenu *m, GfxMenuRow rows[GFX_GAME_ROWS]);

/* ---- launcher.c (r3.exe only) ---- */
/* Runs the menu on the presenter's window until Start (0), Quit / Esc / window closed (1) or a setup failure
 * (-1). Reads the pad/keyboard through input_sdl_state, never through input_provider, so nothing it sees
 * reaches input.txt. On Start it waits until every button is released. *o is the chosen set. launch (may be NULL) gives the Start
 * row's choices; the picked id is copied to chosen (empty when there are none). hd_root: the directory whose
 * subdirectories with keys.txt the HD textures row offers (NULL: "assets/textures/hd"). */
int launcher_run(GfxOpts *o, const GfxLaunch *launch, char *chosen, size_t chosen_n, const char *hd_root, GfxMods *mods);
/* mods (may be NULL: the Mods screen shows its Game rows and no projects): the Mods screen's project list (Triangle
 * opens the screen); the caller writes it (gfx_mods_write) after Start. TEST ONLY: TOF_LAUNCHER_AUTOMODS=a,b sets it (gfx_mods_set). */

/* Resume screens (r3 --handoff-at, windowed). launcher_ff_progress draws the fast-forward progress screen (frame of
 * handoff, wall time so far). launcher_handoff_wait shows the paused game with a "press to continue" band until
 * Cross or Start is pressed, the window is clicked (0) or the user quits (1: Esc, close, L1+R1+L2 held ~3 s); then
 * it waits for the release of Cross/Start, so the press never reaches the game. launcher_ff_quit_held is 1 once
 * L1+R1+L2 has been held ~3 s during the fast-forward (r3 then quits). All read the pad through input_sdl_state
 * only: the replay's input stream is never touched. */
void launcher_ff_progress(unsigned frame, unsigned handoff, unsigned long long elapsed_ms);
int launcher_handoff_wait(void);
int launcher_ff_quit_held(void);
/* F-DIALOG cutscene skip (windowed): the screen shown while the skip runs unpresented: "Now Loading..." with the hero's
 * run cycle (gameui_loading; hero GUI_HERO_*, colour 0/1, elapsed_ms the skip's wall time). With elapsed_ms 0 it is
 * plain black (the frames just after a skip). TEST ONLY: TOF_SKIP_SHOT=file.bmp saves the first loading screen drawn
 * after 500 ms. */
void launcher_skip_screen(int hero, int colour, unsigned long long elapsed_ms);

/* ---- present.c (r3.exe only) ---- */
/* Switches the presenter to `post`. GFX_POST_CRT and GFX_POST_CRT_FLAT (the same shader; flat has no screen curvature) destroy the renderer and recreates it on the same window as
 * the SDL "gpu" renderer with a DXIL fragment shader (native/shaders/crt_lottes.hlsl). 0 = done (for post
 * none: nothing changed, vanilla renderer). -1 = unavailable: err holds the SDL error, the presenter is back on
 * the vanilla renderer and goes on without the effect. -2 = no renderer at all (fatal). */
int present_set_post(int post, char *err, size_t errn);
const char *present_renderer_name(void);             /* SDL_GetRendererName of the live renderer, or "none" */
void *present_sdl_renderer(void);                    /* the SDL_Renderer* (the launcher draws on it) */
void present_set_fault(int fault);                   /* TEST ONLY: GFX_FAULT_* */
/* Switches the picture to the hardware renderer (hw = 1; native/hwr.c): makes sure the "gpu" renderer is up (it is
 * created even with post none) and initialises hwr on its device at internal scale `scale` (1..9; 0 = auto: output
 * height / 240, followed on window resizes). Call after present_set_post. 0 = active. -1 = unavailable: err holds
 * why, the software picture stays (with post none the vanilla renderer is back). -2 = no renderer at all (fatal).
 * hw = 0: nothing changes, 0. */
int present_set_renderer(int hw, int scale, char *err, size_t errn);
int present_hwr_scale(void);                         /* the internal scale in use (0: hardware not active) */
/* r3 --hwr-compare FILE: every `every`-th presented frame, the display rect from the hardware target and from the
 * software VRAM, as 15-bit words, compared; one line per checked frame and a summary at present_close, both to FILE
 * (the summary also to stderr). The first 3 differing frames are dumped as PPM pairs beside FILE. */
int present_hwr_compare(const char *path, unsigned every);

#endif
