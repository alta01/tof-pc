/* SDL3 gamepad + keyboard input (R4 Track A, r3.exe only).
 *
 * input_sdl_event (fed every SDL event by present.c) keeps the state of the held keys, the
 * buttons and axes of the first connected gamepad (hotplug: ADDED opens one when none is open,
 * REMOVED closes ours and takes another if there is one), and focus loss releases every key. The
 * provider turns that state into a PadInput once per video frame for port 0; port 1 stays
 * disconnected. The keyboard alone is enough: the pad is "connected" whenever input_sdl_open
 * succeeded.
 *
 * Bindings: compiled-in defaults (DEF below) that tof-input.ini restates; an ini file passed to
 * input_sdl_open overrides entries and the table is printed by input_sdl_print_bindings in the
 * same ini syntax. Escape is the presenter's quit key and cannot be bound.
 *
 *   [keyboard]   <PADBUTTON> = Key[, Key ...] | none     (SDL key names, SDL_GetKeyName spelling)
 *   [gamepad]    <PADBUTTON> = south|east|west|north|back|guide|start|leftstick|rightstick|
 *                              leftshoulder|rightshoulder|dpup|dpdown|dpleft|dpright|
 *                              lefttrigger|righttrigger | none
 *                analog = 0|1       1 reports the analog pad (0x73) with the SDL sticks
 *                deadzone = 0..99   percent of full deflection; |axis| must exceed it
 *                trigger = 0..99    percent; L2/R2 press when the trigger value exceeds it
 *
 * Stick rules (T = deadzone * 32767 / 100, SDL axis -32768..32767, up and left negative):
 *   digital pad: left stick x > T presses RIGHT, x < -T presses LEFT, y > T DOWN, y < -T UP (in
 *     addition to the d-pad buttons); the right stick does nothing.
 *   analog pad: byte = (axis + 32768) >> 8, forced to 0x80 while |axis| <= T; the left stick is
 *     lx ly (bytes 6, 7), the right stick rx ry (bytes 4, 5); no d-pad from the stick. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"

#define NB 16
#define MAXKEYS 4
#define MAXHELD 32

static const char *const pad_names[NB] = {"SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT",
                                          "L2", "R2", "L1", "R1", "TRIANGLE", "CIRCLE", "CROSS", "SQUARE"};

enum { GP_NONE = 0, GP_BUTTON = 1, GP_AXIS = 2 };

typedef struct GpName {
    const char *name;
    int kind;
    int id; /* SDL_GamepadButton or SDL_GamepadAxis */
} GpName;

static const GpName gp_names[] = {
    {"south", GP_BUTTON, SDL_GAMEPAD_BUTTON_SOUTH},
    {"east", GP_BUTTON, SDL_GAMEPAD_BUTTON_EAST},
    {"west", GP_BUTTON, SDL_GAMEPAD_BUTTON_WEST},
    {"north", GP_BUTTON, SDL_GAMEPAD_BUTTON_NORTH},
    {"back", GP_BUTTON, SDL_GAMEPAD_BUTTON_BACK},
    {"guide", GP_BUTTON, SDL_GAMEPAD_BUTTON_GUIDE},
    {"start", GP_BUTTON, SDL_GAMEPAD_BUTTON_START},
    {"leftstick", GP_BUTTON, SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"rightstick", GP_BUTTON, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"leftshoulder", GP_BUTTON, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"rightshoulder", GP_BUTTON, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"dpup", GP_BUTTON, SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"dpdown", GP_BUTTON, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"dpleft", GP_BUTTON, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"dpright", GP_BUTTON, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"lefttrigger", GP_AXIS, SDL_GAMEPAD_AXIS_LEFT_TRIGGER},
    {"righttrigger", GP_AXIS, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER},
};
#define N_GPNAMES ((int)(sizeof gp_names / sizeof gp_names[0]))

