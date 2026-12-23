/* Platforming assist (E6): the two hooks and the option parser. Contract and behaviour: assist.h.
 * Needs only rt.h's memory access (no SDL, no other runtime file), so tests/test_assist.py builds it alone with
 * native/assisttest.c. */
#include "assist.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#define STRICMP _stricmp
#else
#define STRICMP strcasecmp
#endif

AssistOpts g_assist = {0, 4, 5, 0, 0, 0, 0, 0, ASSIST_AUTO_DELAY_DEFAULT, 0, 0};

/* Player actor fields (offsets from the actor base). */
#define A_VY 0x4Eu       /* s16 vertical speed, down positive */
#define A_FLAGS 0x84u    /* u32, bit 0x200 = on the ground */
#define A_HEIGHT 0xA8u   /* s32 height above the floor */
#define A_QUEUE 0x2F8u   /* u8[16] action ring */
#define A_QREAD 0x309u   /* u8 read index */
#define A_QCOUNT 0x30Au  /* u8 queued count */
#define A_STATE 0x330u   /* u32 action state, 1 = jumping */
#define A_MAYJUMP 0x446u /* u16, bit 1 = may jump while jumping */
#define A_FALL_ANIM 0x252u /* s16 fall animation id */
#define A_FORM_STAGE 0x324u /* u8, 1 once the new form's model is loaded */
#define FLAG_GROUND 0x200u
#define FLAG_SCRIPTED 0x40u /* 8001e508 leaves the action state of such an actor alone */
#define ACT_JUMP 1u
#define ST_IDLE 0u
#define ST_AIR 1u    /* jumping or falling */
#define LAND_HEIGHT 32 /* 80022a00: state 1 ends below this height */
#define JUMP_MAX_HEIGHT 33 /* the game's own limit at 8001ed0c: a jump needs height < 33 */
#define NEVER 1000         /* ticks since ground: no coyote window */
/* Measured 2026-11-19 (Atelier fixture, per-call trace): the game calls 8001ea34 twice per 30 Hz logic tick for
 * the player, the second time with a1 = 0; 8001ec60 once per tick per actor. buffer_ticks counts ticks, so the
 * buffer is armed with this many calls per tick. Were a context to call it once per tick, the buffer would last
 * at most twice as long (bounded, never stuck). */
#define JQ_CALLS_PER_TICK 2
/* 8001e508 skips the dispatcher while 8002291c returns nonzero (hit-stun), so a hit on the ground would freeze
 * ds_since at 0 and leave the window open when control returns mid-knockback (session 20261119-200732, frame
 * 79785: a jump at height 1100). A tick is 2 video frames; a longer gap than this voids the window. */
#define DS_MAX_GAP 4

static u32 jq_actor;   /* the player the buffer belongs to */
static int jq_pending; /* 8001ea34 calls left in which a dropped press may still be delivered; 0 = none */
static u32 ds_actor;
static int ds_since = NEVER; /* dispatcher calls since the player last stood on the ground (not jumping) */
static u32 ds_frame;         /* vs_frame at the last dispatcher call */
static u32 vs_frame;         /* video frame count, from assist_vsync */

void assist_reset(void) {
    jq_actor = 0;
    jq_pending = 0;
    ds_actor = 0;
    ds_since = NEVER;
    ds_frame = 0;
    vs_frame = 0;
}

/* The player is the actor 8001ea34 runs for (its one call site, 8001df00, passes the pad's newly-pressed word
 * 0x800a7ab4), or the gp+0xc0 pointer. The pointer alone is not enough: in Rue's Atelier minigames it reads 0
 * while both hooked functions run for the player at 0x800a8b38 (session 20261119-172921, 102 of 159 presses). */
static int is_player(u32 a) { return a != 0u && (a == jq_actor || a == mem_r32(ASSIST_PLAYER_PTR)); }

