/* Platforming assist (enhancement E6): jump buffering and coyote time for the player. Opt-in, default off.
 *
 * Mechanism (rt.h, tools/recomp/driver.py): every address in native/assist.csv (address,name) is generated as
 *     void o_<a>(Cpu *c) { ...the original: translated body or decomp replacement... }
 *     void f_<a>(Cpu *c) { if (g_assist.on) assist_<name>(c, o_<a>); else o_<a>(c); }
 * so with the assist off every call runs the original, exactly as an unhooked build. A hook must call orig
 * exactly once.
 *
 * Hooks (only for the player actor, the one the pointer at 0x800a76b8 names; any other actor runs orig as is):
 *   assist_jumpqueue (8001ea34, a0 = actor, a1 = newly pressed logical buttons, 0x40 = jump). The game drops a
 *     jump press while the actor is jumping (+0x330 == 1 and !(+0x446 & 1)). Such a press arms a buffer of
 *     buffer_ticks logic ticks (the game calls 8001ea34 twice per tick for the player: assist.c); on a later
 *     call with +0x330 == 0 the hook ORs 0x40 into a1 before orig, so the game queues the jump through its own
 *     code. A new real press re-arms or clears it. Only an argument register changes; guest memory is written
 *     only by the game.
 *   assist_dispatch (8001ec60, a0 = actor, the action dispatcher). The game refuses a queued jump when the
 *     actor is 33 or more units above the floor (+0xa8). If the next queued action is a jump, +0x330 == 0,
 *     +0xa8 >= 33 and the actor left the ground (flag 0x200 of +0x84) without jumping at most coyote_ticks
 *     calls ago, the hook writes +0xa8 = 0 and a falling vy (+0x4e) = 0 for the call, then restores +0xa8.
 *     This writes guest state, which the enhancement track allows only for E6 with the assist on
 *     (docs/ENHANCEMENTS.md). One call is one game logic tick (30 Hz).
 *
 * Options (r3): --assist on|off, --atelier-skip on|off, --maya on|off, --rue-costume a|b|ask|christmas,
 * --mint-costume a|christmas, --assist-profile F,
 * --assist-save F (launcher only), and the dialogue options (dialog.h) --text-speed normal|fast|instant,
 * --dialog-auto off|seen|full, --auto-delay N, --cutscene-skip on|off (ini "key = value": assist, atelier_skip, maya,
 * rue_costume, mint_costume, coyote_ticks, buffer_ticks, text_speed, dialog_auto, auto_delay, cutscene_skip; # comments). Order:
 * defaults <- profile <- CLI. An unknown key, a bad value, a tick count outside 0..15 or an auto_delay outside 0..600
 * is refused with a message (r3 exits 2). The option code is pure C; tests/test_assist.py builds it with
 * native/assisttest.c and no runtime. */
#ifndef TOF_ASSIST_H
#define TOF_ASSIST_H

#include <stddef.h>

#include "rt.h"

#define RUE_ASK 2 /* rue_costume: ask on the select screen */
#define RUE_CHRISTMAS 3

typedef struct AssistOpts {
    int on;           /* 0 = every hooked function runs its original */
    int coyote_ticks; /* 0..15, default 4 */
    int buffer_ticks; /* 0..15, default 5 */
    int atelier_skip; /* 1 = r3 serves mod M-001 (<exe dir>\mods\m001.tofovr, r3.c on_disc); independent of `on` */
    int maya;         /* 1 = serve the title with Maya as a third select slot (maya.c, later); independent of `on` */
    int rue_costume;  /* 0 = Rue's own model (Costume A), 1 = hatless Rue (Costume B; costume.c, models.h), 2 = ask
                       * on the select screen (RUE_ASK: the title is served with Rue's prompt, maya.c; A until the
                       * choice, which costume.c then stores here), 3 = Christmas (RUE_CHRISTMAS, dress.h) */
    int mint_costume; /* 0 = Mint's own model, 1 = Christmas (dress.h) */
    int dev_mode;     /* 1 = developer mode: assist_devmode makes 800572f8 report a developer disc (assist.csv gate
                       * "dev_mode", independent of `on`). Set by --dev-mode or the launcher row; not in the profile. */
    /* Dialogue conveniences (F-DIALOG, dialog.h); all independent of `on`. */
    int text_speed;    /* DLG_SPEED_*: 0 normal, 1 fast, 2 instant */
    int dialog_auto;   /* DLG_AUTO_*: 0 off, 1 seen (skip read messages), 2 full (also unread ones after auto_delay) */
    int auto_delay;    /* video frames an unread message waits in Full mode, 0..ASSIST_AUTO_DELAY_MAX, default 90 */
    int cutscene_skip; /* 1 = Start during a cutscene offers to skip it */
    int air_form; /* 1 = Rue can change form while jumping or falling (the assist_form* hooks); independent of `on` */
} AssistOpts;