/* ---- compiled-in defaults (must equal native/tof-input.ini; tests/test_pad.py compares) ---- */
static const struct {
    const char *keys;
    const char *gp;
} DEF[NB] = {
    /* SELECT   */ {"Backspace", "back"},
    /* L3       */ {"F", "leftstick"},
    /* R3       */ {"G", "rightstick"},
    /* START    */ {"Return, Space", "start"},
    /* UP       */ {"Up", "dpup"},
    /* RIGHT    */ {"Right", "dpright"},
    /* DOWN     */ {"Down", "dpdown"},
    /* LEFT     */ {"Left", "dpleft"},
    /* L2       */ {"A", "lefttrigger"},
    /* R2       */ {"D", "righttrigger"},
    /* L1       */ {"Q", "leftshoulder"},
    /* R1       */ {"W", "rightshoulder"},
    /* TRIANGLE */ {"S", "north"},
    /* CIRCLE   */ {"C", "east"},
    /* CROSS    */ {"X", "south"},
    /* SQUARE   */ {"Z", "west"},
};
#define DEF_ANALOG 0
#define DEF_DEADZONE 25
#define DEF_TRIGGER 50

typedef struct Cfg {
    SDL_Keycode key[NB][MAXKEYS];
    int nkeys[NB];
    int gp_kind[NB], gp_id[NB];
    int analog, deadzone, trigger;
} Cfg;
static Cfg cfg;

/* ---- runtime state ---- */
static SDL_Keycode held[MAXHELD];
static int nheld;
static SDL_Gamepad *gpad;
static SDL_JoystickID gid;
static int have_pad;          /* a gamepad (or a test attach) is the active one */
static Uint32 gbtn;           /* bit per SDL_GamepadButton */
static Sint16 gaxis[SDL_GAMEPAD_AXIS_COUNT];
static int opened, sdl_gamepad_init;

/* ---- ini parsing ---- */
static int cfg_err(const char *path, int ln, const char *fmt, const char *arg) {
    fprintf(stderr, "input: %s:%d: ", path, ln);
    fprintf(stderr, fmt, arg);
    fputc('\n', stderr);
    return -1;
}