/* 8001ea34(actor, edges): jump buffer. Changes only a1, never guest memory. */
void assist_jumpqueue(Cpu *c, AssistOrig orig) {
    u32 a = c->r[4];
    if (g_assist.on && a != 0u) {
        u32 st = mem_r32(a + A_STATE);
        if (a != jq_actor) {
            jq_actor = a;
            jq_pending = 0;
        }
        if (c->r[5] & ASSIST_JUMP_BIT) {
            /* a real press: arm when the game is about to drop it, else let it through and forget any older one */
            jq_pending = (st == 1u && !(mem_r16(a + A_MAYJUMP) & 1u)) ? g_assist.buffer_ticks * JQ_CALLS_PER_TICK : 0;
        } else if (jq_pending > 0) {
            if (st == 0u) {
                c->r[5] |= ASSIST_JUMP_BIT; /* the game queues the jump through its own code */
                jq_pending = 0;
            } else jq_pending--;
        }
    }
    orig(c);
}

/* 8001ec60(actor): coyote time. Writes +0xa8 (restored after the call) and a falling vy, assist on only. */
void assist_dispatch(Cpu *c, AssistOrig orig) {
    u32 a = c->r[4];
    u32 st, saved;
    if (!g_assist.on || !is_player(a)) {
        orig(c);
        return;
    }
    if (a != ds_actor) {
        ds_actor = a;
        ds_since = NEVER;
    }
    if (vs_frame - ds_frame > DS_MAX_GAP) ds_since = NEVER;
    ds_frame = vs_frame;
    st = mem_r32(a + A_STATE);
    if (st != 0u) ds_since = NEVER; /* a jump takeoff voids the window until the player is grounded again */
    else if (mem_r32(a + A_FLAGS) & FLAG_GROUND) ds_since = 0;
    else if (ds_since < NEVER) ds_since++;
    if (st == 0u && ds_since <= g_assist.coyote_ticks && mem_r8(a + A_QCOUNT) > 0u &&
        mem_r8(a + A_QUEUE + (mem_r8(a + A_QREAD) & 15u)) == ACT_JUMP && (s32)mem_r32(a + A_HEIGHT) >= JUMP_MAX_HEIGHT) {
        saved = mem_r32(a + A_HEIGHT);
        mem_w32(a + A_HEIGHT, 0u);
        if ((s16)mem_r16(a + A_VY) > 0) mem_w16(a + A_VY, 0u); /* full jump height, not jump minus the fall */
        orig(c);
        mem_w32(a + A_HEIGHT, saved);
        return;
    }
    orig(c);
}

#define PLAY_ANIM 0x8002D5D4u /* play animation a1 on actor a0 */

static int is_rue_player(u32 a) {
    return a != 0u && a == mem_r32(ASSIST_FORM_PLAYER_PTR) && mem_r32(ASSIST_HERO) == 0u;
}

void assist_formmenu(Cpu *c, AssistOrig orig) {
    u32 p;
    orig(c);
    p = mem_r32(ASSIST_FORM_PLAYER_PTR);
    if (is_rue_player(p) && mem_r32(p + A_STATE) == ST_AIR) c->r[2] = 1u;
}

void assist_formpick(Cpu *c, AssistOrig orig) {
    u32 a = c->r[4], from_menu = c->r[31] == ASSIST_FORM_MENU_RA;
    orig(c); /* v0 = 1: a different form was picked */
    if (from_menu && c->r[2] == 1u && mem_r32(a + A_STATE) == ST_AIR) mem_w32(a + A_STATE, ST_IDLE);
}

void assist_formstep(Cpu *c, AssistOrig orig) {
    u32 a = c->r[4], v0;
    u16 vy = mem_r16(a + A_VY);
    u8 stage = mem_r8(a + A_FORM_STAGE);
    orig(c);
    if (!is_rue_player(a) || (mem_r32(a + A_FLAGS) & FLAG_SCRIPTED) || (s32)mem_r32(a + A_HEIGHT) < LAND_HEIGHT) return;
    if (mem_r8(a + A_FORM_STAGE) != stage) { /* this tick loaded the new model, which stops the actor and resets its pose */
        mem_w16(a + A_VY, vy);
        v0 = c->r[2];
        c->r[4] = a;
        c->r[5] = (u32)(s32)(s16)mem_r16(a + A_FALL_ANIM);
        c->r[6] = 0x10u;
        c->r[7] = 2u;
        rt_dispatch(c, PLAY_ANIM); /* not f_8002d5d4: test drivers link this file without generated code */
        c->r[2] = v0;
    }
    if (mem_r32(a + A_STATE) == ST_IDLE) mem_w32(a + A_STATE, ST_AIR);
}