extern AssistOpts g_assist;

typedef void (*AssistOrig)(Cpu *c);

/* The hooks named in native/assist.csv (generated funcs.h declares them too). */
void assist_jumpqueue(Cpu *c, AssistOrig orig);
void assist_dispatch(Cpu *c, AssistOrig orig);
/* Developer mode (assist.csv gate "dev_mode"). 800572f8 returns 1 when archive section 6 file 25 is 8 bytes long (a
 * developer disc; retail's is another 16-byte mark). Callers: main 80040e4c (at 80041230: 1 = boot into
 * the developers' map select 800487dc instead of the title), the error path 80048bf8 (1 = no reboot), the
 * event-script opcode in 8004db24 (scripts may branch on it) and 80071778 (also needs 0x80010004, 0 on retail).
 * The hook runs the original, so every memory and stack effect stays the same, then sets v0 = 1. */
void assist_devmode(Cpu *c, AssistOrig orig);
/* Larger guest RAM (plan 009 D2; assist.csv gate "ram8", wrapped only in the ram8 tree that
 * `tools.recomp --ram-edge native/ram_edge.csv` writes to out/recomp-ram8). The gate is this compile-time constant:
 * on in every build whose RT_RAM_SIZE is not the retail 2 MB, and never on in a 2 MB build, where the range
 * 0x80200100-0x807ffffc mirrors low RAM (kernel, code, stack). Nothing at run time can switch it.
 * assist_ram8heap hooks the heap init 80045eac(a0 = start, a1 = end, a2 = which heap). Only boot's call
 * (80040ff4: a2 = 0, a1 = 0x801ffffc) is moved, to ASSIST_RAM8_HEAP .. end of RAM - 4: above the dev-kit probe word
 * at 0x80200000 (80041098 compares it with "DEBUG00"; the 256-byte pad keeps it zero). Every other call, including
 * the System Error re-init at 80048cc4, runs orig unchanged. Logs "r3: ram8 heap 0x80200100-0x%08x" once. */
#define ASSIST_RAM8 (RT_RAM_SIZE != 0x200000u)
#define ASSIST_RAM8_HEAP 0x80200100u
#define ASSIST_RAM8_BOOT_END 0x801FFFFCu
void assist_ram8heap(Cpu *c, AssistOrig orig);
/* Mid-air form change (assist.csv gate "air_form"). The game changes form only in action state 0 (standing); a jump or
 * a fall is state 1. The change itself (state 6) never stops gravity, so only its two ends need help. No host state:
 * each hook decides from guest memory, so save states and replays need nothing extra.
 *   assist_formmenu (8001e4d8, "may the form menu open": state == 0; its one caller is the form button (Square) check at 80042180)
 *     also answers yes in state 1, for Rue only: Mint's magic menu passes the same check.
 *   assist_formpick (80022268(player, form), queues action 4 = change form). For the menu's own call (ra 80042240) made
 *     in state 1 it sets state 0, so the dispatcher starts the change on this tick instead of after the landing. Event
 *     scripts call the same function and keep the game's timing.
 *   assist_formstep (80022190, state 6 per tick). Off the ground, on the tick that loads the new model, it keeps the
 *     fall speed (8001e70c clears it) and plays the form's fall animation, as 8001e508 does for a fall. The game ends the
 *     change in state 0; off the ground the hook makes that state 1, so landing works as after any fall. Every actor's
 *     change runs through this function, so the hook acts only on Rue as the player and not under script control
 *     (+0x84 bit 0x40).
 * The game stops sideways motion when a change starts, so Rue drops straight down from there. */