static char *trim(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static int find_pad(const char *name) {
    for (int i = 0; i < NB; i++)
        if (!_stricmp(name, pad_names[i])) return i;
    return -1;
}

static int set_keys(Cfg *c, int pad, char *val, const char *path, int ln) {
    char *tok = val, *comma;
    int n = 0, last = 0;
    SDL_Keycode keys[MAXKEYS];
    if (!_stricmp(val, "none")) {
        c->nkeys[pad] = 0;
        return 0;
    }
    while (!last) {
        SDL_Keycode k;
        comma = strchr(tok, ',');
        if (comma) *comma = 0;
        else last = 1;
        tok = trim(tok);
        if (!*tok) return cfg_err(path, ln, "empty key name in list%s", "");
        k = SDL_GetKeyFromName(tok);
        if (k == SDLK_UNKNOWN) return cfg_err(path, ln, "unknown key name '%s'", tok);
        if (k == SDLK_ESCAPE) return cfg_err(path, ln, "Escape is the quit key and cannot be bound ('%s')", tok);
        if (k == SDLK_F12) return cfg_err(path, ln, "F12 is the live-play mark key and cannot be bound ('%s')", tok);
        if (n == MAXKEYS) return cfg_err(path, ln, "more than 4 keys for one button%s", "");
        for (int i = 0; i < n; i++)
            if (keys[i] == k) return cfg_err(path, ln, "key '%s' listed twice", tok);
        keys[n++] = k;
        if (comma) tok = comma + 1;
    }
    /* a key may drive only one pad button */
    for (int p = 0; p < NB; p++) {
        if (p == pad) continue;
        for (int i = 0; i < c->nkeys[p]; i++)
            for (int j = 0; j < n; j++)
                if (c->key[p][i] == keys[j]) return cfg_err(path, ln, "key '%s' is already bound to another button", SDL_GetKeyName(keys[j]));
    }
    memcpy(c->key[pad], keys, sizeof keys[0] * (size_t)n);
    c->nkeys[pad] = n;
    return 0;
}

static int set_gp(Cfg *c, int pad, const char *val, const char *path, int ln) {
    if (!_stricmp(val, "none")) {
        c->gp_kind[pad] = GP_NONE;
        return 0;
    }
    for (int i = 0; i < N_GPNAMES; i++)
        if (!_stricmp(val, gp_names[i].name)) {
            for (int p = 0; p < NB; p++)
                if (p != pad && c->gp_kind[p] == gp_names[i].kind && c->gp_id[p] == gp_names[i].id)
                    return cfg_err(path, ln, "gamepad control '%s' is already bound to another button", val);
            c->gp_kind[pad] = gp_names[i].kind;
            c->gp_id[pad] = gp_names[i].id;
            return 0;
        }
    return cfg_err(path, ln, "unknown gamepad control '%s'", val);
}

static int parse_pct(const char *val, const char *what, int *out, const char *path, int ln) {
    char *end;
    long v = strtol(val, &end, 10);
    if (!*val || *end || v < 0 || v > 99) return cfg_err(path, ln, "bad value for %s (want 0..99)", what);
    *out = (int)v;
    return 0;
}

/* Compiled-in defaults into *c. */
static int cfg_defaults(Cfg *c) {
    memset(c, 0, sizeof *c);
    c->analog = DEF_ANALOG;
    c->deadzone = DEF_DEADZONE;
    c->trigger = DEF_TRIGGER;
    for (int p = 0; p < NB; p++) {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "%s", DEF[p].keys);
        if (set_keys(c, p, tmp, "<defaults>", p + 1)) return -1;
        if (set_gp(c, p, DEF[p].gp, "<defaults>", p + 1)) return -1;
    }
    return 0;
}

static int cfg_load(Cfg *c, const char *path) {
    FILE *f = fopen(path, "rb");
    char line[512];
    int ln = 0, sect = 0; /* 0 none, 1 keyboard, 2 gamepad */
    if (!f) {
        fprintf(stderr, "input: cannot open bindings file %s\n", path);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        char *s, *eq, *key, *val;
        ln++;
        if (!strchr(line, '\n') && !feof(f)) {
            fclose(f);
            return cfg_err(path, ln, "line too long%s", "");
        }
        s = trim(line);
        if (!*s || *s == ';' || *s == '#') continue;
        if (*s == '[') {
            size_t n = strlen(s);
            if (s[n - 1] != ']') {
                fclose(f);
                return cfg_err(path, ln, "bad section header '%s'", s);
            }
            s[n - 1] = 0;
            s = trim(s + 1);
            if (!_stricmp(s, "keyboard")) sect = 1;
            else if (!_stricmp(s, "gamepad")) sect = 2;
            else {
                fclose(f);
                return cfg_err(path, ln, "unknown section '[%s]'", s);
            }
            continue;
        }
        eq = strchr(s, '=');
        if (!eq || !sect) {
            fclose(f);
            return cfg_err(path, ln, sect ? "expected 'name = value', got '%s'" : "setting '%s' before any [section]", s);
        }
        *eq = 0;
        key = trim(s);
        val = trim(eq + 1);
        if (sect == 2 && !_stricmp(key, "analog")) {
            if (strcmp(val, "0") && strcmp(val, "1")) {
                fclose(f);
                return cfg_err(path, ln, "analog must be 0 or 1, not '%s'", val);
            }
            c->analog = val[0] == '1';
        } else if (sect == 2 && !_stricmp(key, "deadzone")) {
            if (parse_pct(val, "deadzone", &c->deadzone, path, ln)) { fclose(f); return -1; }
        } else if (sect == 2 && !_stricmp(key, "trigger")) {
            if (parse_pct(val, "trigger", &c->trigger, path, ln)) { fclose(f); return -1; }
        } else {
            int pad = find_pad(key);
            if (pad < 0) {
                fclose(f);
                return cfg_err(path, ln, "unknown setting '%s'", key);
            }
            if ((sect == 1 ? set_keys(c, pad, val, path, ln) : set_gp(c, pad, val, path, ln)) != 0) {
                fclose(f);
                return -1;
            }
        }
    }
    fclose(f);
    return 0;
}