/* 800572f8: "is this a developer disc". Only the return value changes (assist.h). */
void assist_devmode(Cpu *c, AssistOrig orig) {
    orig(c);
    if (g_assist.dev_mode) c->r[2] = 1u;
}

/* assist.h. The wrapper calls this only when ASSIST_RAM8 holds; the check below refuses a 2 MB build that reaches
 * it anyway (a hand-written call), because there the new range would overwrite low RAM through the mirror. */
void assist_ram8heap(Cpu *c, AssistOrig orig) {
    static int logged;
    if (!ASSIST_RAM8) {
        fprintf(stderr, "r3: ram8 heap refused: this build has 2 MB of guest RAM\n");
        exit(3);
    }
    if (c->r[6] == 0u && c->r[5] == ASSIST_RAM8_BOOT_END) {
        c->r[4] = ASSIST_RAM8_HEAP;
        c->r[5] = 0x80000000u + RT_RAM_SIZE - 4u;
        if (!logged++) fprintf(stderr, "r3: ram8 heap 0x%08x-0x%08x\n", ASSIST_RAM8_HEAP, c->r[5]);
    }
    orig(c);
}

/* Every video frame: records the frame count for assist_dispatch's gap check (assist.h). */
void assist_vsync(u32 frame) {
    vs_frame = frame;
}