void assist_formmenu(Cpu *c, AssistOrig orig);
void assist_formpick(Cpu *c, AssistOrig orig);
void assist_formstep(Cpu *c, AssistOrig orig);
/* The gate of the model-swap hooks (assist.csv gate "models"; models.c): Maya mode or Rue's costume B is on, or a
 * swap was made earlier in the run (its actors keep the model until they are acquired again). */
int models_on(void);
/* The gate of the Christmas costumes' hooks (assist.csv gate "dress"; dress.c): one is on, or is being loaded. */
int dress_on(void);
/* Forgets the hooks' per-player state (buffer, ticks since ground). TEST ONLY. */
void assist_reset(void);

/* Called once per video frame (libetc.c hle_VSync, next to pad_vsync): records the frame count for
 * assist_dispatch's gap check. No guest reads or writes. (Until plan 010 D12 it also wrote the Atelier skip
 * state; the row "Skip Atelier games" now serves mod M-001 instead, r3.c on_disc.) */
void assist_vsync(u32 frame);

/* Guest addresses the hooks read. */
#define ASSIST_PLAYER_PTR 0x800A76B8u
#define ASSIST_JUMP_BIT 0x40u
#define ASSIST_FORM_PLAYER_PTR 0x800A77C0u /* the player, as 8001e4d8 and the form menu read it */
#define ASSIST_HERO 0x8009B2E0u /* u32, the route's hero: 0 Rue, 1 Mint (the game's own test, 800487b4) */
#define ASSIST_FORM_MENU_RA 0x80042240u    /* the form menu's call of 80022268 returns here */
#define ASSIST_TICKS_MAX 15
#define ASSIST_AUTO_DELAY_MAX 600
#define ASSIST_AUTO_DELAY_DEFAULT 90

/* ---- options ---- */
typedef struct AssistCli {
    int have_on, on;
    int have_atelier, atelier;
    int have_maya, maya;
    int have_costume, costume; /* --rue-costume a|b|ask|christmas: 0 a, 1 b, 2 ask, 3 christmas */
    int have_mint, mint;       /* --mint-costume a|christmas */
    int have_dev, dev; /* --dev-mode on|off */
    int have_speed, speed;   /* --text-speed normal|fast|instant */
    int have_auto, autom;    /* --dialog-auto off|seen|full */
    int have_delay, delay;   /* --auto-delay N (0..600 video frames) */
    int have_cskip, cskip;   /* --cutscene-skip on|off */
    int have_air, air;       /* --air-form on|off */
    const char *profile; /* --assist-profile */
    const char *save;    /* --assist-save (needs --launcher; r3 checks) */
} AssistCli;

void assist_defaults(AssistOpts *o);
/* Tries argv[*i] as an assist flag (and its value, advancing *i). 1 consumed, 0 not an assist flag, -1 refused
 * (err holds the "r3: ..." message; exit 2). */
int assist_cli_arg(AssistCli *c, int argc, char **argv, int *i, char *err, size_t errn);
/* defaults <- profile <- CLI. 0 ok, -1 with the message in err. */
int assist_resolve(const AssistCli *c, AssistOpts *out, char *err, size_t errn);
/* The ini text the launcher saves (the format --assist-profile reads; every key, so a later profile read gives the
 * same options). 0 ok, -1 file error. */
int assist_save(const char *path, const AssistOpts *o);
/* assist.json text ({"assist": "on", "coyote_ticks": 4, "buffer_ticks": 5, "atelier_skip": "off", "maya": "off",
 * "rue_costume": "a", then "mint_costume": "christmas" when it is worn, then "text_speed": "normal", "dialog_auto": "off", "auto_delay": 90, "cutscene_skip": "off" when any
 * dialogue option differs from its default}). Length, or -1 if buf is too small. */
int assist_json(char *buf, size_t n, const AssistOpts *o);

#endif