/* ---- gamepad attach/detach ---- */
static void pad_clear_state(void) {
    gbtn = 0;
    memset(gaxis, 0, sizeof gaxis);
}

static void pad_detach(void) {
    if (gpad) SDL_CloseGamepad(gpad);
    gpad = NULL;
    gid = 0;
    have_pad = 0;
    pad_clear_state();
}

static void pad_attach(SDL_JoystickID id) {
    SDL_Gamepad *g = SDL_OpenGamepad(id);
    if (!g) {
        fprintf(stderr, "input: cannot open gamepad %u: %s\n", (unsigned)id, SDL_GetError());
        return;
    }
    gpad = g;
    gid = id;
    have_pad = 1;
    pad_clear_state();
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && b < 32; b++)
        if (SDL_GetGamepadButton(g, (SDL_GamepadButton)b)) gbtn |= 1u << b;
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++) gaxis[a] = SDL_GetGamepadAxis(g, (SDL_GamepadAxis)a);
}

static void pad_attach_any(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    if (ids && n > 0) pad_attach(ids[0]);
    SDL_free(ids);
}

/* Test hook (tests/test_pad.py): act as if a gamepad with this id were the active one, without a
 * device. Events carrying that id then drive the state. */
void input_sdl_test_attach(SDL_JoystickID id) {
    pad_detach();
    gid = id;
    have_pad = 1;
}

/* ---- provider ---- */
static int key_held(SDL_Keycode k) {
    for (int i = 0; i < nheld; i++)
        if (held[i] == k) return 1;
    return 0;
}

static u8 axis_byte(Sint16 v, int dz) {
    int t = dz * 32767 / 100;
    if (v <= t && v >= -t) return 0x80;
    return (u8)(((int)v + 32768) >> 8);
}

static void sdl_provider(u32 frame, int port, PadInput *in) {
    int t_dz = cfg.deadzone * 32767 / 100, t_tr = cfg.trigger * 32767 / 100;
    u16 b = 0;
    (void)frame;
    memset(in, 0, sizeof *in);
    if (port != 0) return;
    in->connected = 1;
    in->analog = (u8)cfg.analog;
    in->rx = in->ry = in->lx = in->ly = 0x80;
    for (int p = 0; p < NB; p++) {
        int down = 0;
        for (int i = 0; i < cfg.nkeys[p] && !down; i++) down = key_held(cfg.key[p][i]);
        if (!down && have_pad) {
            if (cfg.gp_kind[p] == GP_BUTTON) down = (gbtn >> cfg.gp_id[p]) & 1;
            else if (cfg.gp_kind[p] == GP_AXIS) down = gaxis[cfg.gp_id[p]] > t_tr;
        }
        if (down) b |= (u16)(1u << p);
    }
    if (have_pad) {
        if (cfg.analog) {
            in->lx = axis_byte(gaxis[SDL_GAMEPAD_AXIS_LEFTX], cfg.deadzone);
            in->ly = axis_byte(gaxis[SDL_GAMEPAD_AXIS_LEFTY], cfg.deadzone);
            in->rx = axis_byte(gaxis[SDL_GAMEPAD_AXIS_RIGHTX], cfg.deadzone);
            in->ry = axis_byte(gaxis[SDL_GAMEPAD_AXIS_RIGHTY], cfg.deadzone);
        } else {
            if (gaxis[SDL_GAMEPAD_AXIS_LEFTX] > t_dz) b |= PAD_RIGHT;
            if (gaxis[SDL_GAMEPAD_AXIS_LEFTX] < -t_dz) b |= PAD_LEFT;
            if (gaxis[SDL_GAMEPAD_AXIS_LEFTY] > t_dz) b |= PAD_DOWN;
            if (gaxis[SDL_GAMEPAD_AXIS_LEFTY] < -t_dz) b |= PAD_UP;
        }
    }
    in->buttons = b;
}