/* ---- options ---- */
static void ferr(char *err, size_t n, const char *fmt, ...) {
    va_list ap;
    if (!err || !n) return;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

void assist_defaults(AssistOpts *o) {
    o->on = 0;
    o->coyote_ticks = 4;
    o->buffer_ticks = 5;
    o->atelier_skip = 0;
    o->maya = 0;
    o->rue_costume = 0;
    o->mint_costume = 0;
    o->dev_mode = 0;
    o->text_speed = 0;
    o->dialog_auto = 0;
    o->auto_delay = ASSIST_AUTO_DELAY_DEFAULT;
    o->cutscene_skip = 0;
    o->air_form = 0;
}

/* Value names of the dialogue options; the index is the DLG_SPEED_* / DLG_AUTO_* value (dialog.h). */
static const char *const speed_names[] = {"normal", "fast", "instant"};
static const char *const auto_names[] = {"off", "seen", "full"};

static int val_name(const char *s, const char *const *names, int *out) {
    for (int k = 0; k < 3; k++)
        if (!strcmp(s, names[k])) {
            *out = k;
            return 0;
        }
    return -1;
}

static const char *name_of(const char *const *names, int v) { return v >= 0 && v < 3 ? names[v] : "?"; }

/* 0 ok; -1 not an integer; -2 outside 0..ASSIST_AUTO_DELAY_MAX */
static int val_delay(const char *s, int *out) {
    char *end;
    long v;
    if (!*s) return -1;
    v = strtol(s, &end, 10);
    if (*end) return -1;
    if (v < 0 || v > ASSIST_AUTO_DELAY_MAX) return -2;
    *out = (int)v;
    return 0;
}

static int val_costume(const char *s, int *out) {
    if (!strcmp(s, "a")) *out = 0;
    else if (!strcmp(s, "b")) *out = 1;
    else if (!strcmp(s, "ask")) *out = RUE_ASK;
    else if (!strcmp(s, "christmas")) *out = RUE_CHRISTMAS;
    else return -1;
    return 0;
}

static int val_mint(const char *s, int *out) {
    if (!strcmp(s, "a")) *out = 0;
    else if (!strcmp(s, "christmas")) *out = 1;
    else return -1;
    return 0;
}

static const char *costume_name(int v) { return v == RUE_CHRISTMAS ? "christmas" : v == RUE_ASK ? "ask" : v ? "b" : "a"; }

static int val_onoff(const char *s, int *out) {
    if (!strcmp(s, "on")) *out = 1;
    else if (!strcmp(s, "off")) *out = 0;
    else return -1;
    return 0;
}

/* 0 ok; -1 not an integer; -2 outside 0..ASSIST_TICKS_MAX */
static int val_ticks(const char *s, int *out) {
    char *end;
    long v;
    if (!*s) return -1;
    v = strtol(s, &end, 10);
    if (*end) return -1;
    if (v < 0 || v > ASSIST_TICKS_MAX) return -2;
    *out = (int)v;
    return 0;
}

int assist_cli_arg(AssistCli *c, int argc, char **argv, int *i, char *err, size_t errn) {
    const char *a = argv[*i];
    const char *v;
    int x;
    if (strcmp(a, "--assist") && strcmp(a, "--assist-profile") && strcmp(a, "--atelier-skip") && strcmp(a, "--assist-save") &&
        strcmp(a, "--maya") && strcmp(a, "--rue-costume") && strcmp(a, "--mint-costume") &&
        strcmp(a, "--dev-mode") && strcmp(a, "--text-speed") &&
        strcmp(a, "--dialog-auto") && strcmp(a, "--auto-delay") && strcmp(a, "--cutscene-skip") &&
        strcmp(a, "--air-form"))
        return 0;
    if (*i + 1 >= argc) {
        ferr(err, errn, "r3: %s needs a value", a);
        return -1;
    }
    v = argv[++*i];
    if (!strcmp(a, "--assist")) {
        if (val_onoff(v, &x)) {
            ferr(err, errn, "r3: --assist: bad value '%s' (want on or off)", v);
            return -1;
        }
        c->have_on = 1;
        c->on = x;
    } else if (!strcmp(a, "--atelier-skip")) {
        if (val_onoff(v, &x)) {
            ferr(err, errn, "r3: --atelier-skip: bad value '%s' (want on or off)", v);
            return -1;
        }
        c->have_atelier = 1;
        c->atelier = x;
    } else if (!strcmp(a, "--maya")) {
        if (val_onoff(v, &x)) {
            ferr(err, errn, "r3: --maya: bad value '%s' (want on or off)", v);
            return -1;
        }
        c->have_maya = 1;
        c->maya = x;
    } else if (!strcmp(a, "--rue-costume")) {
        if (val_costume(v, &x)) {
            ferr(err, errn, "r3: --rue-costume: bad value '%s' (want a, b, ask or christmas)", v);
            return -1;
        }
        c->have_costume = 1;
        c->costume = x;
    } else if (!strcmp(a, "--mint-costume")) {
        if (val_mint(v, &x)) {
            ferr(err, errn, "r3: --mint-costume: bad value '%s' (want a or christmas)", v);
            return -1;
        }
        c->have_mint = 1;
        c->mint = x;
    } else if (!strcmp(a, "--dev-mode")) {
        if (val_onoff(v, &x)) {
            ferr(err, errn, "r3: --dev-mode: bad value '%s' (want on or off)", v);
            return -1;
        }
        c->have_dev = 1;
        c->dev = x;
    } else if (!strcmp(a, "--text-speed")) {
        if (val_name(v, speed_names, &x)) {
            ferr(err, errn, "r3: --text-speed: bad value '%s' (want normal, fast or instant)", v);
            return -1;
        }
        c->have_speed = 1;
        c->speed = x;
    } else if (!strcmp(a, "--dialog-auto")) {
        if (val_name(v, auto_names, &x)) {
            ferr(err, errn, "r3: --dialog-auto: bad value '%s' (want off, seen or full)", v);
            return -1;
        }
        c->have_auto = 1;
        c->autom = x;
    } else if (!strcmp(a, "--auto-delay")) {
        int rc = val_delay(v, &x);
        if (rc == -2) {
            ferr(err, errn, "r3: --auto-delay %s out of range (want 0..%d)", v, ASSIST_AUTO_DELAY_MAX);
            return -1;
        }
        if (rc) {
            ferr(err, errn, "r3: --auto-delay: bad value '%s' (want an integer 0..%d)", v, ASSIST_AUTO_DELAY_MAX);
            return -1;
        }
        c->have_delay = 1;
        c->delay = x;
    } else if (!strcmp(a, "--cutscene-skip")) {
        if (val_onoff(v, &x)) {
            ferr(err, errn, "r3: --cutscene-skip: bad value '%s' (want on or off)", v);
            return -1;
        }
        c->have_cskip = 1;
        c->cskip = x;
    } else if (!strcmp(a, "--air-form")) {
        if (val_onoff(v, &x)) {
            ferr(err, errn, "r3: --air-form: bad value '%s' (want on or off)", v);
            return -1;
        }
        c->have_air = 1;
        c->air = x;
    } else if (!strcmp(a, "--assist-save")) c->save = v;
    else c->profile = v;
    return 1;
}

static char *trim(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static int prof_load(const char *path, AssistOpts *o, char *err, size_t errn) {
    FILE *f = fopen(path, "rb");
    char line[512];
    int ln = 0;
    if (!f) {
        ferr(err, errn, "r3: cannot open assist profile %s", path);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        char *s, *eq, *key, *val;
        int rc, *dst = 0;
        ln++;
        if (!strchr(line, '\n') && !feof(f)) {
            ferr(err, errn, "r3: %s:%d: line too long", path, ln);
            goto fail;
        }
        s = trim(line);
        if (!*s || *s == '#') continue;
        eq = strchr(s, '=');
        if (!eq) {
            ferr(err, errn, "r3: %s:%d: expected 'key = value', got '%.60s'", path, ln, s);
            goto fail;
        }
        *eq = 0;
        key = trim(s);
        val = trim(eq + 1);
        if (!STRICMP(key, "assist")) {
            if (val_onoff(val, &o->on)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for assist (want on or off)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "atelier_skip")) {
            if (val_onoff(val, &o->atelier_skip)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for atelier_skip (want on or off)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "maya")) {
            if (val_onoff(val, &o->maya)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for maya (want on or off)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "rue_costume")) {
            if (val_costume(val, &o->rue_costume)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for rue_costume (want a, b, ask or christmas)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "mint_costume")) {
            if (val_mint(val, &o->mint_costume)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for mint_costume (want a or christmas)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "cutscene_skip")) {
            if (val_onoff(val, &o->cutscene_skip)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for cutscene_skip (want on or off)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "air_form")) {
            if (val_onoff(val, &o->air_form)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for air_form (want on or off)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "text_speed")) {
            if (val_name(val, speed_names, &o->text_speed)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for text_speed (want normal, fast or instant)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "dialog_auto")) {
            if (val_name(val, auto_names, &o->dialog_auto)) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for dialog_auto (want off, seen or full)", path, ln, val);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "auto_delay")) {
            rc = val_delay(val, &o->auto_delay);
            if (rc == -2) {
                ferr(err, errn, "r3: %s:%d: auto_delay %.40s out of range (want 0..%d)", path, ln, val, ASSIST_AUTO_DELAY_MAX);
                goto fail;
            }
            if (rc) {
                ferr(err, errn, "r3: %s:%d: bad value '%.40s' for auto_delay (want an integer 0..%d)", path, ln, val,
                     ASSIST_AUTO_DELAY_MAX);
                goto fail;
            }
            continue;
        }
        if (!STRICMP(key, "coyote_ticks")) dst = &o->coyote_ticks;
        else if (!STRICMP(key, "buffer_ticks")) dst = &o->buffer_ticks;
        else {
            ferr(err, errn, "r3: %s:%d: unknown key '%.40s' (keys: assist, atelier_skip, maya, rue_costume, mint_costume, coyote_ticks, buffer_ticks, "
                 "text_speed, dialog_auto, auto_delay, cutscene_skip, air_form)", path, ln, key);
            goto fail;
        }
        rc = val_ticks(val, dst);
        if (rc == -2) {
            ferr(err, errn, "r3: %s:%d: %s %.40s out of range (want 0..%d)", path, ln, key, val, ASSIST_TICKS_MAX);
            goto fail;
        }
        if (rc) {
            ferr(err, errn, "r3: %s:%d: bad value '%.40s' for %s (want an integer 0..%d)", path, ln, val, key,
                 ASSIST_TICKS_MAX);
            goto fail;
        }
    }
    fclose(f);
    return 0;
fail:
    fclose(f);
    return -1;
}

int assist_resolve(const AssistCli *c, AssistOpts *o, char *err, size_t errn) {
    assist_defaults(o);
    if (c->profile && prof_load(c->profile, o, err, errn)) return -1;
    if (c->have_on) o->on = c->on;
    if (c->have_atelier) o->atelier_skip = c->atelier;
    if (c->have_maya) o->maya = c->maya;
    if (c->have_costume) o->rue_costume = c->costume;
    if (c->have_mint) o->mint_costume = c->mint;
    if (c->have_dev) o->dev_mode = c->dev;
    if (c->have_speed) o->text_speed = c->speed;
    if (c->have_auto) o->dialog_auto = c->autom;
    if (c->have_delay) o->auto_delay = c->delay;
    if (c->have_cskip) o->cutscene_skip = c->cskip;
    if (c->have_air) o->air_form = c->air;
    return 0;
}

/* 1 when a dialogue option differs from its default. assist_save and assist_json write the dialogue keys only then,
 * so a profile or assist.json with the dialogue options untouched stays byte-identical to the pre-F-DIALOG text. */
static int dialog_opts_set(const AssistOpts *o) {
    return o->text_speed != 0 || o->dialog_auto != 0 || o->auto_delay != ASSIST_AUTO_DELAY_DEFAULT || o->cutscene_skip != 0;
}

int assist_save(const char *path, const AssistOpts *o) {
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return -1;
    ok = fprintf(f, "# r3 platforming assist options (written by the launcher; read with --assist-profile)\n"
                    "assist = %s\natelier_skip = %s\nmaya = %s\nrue_costume = %s\ncoyote_ticks = %d\nbuffer_ticks = %d\n",
                 o->on ? "on" : "off", o->atelier_skip ? "on" : "off", o->maya ? "on" : "off",
                 costume_name(o->rue_costume), o->coyote_ticks, o->buffer_ticks) > 0;
    if (ok && o->mint_costume) ok = fprintf(f, "mint_costume = christmas\n") > 0; /* written only when worn, like the dialogue keys */
    if (ok && dialog_opts_set(o))
        ok = fprintf(f, "text_speed = %s\ndialog_auto = %s\nauto_delay = %d\ncutscene_skip = %s\n",
                     name_of(speed_names, o->text_speed), name_of(auto_names, o->dialog_auto), o->auto_delay,
                     o->cutscene_skip ? "on" : "off") > 0;
    if (ok && o->air_form) ok = fprintf(f, "air_form = on\n") > 0; /* only when on, as the dialogue keys */
    return fclose(f) || !ok ? -1 : 0;
}

int assist_json(char *buf, size_t n, const AssistOpts *o) {
    const char *mint = o->mint_costume ? ", \"mint_costume\": \"christmas\"" : "";
    const char *air = o->air_form ? ", \"air_form\": \"on\"" : "";
    int w;
    if (!dialog_opts_set(o))
        w = snprintf(buf, n, "{\"assist\": \"%s\", \"coyote_ticks\": %d, \"buffer_ticks\": %d, \"atelier_skip\": \"%s\", \"maya\": \"%s\", \"rue_costume\": \"%s\"%s%s}\n",
                     o->on ? "on" : "off", o->coyote_ticks, o->buffer_ticks, o->atelier_skip ? "on" : "off",
                     o->maya ? "on" : "off", costume_name(o->rue_costume), mint, air);
    else
        w = snprintf(buf, n, "{\"assist\": \"%s\", \"coyote_ticks\": %d, \"buffer_ticks\": %d, \"atelier_skip\": \"%s\", \"maya\": \"%s\", "
                     "\"rue_costume\": \"%s\"%s, \"text_speed\": \"%s\", \"dialog_auto\": \"%s\", \"auto_delay\": %d, \"cutscene_skip\": \"%s\"%s}\n",
                     o->on ? "on" : "off", o->coyote_ticks, o->buffer_ticks, o->atelier_skip ? "on" : "off",
                     o->maya ? "on" : "off", costume_name(o->rue_costume), mint, name_of(speed_names, o->text_speed),
                     name_of(auto_names, o->dialog_auto), o->auto_delay, o->cutscene_skip ? "on" : "off", air);
    return w < 0 || (size_t)w >= n ? -1 : w;
}

/* Save state (savestate.h). Saves the running state of the two hooks: jq_actor, jq_pending, ds_actor, ds_since,
 * ds_frame and vs_frame. Leaves out g_assist (the options): they are the player's settings from the command line
 * or the menu, not machine state, so a load keeps the current settings. */
#include "savestate.h"

void assist_ss(SsIo *io) {
    SS(io, jq_actor);
    SS(io, jq_pending);
    SS(io, ds_actor);
    SS(io, ds_since);
    SS(io, ds_frame);
    SS(io, vs_frame);
}