/* The pad state as the game would be given it right now (same bindings, same stick rules), for the launcher
 * (native/launcher.c). It reads the state input_sdl_event keeps; it does not call input_provider, so nothing it
 * reports is recorded. Declared in launcher.c, not input.h. 0 ok, -1 when input_sdl_open has not succeeded. */
int input_sdl_state(PadInput *in) {
    if (!opened) return -1;
    sdl_provider(0, 0, in);
    return 0;
}

/* ---- public ---- */
int input_sdl_open(const char *bindings_path) {
    Cfg c;
    if (cfg_defaults(&c)) return -1;
    if (bindings_path && cfg_load(&c, bindings_path)) return -1;
    cfg = c;
    nheld = 0;
    pad_clear_state();
    have_pad = 0;
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "input: gamepad subsystem unavailable (%s); keyboard only\n", SDL_GetError());
    } else {
        sdl_gamepad_init = 1;
        pad_attach_any();
    }
    input_provider = sdl_provider;
    opened = 1;
    return 0;
}

void input_sdl_event(const void *sdl_event) {
    const SDL_Event *e = (const SDL_Event *)sdl_event;
    if (!opened) return;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        if (!key_held(e->key.key) && nheld < MAXHELD) held[nheld++] = e->key.key;
        break;
    case SDL_EVENT_KEY_UP:
        for (int i = 0; i < nheld; i++)
            if (held[i] == e->key.key) {
                held[i] = held[--nheld];
                break;
            }
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        nheld = 0;
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        if (!have_pad) pad_attach(e->gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (have_pad && e->gdevice.which == gid) {
            pad_detach();
            pad_attach_any();
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (have_pad && e->gbutton.which == gid && e->gbutton.button < 32) {
            if (e->gbutton.down) gbtn |= 1u << e->gbutton.button;
            else gbtn &= ~(1u << e->gbutton.button);
        }
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (have_pad && e->gaxis.which == gid && e->gaxis.axis < SDL_GAMEPAD_AXIS_COUNT) gaxis[e->gaxis.axis] = e->gaxis.value;
        break;
    default:
        break;
    }
}

void input_sdl_print_bindings(void) {
    const Cfg *c = opened ? &cfg : NULL;
    Cfg d;
    if (!c) {
        if (cfg_defaults(&d)) return;
        c = &d;
    }
    printf("[keyboard]\n");
    for (int p = 0; p < NB; p++) {
        printf("%s = ", pad_names[p]);
        if (!c->nkeys[p]) printf("none");
        for (int i = 0; i < c->nkeys[p]; i++) printf("%s%s", i ? ", " : "", SDL_GetKeyName(c->key[p][i]));
        printf("\n");
    }
    printf("[gamepad]\n");
    printf("analog = %d\ndeadzone = %d\ntrigger = %d\n", c->analog, c->deadzone, c->trigger);
    for (int p = 0; p < NB; p++) {
        const char *name = "none";
        for (int i = 0; i < N_GPNAMES; i++)
            if (gp_names[i].kind == c->gp_kind[p] && gp_names[i].id == c->gp_id[p]) name = gp_names[i].name;
        printf("%s = %s\n", pad_names[p], c->gp_kind[p] == GP_NONE ? "none" : name);
    }
    fflush(stdout);
}

void input_sdl_close(void) {
    if (!opened) return;
    pad_detach();
    if (input_provider == sdl_provider) input_provider = NULL;
    if (sdl_gamepad_init) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    sdl_gamepad_init = 0;
    opened = 0;
}
