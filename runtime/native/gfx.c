/* r3 graphics options: parsing, resolution, refusals, ini writer, gfx.json, launcher menu model (gfx.h).
 * Pure C: no SDL, no runtime, so tests/test_gfx.py can build it alone (native/gfxtest.c). */
#include "gfx.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#define STRICMP _stricmp
#else
#define STRICMP strcasecmp
#endif

static void ferr(char *err, size_t n, const char *fmt, ...) {
    va_list ap;
    if (!err || !n) return;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

/* ---- defaults / presets ---- */
void gfx_defaults(GfxOpts *o) {
    memset(o, 0, sizeof *o);
    o->post = GFX_POST_NONE;
    o->renderer = GFX_RENDERER_SOFTWARE;
    o->res_scale = 1;
    o->pgxp = 0;
    strcpy(o->hd, "off");
}

static void preset_values(int preset, GfxOpts *o) {
    gfx_defaults(o);
    o->base = preset;
    if (preset == GFX_PRESET_ENHANCED) o->post = GFX_POST_CRT_FLAT;
    if (preset == GFX_PRESET_ENHANCED) { /* 2026-12-06: enhanced draws on the hardware renderer with PGXP */
        o->renderer = GFX_RENDERER_HARDWARE;
        o->pgxp = 1;
    }
    /* GFX_PRESET_CUSTOM and VANILLA: start from vanilla */
}

int gfx_is_vanilla(const GfxOpts *o) {
    GfxOpts v;
    gfx_defaults(&v);
    return o->post == v.post && o->renderer == v.renderer && o->res_scale == v.res_scale && o->pgxp == v.pgxp &&
           !strcmp(o->hd, v.hd);
}

static int same(const GfxOpts *a, const GfxOpts *b) {
    return a->post == b->post && a->renderer == b->renderer && a->res_scale == b->res_scale && a->pgxp == b->pgxp &&
           a->wide == b->wide && !strcmp(a->hd, b->hd);
}

const char *gfx_preset_name(const GfxOpts *o) {
    GfxOpts p;
    preset_values(o->base, &p);
    if (o->base == GFX_PRESET_VANILLA && same(o, &p)) return "vanilla";
    if (o->base == GFX_PRESET_ENHANCED && same(o, &p)) return "enhanced";
    return "custom";
}

const char *gfx_post_name(int post) {
    return post == GFX_POST_CRT ? "crt" : post == GFX_POST_CRT_FLAT ? "crt-flat" : "none";
}

const char *gfx_renderer_name(int renderer) { return renderer == GFX_RENDERER_HARDWARE ? "hardware" : "software"; }

/* ---- value parsers shared by the CLI and the profile. 0 ok; otherwise the reason is a "bad value" text
 * (-1) or a "not built yet" text (-2), both written to why. ---- */
static int val_preset(const char *s, int *out) {
    if (!strcmp(s, "vanilla")) *out = GFX_PRESET_VANILLA;
    else if (!strcmp(s, "enhanced")) *out = GFX_PRESET_ENHANCED;
    else if (!strcmp(s, "custom")) *out = GFX_PRESET_CUSTOM;
    else return -1;
    return 0;
}

static int val_post(const char *s, int *out) {
    if (!strcmp(s, "none")) *out = GFX_POST_NONE;
    else if (!strcmp(s, "crt")) *out = GFX_POST_CRT;
    else if (!strcmp(s, "crt-flat")) *out = GFX_POST_CRT_FLAT;
    else return -1;
    return 0;
}

static int val_renderer(const char *s, int *out) {
    if (!strcmp(s, "software")) *out = GFX_RENDERER_SOFTWARE;
    else if (!strcmp(s, "hardware")) *out = GFX_RENDERER_HARDWARE;
    else return -1;
    return 0;
}

/* res_scale (plan 007 E3): 1..9, or auto (0: the output height / 240, worked out by present.c). -1 bad value, 0 ok.
 * Anything but 1 also needs renderer hardware: gfx_resolve checks that once the layers are merged. */
static int val_res(const char *s, int *out) {
    char *end;
    long v;
    if (!strcmp(s, "auto")) {
        *out = 0;
        return 0;
    }
    if (!*s) return -1;
    v = strtol(s, &end, 10);
    if (*end || v < 1 || v > 9) return -1;
    *out = (int)v;
    return 0;
}

/* "auto" or "N" */
static const char *res_name(int r, char *buf, size_t n) {
    if (!r) return "auto";
    snprintf(buf, n, "%d", r);
    return buf;
}

static int val_onoff(const char *s, int *out) {
    if (!strcmp(s, "off")) *out = 0;
    else if (!strcmp(s, "on")) *out = 1;
    else return -1;
    return 0;
}

/* hd_textures (E5): "off" or a model (gfx_resolve checks its keys.txt once the layers are merged). -1 bad value. */
static int val_hd(const char *s, char *out, size_t n) {
    if (!*s || strlen(s) >= n) return -1;
    strcpy(out, s);
    return 0;
}

int gfx_hd_dir(const char *root, const char *model, char *out, size_t n) {
    char kp[1200];
    FILE *f;
    if (strchr(model, '/') || strchr(model, '\\') || strchr(model, ':') || model[0] == '.') snprintf(out, n, "%s", model);
    else snprintf(out, n, "%s/%s", root ? root : "assets/textures/hd", model);
    snprintf(kp, sizeof kp, "%s/keys.txt", out);
    if (!(f = fopen(kp, "rb"))) return -1;
    fclose(f);
    return 0;
}

/* ---- command line ---- */
static int cli_fail(char *err, size_t n, const char *flag, const char *val, int rc, const char *want, const char *built) {
    if (rc == -2) ferr(err, n, "r3: %s%s", flag, built);
    else ferr(err, n, "r3: %s: bad value '%s' (want %s)", flag, val, want);
    return -1;
}

int gfx_cli_arg(GfxCli *c, int argc, char **argv, int *i, char *err, size_t errn) {
    const char *a = argv[*i];
    const char *v;
    int rc, x;
    static const char *const flags[] = {"--gfx-preset", "--post", "--renderer", "--res-scale", "--pgxp", "--widescreen", "--hd-textures",
                                        "--gfx-profile", "--gfx-save", "--gfx-fault", "--launch-options", "--launch-choice", NULL};
    int takes_value = 0;
    if (!strcmp(a, "--launcher")) {
        c->launcher = 1;
        return 1;
    }
    for (int k = 0; flags[k]; k++)
        if (!strcmp(a, flags[k])) takes_value = 1;
    if (!takes_value) return 0;
    if (*i + 1 >= argc) {
        ferr(err, errn, "r3: %s needs a value", a);
        return -1;
    }
    v = argv[++*i];
    if (!strcmp(a, "--gfx-preset")) {
        if (val_preset(v, &x)) return cli_fail(err, errn, a, v, -1, "vanilla, enhanced or custom", "");
        c->have_preset = 1;
        c->preset = x;
    } else if (!strcmp(a, "--post")) {
        if (val_post(v, &x)) return cli_fail(err, errn, a, v, -1, "none, crt or crt-flat", "");
        c->have_post = 1;
        c->post = x;
    } else if (!strcmp(a, "--renderer")) {
        if (val_renderer(v, &x)) return cli_fail(err, errn, a, v, -1, "software or hardware", "");
        c->have_renderer = 1;
        c->renderer = x;
    } else if (!strcmp(a, "--res-scale")) {
        rc = val_res(v, &x);
        if (rc) return cli_fail(err, errn, a, v, rc, "1 to 9 or auto", "");
        c->have_res = 1;
        c->res_scale = x;
    } else if (!strcmp(a, "--pgxp")) {
        rc = val_onoff(v, &x);
        if (rc) return cli_fail(err, errn, a, v, rc, "on or off", "");
        c->have_pgxp = 1;
        c->pgxp = x;
    } else if (!strcmp(a, "--widescreen")) {
        if (val_onoff(v, &x)) return cli_fail(err, errn, a, v, -1, "on or off", "");
        c->have_wide = 1;
        c->wide = x;
    } else if (!strcmp(a, "--hd-textures")) {
        if (val_hd(v, c->hd, sizeof c->hd)) return cli_fail(err, errn, a, v, -1, "off or a model name", "");
        c->have_hd = 1;
    } else if (!strcmp(a, "--launch-options")) c->launch_options = v;
    else if (!strcmp(a, "--launch-choice")) c->launch_choice = v;
    else if (!strcmp(a, "--gfx-profile")) c->profile = v;
    else if (!strcmp(a, "--gfx-save")) c->save = v;
    else if (!strcmp(a, "--gfx-fault")) {
        if (!strcmp(v, "vram-poke")) c->fault = GFX_FAULT_VRAM_POKE;
        else return cli_fail(err, errn, a, v, -1, "vram-poke", "");
    }
    return 1;
}

/* ---- profile ---- */
typedef struct Prof {
    int have_preset, preset;
    int have_post, post;
    int have_renderer, renderer;
    int have_res, res_scale;
    int have_pgxp, pgxp;
    int have_wide, wide;
    int have_hd;
    char hd[260];
} Prof;

static char *trim(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static int prof_fail(char *err, size_t n, const char *path, int ln, const char *msg, const char *arg) {
    if (err && n) snprintf(err, n, "r3: %s:%d: %s%s%s", path, ln, msg, *arg ? " " : "", arg);
    return -1;
}

static int prof_load(const char *path, Prof *p, char *err, size_t errn) {
    FILE *f = fopen(path, "rb");
    char line[512];
    int ln = 0;
    memset(p, 0, sizeof *p);
    if (!f) {
        ferr(err, errn, "r3: cannot open gfx profile %s", path);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        char *s, *eq, *key, *val;
        char msg[160];
        int x, rc;
        ln++;
        if (!strchr(line, '\n') && !feof(f)) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "line too long", "");
        }
        s = trim(line);
        if (!*s || *s == '#') continue;
        eq = strchr(s, '=');
        if (!eq) {
            fclose(f);
            snprintf(msg, sizeof msg, "expected 'key = value', got '%.60s'", s);
            return prof_fail(err, errn, path, ln, msg, "");
        }
        *eq = 0;
        key = trim(s);
        val = trim(eq + 1);
        if (!STRICMP(key, "preset")) {
            if (val_preset(val, &x)) {
                snprintf(msg, sizeof msg, "bad value '%.40s' for preset (want vanilla, enhanced or custom)", val);
                fclose(f);
                return prof_fail(err, errn, path, ln, msg, "");
            }
            p->have_preset = 1;
            p->preset = x;
        } else if (!STRICMP(key, "post")) {
            if (val_post(val, &x)) {
                snprintf(msg, sizeof msg, "bad value '%.40s' for post (want none, crt or crt-flat)", val);
                fclose(f);
                return prof_fail(err, errn, path, ln, msg, "");
            }
            p->have_post = 1;
            p->post = x;
        } else if (!STRICMP(key, "renderer")) {
            if (val_renderer(val, &x)) {
                snprintf(msg, sizeof msg, "bad value '%.40s' for renderer (want software or hardware)", val);
                fclose(f);
                return prof_fail(err, errn, path, ln, msg, "");
            }
            p->have_renderer = 1;
            p->renderer = x;
        } else if (!STRICMP(key, "res_scale")) {
            rc = val_res(val, &x);
            if (rc) {
                snprintf(msg, sizeof msg, "bad value '%.40s' for res_scale (want 1 to 9 or auto)", val);
                fclose(f);
                return prof_fail(err, errn, path, ln, msg, "");
            }
            p->have_res = 1;
            p->res_scale = x;
        } else if (!STRICMP(key, "pgxp")) {
            rc = val_onoff(val, &x);
            if (rc) {
                snprintf(msg, sizeof msg, "bad value '%.40s' for pgxp (want on or off)", val);
                fclose(f);
                return prof_fail(err, errn, path, ln, msg, "");
            }
            p->have_pgxp = 1;
            p->pgxp = x;
        } else if (!STRICMP(key, "widescreen")) {
            if (val_onoff(val, &x)) {
                snprintf(msg, sizeof msg, "bad value '%.40s' for widescreen (want on or off)", val);
                fclose(f);
                return prof_fail(err, errn, path, ln, msg, "");
            }
            p->have_wide = 1;
            p->wide = x;
        } else if (!STRICMP(key, "hd_textures")) {
            rc = val_hd(val, p->hd, sizeof p->hd);
            if (rc) {
                snprintf(msg, sizeof msg, "bad value '%.40s' for hd_textures (want off or a model name)", val);
                fclose(f);
                return prof_fail(err, errn, path, ln, msg, "");
            }
            p->have_hd = 1;
        } else {
            snprintf(msg, sizeof msg, "unknown key '%.40s' (keys: preset, post, renderer, res_scale, pgxp, widescreen, hd_textures)", key);
            fclose(f);
            return prof_fail(err, errn, path, ln, msg, "");
        }
    }
    fclose(f);
    return 0;
}

/* ---- resolution ---- */
int gfx_resolve(const GfxCli *c, int headless, int has_input, GfxOpts *o, char *err, size_t errn) {
    Prof p;
    int base = GFX_PRESET_VANILLA;
    memset(&p, 0, sizeof p);
    if (c->profile && prof_load(c->profile, &p, err, errn)) return -1;
    if (c->have_preset) base = c->preset;
    else if (p.have_preset) base = p.preset;
    preset_values(base, o);
    if (p.have_post) o->post = p.post;
    if (p.have_renderer) o->renderer = p.renderer;
    if (p.have_res) o->res_scale = p.res_scale;
    if (p.have_pgxp) o->pgxp = p.pgxp;
    if (p.have_wide) o->wide = p.wide;
    if (p.have_hd) strcpy(o->hd, p.hd);
    if (c->have_post) o->post = c->post;
    if (c->have_renderer) o->renderer = c->renderer;
    if (c->have_res) o->res_scale = c->res_scale;
    if (c->have_pgxp) o->pgxp = c->pgxp;
    if (c->have_wide) o->wide = c->wide;
    if (c->have_hd) strcpy(o->hd, c->hd);

    if (c->launcher && headless) {
        ferr(err, errn, "r3: --launcher needs a window (not --headless)");
        return -1;
    }
    if (c->launcher && has_input) {
        ferr(err, errn, "r3: --launcher cannot be combined with --input (the launcher reads live input)");
        return -1;
    }
    if (c->save && !c->launcher) {
        ferr(err, errn, "r3: --gfx-save needs --launcher");
        return -1;
    }
    if (c->launch_options && !c->launcher) {
        ferr(err, errn, "r3: --launch-options needs --launcher");
        return -1;
    }
    if (c->launch_choice && !c->launch_options) {
        ferr(err, errn, "r3: --launch-choice needs --launch-options");
        return -1;
    }
    if (c->fault == GFX_FAULT_VRAM_POKE && o->post == GFX_POST_NONE) {
        ferr(err, errn, "r3: --gfx-fault vram-poke needs --post crt or crt-flat");
        return -1;
    }
    if (o->res_scale != 1 && o->renderer != GFX_RENDERER_HARDWARE) {
        char rb[16];
        ferr(err, errn, "r3: res_scale %s needs renderer hardware (the software renderer draws at 1x only)",
             res_name(o->res_scale, rb, sizeof rb));
        return -1;
    }
    if (o->pgxp && o->renderer != GFX_RENDERER_HARDWARE) {
        ferr(err, errn, "r3: pgxp on needs renderer hardware (the software renderer draws the GTE's integer vertices only)");
        return -1;
    }
    if (o->wide && o->renderer != GFX_RENDERER_HARDWARE && !headless) {
        ferr(err, errn, "r3: widescreen on needs renderer hardware (the software renderer draws 4:3 only)");
        return -1;
    }
    if (strcmp(o->hd, "off")) {
        char dir[600];
        if (o->renderer != GFX_RENDERER_HARDWARE) {
            ferr(err, errn, "r3: hd_textures %s needs renderer hardware (the software renderer draws the original textures only)",
                 o->hd);
            return -1;
        }
        if (gfx_hd_dir(c->hd_root, o->hd, dir, sizeof dir)) {
            ferr(err, errn, "r3: hd_textures %s: no keys.txt in %s (run: py -3.14 -m tools.upscale keys --model NAME)", o->hd, dir);
            return -1;
        }
    }
    if (headless && !gfx_is_vanilla(o)) {
        ferr(err, errn, "r3: graphics options need a window (not --headless)");
        return -1;
    }
    return 0;
}

/* ---- output ---- */
int gfx_save(const char *path, const GfxOpts *o) {
    FILE *f = fopen(path, "wb");
    char rb[16];
    int ok;
    if (!f) return -1;
    ok = fprintf(f, "# r3 graphics options (written by the launcher; read with --gfx-profile)\n"
                    "preset = %s\npost = %s\nres_scale = %s\npgxp = %s\nwidescreen = %s\nhd_textures = %s\nrenderer = %s\n",
                 gfx_preset_name(o), gfx_post_name(o->post), res_name(o->res_scale, rb, sizeof rb), o->pgxp ? "on" : "off",
                 o->wide ? "on" : "off", o->hd, gfx_renderer_name(o->renderer)) > 0;
    if (fclose(f)) ok = 0;
    return ok ? 0 : -1;
}

/* s as a JSON string body: '"' and '\\' escaped, control characters as spaces, cut to fit n */
static void json_str(char *out, size_t n, const char *s) {
    size_t k = 0;
    for (; *s && k + 3 < n; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') out[k++] = '\\';
        out[k++] = ch < 0x20 ? ' ' : (char)ch;
    }
    out[k] = 0;
}

int gfx_json(char *buf, size_t n, const GfxOpts *o, const char *renderer, int gpu_state, int hwr_state, int res_active,
             int hd_active, int pgxp_active, int wide_active) {
    char rn[96], rs[24], ra[16], hd[540];
    int w;
    json_str(rn, sizeof rn, renderer);
    json_str(hd, sizeof hd, o->hd);
    if (o->res_scale) snprintf(rs, sizeof rs, "%d", o->res_scale);
    else snprintf(rs, sizeof rs, "\"auto\"");
    if (res_active > 0) snprintf(ra, sizeof ra, "%d", res_active);
    else snprintf(ra, sizeof ra, "null");
    w = snprintf(buf, n,
                 "{\"preset\": \"%s\", \"post\": \"%s\", \"res_scale\": %s, \"pgxp\": %s, \"hd_textures\": \"%s\", "
                 "\"renderer\": \"%s\", \"gpu_state_ok\": %s, \"renderer_active\": \"%s\", \"hwr_ok\": %s, \"res_active\": %s, "
                 "\"hd_active\": %s, \"pgxp_active\": %s, \"widescreen_active\": %s}\n",
                 gfx_preset_name(o), gfx_post_name(o->post), rs, o->pgxp ? "true" : "false", hd, rn,
                 gpu_state < 0 ? "null" : gpu_state ? "true" : "false",
                 gfx_renderer_name(hwr_state == 1 ? GFX_RENDERER_HARDWARE : GFX_RENDERER_SOFTWARE),
                 hwr_state < 0 ? "null" : hwr_state ? "true" : "false", ra, hd_active > 0 ? "true" : "false",
                 pgxp_active > 0 ? "true" : "false", wide_active > 0 ? "true" : "false");
    return w < 0 || (size_t)w >= n ? -1 : w;
}

/* ---- launch options (F-LAUNCH) ---- */
static const char *const LAUNCH_IDS[] = {"continue", "rue", "mint", "resume-rue", "resume-mint", NULL};

int gfx_launch_load(const char *path, GfxLaunch *l, char *err, size_t errn) {
    FILE *f = fopen(path, "rb");
    char line[256];
    int ln = 0, blank = 0;
    memset(l, 0, sizeof *l);
    if (!f) {
        ferr(err, errn, "r3: cannot open launch options %s", path);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        char *tab, *label;
        int known = 0;
        ln++;
        if (len && line[len - 1] != '\n' && !feof(f)) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "line too long", "");
        }
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (!len) {
            if (!blank) blank = ln;
            continue;
        }
        if (blank) { /* only trailing blank lines are allowed */
            fclose(f);
            return prof_fail(err, errn, path, blank, "blank line before an option", "");
        }
        if (l->n == GFX_LAUNCH_MAX) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "more than 8 options", "");
        }
        tab = strchr(line, '\t');
        if (!tab) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "missing tab between id and label", "");
        }
        *tab = 0;
        label = tab + 1;
        for (int k = 0; LAUNCH_IDS[k]; k++)
            if (!strcmp(line, LAUNCH_IDS[k])) known = 1;
        if (!known) {
            char msg[160];
            snprintf(msg, sizeof msg, "unknown id '%.20s' (want continue, rue, mint, resume-rue or resume-mint)", line);
            fclose(f);
            return prof_fail(err, errn, path, ln, msg, "");
        }
        if (!*label || strlen(label) > GFX_LAUNCH_LABEL) {
            char msg[80];
            snprintf(msg, sizeof msg, "label must be 1..%d characters (got %d)", GFX_LAUNCH_LABEL, (int)strlen(label));
            fclose(f);
            return prof_fail(err, errn, path, ln, msg, "");
        }
        for (const char *q = label; *q; q++)
            if ((unsigned char)*q < 0x20 || (unsigned char)*q > 0x7e) {
                fclose(f);
                return prof_fail(err, errn, path, ln, "label must be printable ASCII", "");
            }
        strcpy(l->opt[l->n].id, line);
        strcpy(l->opt[l->n].label, label);
        l->n++;
    }
    fclose(f);
    if (!l->n) {
        return prof_fail(err, errn, path, 1, "no options (want 1 to 8 lines of id<TAB>label)", "");
    }
    return 0;
}

int gfx_launch_write(const char *path, const char *id, int dev) {
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return -1;
    ok = fprintf(f, "choice=%s\ndev_mode=%s\n", id, dev ? "on" : "off") > 0;
    if (fclose(f)) ok = 0;
    return ok ? 0 : -1;
}

/* ---- launcher menu model ---- */
/* A crash resume replays the crashed session's own settings, so the graphics and assist/dialogue rows do not apply. */
int gfx_menu_is_resume(const GfxMenu *m) {
    return m->launch.n && strncmp(m->launch.opt[m->pick].id, "resume-", 7) == 0;
}

static int row_applies_to_fresh_start(int r) {
    return r != ROW_CLEAR && r != ROW_START && r != ROW_QUIT;
}

static int row_selectable(const GfxMenu *m, int r) {
    if (gfx_menu_is_resume(m) && row_applies_to_fresh_start(r)) return 0;
    if (r == ROW_RES) return m->o.renderer == GFX_RENDERER_HARDWARE; /* the software renderer draws at 1x only */
    if (r == ROW_HD) return m->o.renderer == GFX_RENDERER_HARDWARE;  /* and the original textures only */
    if (r == ROW_PGXP) return m->o.renderer == GFX_RENDERER_HARDWARE; /* and the GTE's integer vertices */
    if (r == ROW_WIDE) return m->o.renderer == GFX_RENDERER_HARDWARE; /* and 4:3 */
    return r == ROW_PRESET || r == ROW_POST || r == ROW_RENDERER ||
           r == ROW_SPEED || r == ROW_AUTO || r == ROW_CSKIP || r == ROW_CLEAR || r == ROW_START || r == ROW_QUIT ||
           r == ROW_DEV;
}

void gfx_menu_init(GfxMenu *m, const GfxOpts *o) {
    memset(m, 0, sizeof *m);
    m->o = *o;
    m->cursor = ROW_START;
}

void gfx_menu_set_hd_models(GfxMenu *m, const char *const *names, int n) {
    m->hd_n = 0;
    for (int i = 0; i < n && m->hd_n < 16; i++)
        if (names[i][0] && strlen(names[i]) < sizeof m->hd_models[0] && strcmp(names[i], "off"))
            strcpy(m->hd_models[m->hd_n++], names[i]);
}

/* The HD row: off, then the models, and round. A model the list does not have (a path from the CLI) counts as off. */
static void menu_step_hd(GfxMenu *m, int step) {
    int at = 0, n = m->hd_n + 1;
    for (int i = 0; i < m->hd_n; i++)
        if (!strcmp(m->o.hd, m->hd_models[i])) at = i + 1;
    at = (at + step + n) % n;
    snprintf(m->o.hd, sizeof m->o.hd, "%s", at ? m->hd_models[at - 1] : "off");
}

void gfx_menu_set_launch(GfxMenu *m, const GfxLaunch *l) {
    memset(&m->launch, 0, sizeof m->launch);
    if (l) m->launch = *l;
    m->pick = 0;
}

int gfx_menu_pick_id(GfxMenu *m, const char *id) {
    for (int k = 0; k < m->launch.n; k++)
        if (!strcmp(m->launch.opt[k].id, id)) {
            m->pick = k;
            return 0;
        }
    return -1;
}

const char *gfx_menu_choice(const GfxMenu *m) {
    return m->launch.n ? m->launch.opt[m->pick].id : NULL;
}

static void menu_toggle_preset(GfxMenu *m) {
    int to = !strcmp(gfx_preset_name(&m->o), "vanilla") ? GFX_PRESET_ENHANCED : GFX_PRESET_VANILLA;
    GfxOpts n;
    preset_values(to, &n);
    m->o = n;
}

static void menu_move(GfxMenu *m, int step) {
    do m->cursor = (m->cursor + step + GFXM_ROWS) % GFXM_ROWS;
    while (!row_selectable(m, m->cursor));
}

int gfx_menu_press(GfxMenu *m, unsigned b) {
    if (b == GFXB_START) return GFXM_START;
    if (!(b == GFXB_CONFIRM && m->cursor == ROW_CLEAR)) m->armed = 0; /* only a second Cross in a row clears */
    if (b == GFXB_UP) menu_move(m, -1);
    else if (b == GFXB_DOWN) menu_move(m, 1);
    else if (b == GFXB_LEFT || b == GFXB_RIGHT || b == GFXB_CONFIRM) {
        if (m->cursor == ROW_PRESET) menu_toggle_preset(m);
        else if (m->cursor == ROW_POST) m->o.post = m->o.post == GFX_POST_NONE ? GFX_POST_CRT_FLAT : m->o.post == GFX_POST_CRT_FLAT ? GFX_POST_CRT : GFX_POST_NONE;
        else if (m->cursor == ROW_RENDERER) {
            m->o.renderer = !m->o.renderer;
            if (m->o.renderer == GFX_RENDERER_SOFTWARE) { /* keep a set gfx_resolve accepts */
                m->o.res_scale = 1;
                m->o.pgxp = 0;
                m->o.wide = 0;
                strcpy(m->o.hd, "off");
            }
        } else if (m->cursor == ROW_RES) /* 1x .. 9x, auto, and round (auto is 0) */
            m->o.res_scale = b == GFXB_LEFT ? (m->o.res_scale + 9) % 10 : (m->o.res_scale + 1) % 10;
        else if (m->cursor == ROW_PGXP) m->o.pgxp = !m->o.pgxp;
        else if (m->cursor == ROW_WIDE) m->o.wide = !m->o.wide;
        else if (m->cursor == ROW_HD) menu_step_hd(m, b == GFXB_LEFT ? -1 : 1);
        else if (m->cursor == ROW_DEV) m->dev = !m->dev;
        else if (m->cursor == ROW_SPEED) m->speed = (m->speed + (b == GFXB_LEFT ? 2 : 1)) % 3;
        else if (m->cursor == ROW_AUTO) m->dauto = (m->dauto + (b == GFXB_LEFT ? 2 : 1)) % 3;
        else if (m->cursor == ROW_CSKIP) m->cskip = !m->cskip;
        else if (b == GFXB_CONFIRM && m->cursor == ROW_CLEAR) {
            if (m->armed) {
                m->armed = 0;
                return GFXM_CLEAR;
            }
            m->armed = 1;
        }
        else if (m->cursor == ROW_START && m->launch.n && b != GFXB_CONFIRM)
            m->pick = (m->pick + (b == GFXB_LEFT ? m->launch.n - 1 : 1)) % m->launch.n;
        else if (b == GFXB_CONFIRM && m->cursor == ROW_START) return GFXM_START;
        else if (b == GFXB_CONFIRM && m->cursor == ROW_QUIT) return GFXM_QUIT;
    }
    return GFXM_NONE;
}

void gfx_menu_rows(const GfxMenu *m, GfxMenuRow rows[GFXM_ROWS]) {
    memset(rows, 0, sizeof(GfxMenuRow) * GFXM_ROWS);
    for (int r = 0; r < GFXM_ROWS; r++) rows[r].selectable = row_selectable(m, r);
    snprintf(rows[ROW_PRESET].label, sizeof rows[0].label, "Preset");
    snprintf(rows[ROW_PRESET].value, sizeof rows[0].value, "%s", gfx_preset_name(&m->o));
    snprintf(rows[ROW_POST].label, sizeof rows[0].label, "Post filter");
    snprintf(rows[ROW_POST].value, sizeof rows[0].value, "%s", m->o.post == GFX_POST_CRT_FLAT ? "CRT (flat)" : m->o.post == GFX_POST_CRT ? "CRT (curved)" : "none");
    snprintf(rows[ROW_RENDERER].label, sizeof rows[0].label, "Renderer");
    snprintf(rows[ROW_RENDERER].value, sizeof rows[0].value, "%s", gfx_renderer_name(m->o.renderer));
    snprintf(rows[ROW_RES].label, sizeof rows[0].label, "Resolution scale");
    if (m->o.renderer != GFX_RENDERER_HARDWARE) snprintf(rows[ROW_RES].value, sizeof rows[0].value, "1x  (needs hardware)");
    else if (!m->o.res_scale) snprintf(rows[ROW_RES].value, sizeof rows[0].value, "auto");
    else snprintf(rows[ROW_RES].value, sizeof rows[0].value, "%dx", m->o.res_scale);
    snprintf(rows[ROW_PGXP].label, sizeof rows[0].label, "PGXP");
    if (m->o.renderer != GFX_RENDERER_HARDWARE) snprintf(rows[ROW_PGXP].value, sizeof rows[0].value, "off  (needs hardware)");
    else snprintf(rows[ROW_PGXP].value, sizeof rows[0].value, "%s", m->o.pgxp ? "on" : "off");
    snprintf(rows[ROW_HD].label, sizeof rows[0].label, "HD textures");
    if (m->o.renderer != GFX_RENDERER_HARDWARE) snprintf(rows[ROW_HD].value, sizeof rows[0].value, "off  (needs hardware)");
    else snprintf(rows[ROW_HD].value, sizeof rows[0].value, "%s", m->o.hd);
    snprintf(rows[ROW_WIDE].label, sizeof rows[0].label, "Widescreen");
    if (m->o.renderer != GFX_RENDERER_HARDWARE) snprintf(rows[ROW_WIDE].value, sizeof rows[0].value, "off  (needs hardware)");
    else snprintf(rows[ROW_WIDE].value, sizeof rows[0].value, "%s", m->o.wide ? "on" : "off");
    snprintf(rows[ROW_SPEED].label, sizeof rows[0].label, "Text speed");
    snprintf(rows[ROW_SPEED].value, sizeof rows[0].value, "%s", m->speed == 2 ? "Instant" : m->speed == 1 ? "Fast" : "Normal");
    snprintf(rows[ROW_AUTO].label, sizeof rows[0].label, "Dialogue auto");
    snprintf(rows[ROW_AUTO].value, sizeof rows[0].value, "%s", m->dauto == 2 ? "Full auto" : m->dauto == 1 ? "Skip seen" : "Off");
    snprintf(rows[ROW_CSKIP].label, sizeof rows[0].label, "Cutscene skip");
    snprintf(rows[ROW_CSKIP].value, sizeof rows[0].value, "%s", m->cskip ? "on" : "off");
    snprintf(rows[ROW_CLEAR].label, sizeof rows[0].label, "Clear seen history");
    if (m->armed) snprintf(rows[ROW_CLEAR].value, sizeof rows[0].value, "Cross to confirm");
    else if (m->seen >= 0) snprintf(rows[ROW_CLEAR].value, sizeof rows[0].value, "(%d read)", m->seen);
    if (m->launch.n) {
        snprintf(rows[ROW_START].label, sizeof rows[0].label, "Start");
        snprintf(rows[ROW_START].value, sizeof rows[0].value, "< %s >", m->launch.opt[m->pick].label);
    } else snprintf(rows[ROW_START].label, sizeof rows[0].label, "Start game");
    snprintf(rows[ROW_QUIT].label, sizeof rows[0].label, "Quit");
    snprintf(rows[ROW_DEV].label, sizeof rows[0].label, "%s", m->tools ? "Debug tools" : "Developer mode");
    snprintf(rows[ROW_DEV].value, sizeof rows[0].value, "%s", m->dev ? "on" : "off");
    if (gfx_menu_is_resume(m)) /* the stored values stay; only what is shown changes */
        for (int r = 0; r < GFXM_ROWS; r++)
            if (row_applies_to_fresh_start(r)) snprintf(rows[r].value, sizeof rows[0].value, "as recorded");
}

/* ---- Mods screen model (gfx.h) ---- */

static int mods_name_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > GFX_MODS_NAME || s[0] == ' ' || s[n - 1] == ' ') return 0;
    for (; *s; s++)
        if (!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == ' ' || *s == '_' ||
              *s == '-'))
            return 0;
    return 1;
}

/* "-" or comma-separated 8-hex-digit keys -> mod->keys. 0 ok, -1 bad. */
static int mods_keys(const char *s, GfxMod *mod) {
    mod->nkeys = 0;
    if (!strcmp(s, "-")) return 0;
    for (;;) {
        unsigned v = 0;
        for (int k = 0; k < 8; k++, s++) {
            int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : -1;
            if (d < 0) return -1;
            v = v << 4 | (unsigned)d;
        }
        if (mod->nkeys == GFX_MODS_KEYS) return -1;
        mod->keys[mod->nkeys++] = v;
        if (!*s) return 0;
        if (*s++ != ',') return -1;
    }
}

int gfx_mods_load(const char *path, GfxMods *m, char *err, size_t errn) {
    FILE *f = fopen(path, "rb");
    char line[1024];
    int ln = 0;
    memset(m, 0, sizeof *m);
    if (!f) {
        ferr(err, errn, "r3: cannot open mods options %s", path);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        char *field[4];
        int nf = 1;
        GfxMod *mod;
        ln++;
        if (len && line[len - 1] != '\n' && !feof(f)) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "line too long", "");
        }
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (!len) continue;
        field[0] = line;
        for (char *p = line; *p && nf <= 4; p++)
            if (*p == '\t') {
                *p = 0;
                if (nf < 4) field[nf] = p + 1;
                nf++;
            }
        if (nf != 4) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "want on|off<TAB>edit|scene<TAB>name<TAB>keys", "");
        }
        if (m->n == GFX_MODS_MAX) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "more than 32 projects", "");
        }
        mod = &m->mod[m->n];
        if (strcmp(field[0], "on") && strcmp(field[0], "off")) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "first field must be on or off", "");
        }
        if (strcmp(field[1], "edit") && strcmp(field[1], "scene")) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "second field must be edit or scene", "");
        }
        if (!mods_name_ok(field[2])) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "bad project name", field[2]);
        }
        for (int k = 0; k < m->n; k++)
            if (!strcmp(m->mod[k].name, field[2])) {
                fclose(f);
                return prof_fail(err, errn, path, ln, "project listed twice:", field[2]);
            }
        if (mods_keys(field[3], mod)) {
            fclose(f);
            return prof_fail(err, errn, path, ln, "keys must be - or comma-separated 8 hex digits (at most 64)", "");
        }
        strcpy(mod->name, field[2]);
        mod->on = !strcmp(field[0], "on");
        mod->scene = !strcmp(field[1], "scene");
        m->n++;
    }
    fclose(f);
    return 0;
}

int gfx_mods_write(const char *path, const GfxMods *m) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    for (int i = 0; i < m->n; i++)
        if (m->mod[i].on) fprintf(f, "%s\n", m->mod[i].name);
    return fclose(f) ? -1 : 0;
}

int gfx_mods_press(GfxMods *m, unsigned b) {
    if (b & (GFXB_BACK | GFXB_START)) return 1;
    if (!m->n) return 0;
    if (b & GFXB_UP) m->cursor = (m->cursor + m->n - 1) % m->n;
    else if (b & GFXB_DOWN) m->cursor = (m->cursor + 1) % m->n;
    else if (b & GFXB_CONFIRM) m->mod[m->cursor].on = !m->mod[m->cursor].on;
    else if (b & (GFXB_LEFT | GFXB_RIGHT)) {
        int j = m->cursor + (b & GFXB_LEFT ? -1 : 1);
        if (j >= 0 && j < m->n) {
            GfxMod t = m->mod[j];
            m->mod[j] = m->mod[m->cursor];
            m->mod[m->cursor] = t;
            m->cursor = j;
        }
    }
    return 0;
}

static int mods_share(const GfxMod *a, const GfxMod *b) {
    for (int i = 0; i < a->nkeys; i++)
        for (int k = 0; k < b->nkeys; k++)
            if (a->keys[i] == b->keys[k]) return 1;
    return 0;
}

int gfx_mods_conflict(const GfxMods *m, int i) {
    if (i < 0 || i >= m->n || !m->mod[i].on) return -1;
    for (int d = 1; d < m->n; d++)
        for (int s = -1; s <= 1; s += 2) {
            int j = i + s * d;
            if (j >= 0 && j < m->n && m->mod[j].on && mods_share(&m->mod[i], &m->mod[j])) return j;
        }
    return -1;
}

int gfx_mods_count_on(const GfxMods *m) {
    int n = 0;
    for (int i = 0; i < m->n; i++) n += m->mod[i].on;
    return n;
}

int gfx_mods_set(GfxMods *m, const char *csv) {
    GfxMods out = *m;
    int k = 0;
    char buf[GFX_MODS_MAX * (GFX_MODS_NAME + 1) + 1], *tok, *ctx = NULL;
    if (strlen(csv) >= sizeof buf) return -1;
    strcpy(buf, csv);
    for (int i = 0; i < out.n; i++) out.mod[i].on = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        int at = -1;
        for (int i = k; i < out.n; i++)
            if (!strcmp(out.mod[i].name, tok)) at = i;
        if (at < 0) return -1;
        GfxMod t = out.mod[at];
        memmove(&out.mod[k + 1], &out.mod[k], sizeof(GfxMod) * (size_t)(at - k));
        out.mod[k] = t;
        out.mod[k++].on = 1;
    }
    out.cursor = 0;
    *m = out;
    return 0;
}

/* ---- what a press did (plan 011 item 5.7: the launcher sounds a refusal when nothing changed) ---- */
int gfx_menu_press_fx(GfxMenu *m, unsigned b, int *fx) {
    GfxMenu was = *m;
    int act = gfx_menu_press(m, b);
    if (act != GFXM_NONE) *fx = GFXO_CHANGED;
    else if (m->cursor != was.cursor) *fx = GFXO_MOVED;
    else if (m->o.base != was.o.base || !same(&m->o, &was.o) || m->dev != was.dev || m->speed != was.speed ||
             m->dauto != was.dauto || m->cskip != was.cskip || m->pick != was.pick || m->armed != was.armed)
        *fx = GFXO_CHANGED;
    else *fx = GFXO_NONE;
    return act;
}

/* ---- the whole Mods screen: Game rows, then the projects (gfx.h) ---- */
void gfx_game_rows(const GfxMenu *m, GfxMenuRow rows[GFX_GAME_ROWS]) {
    int resume = gfx_menu_is_resume(m);
    memset(rows, 0, sizeof(GfxMenuRow) * GFX_GAME_ROWS);
    snprintf(rows[MROW_ASSIST].label, sizeof rows[0].label, "Platform assist");
    snprintf(rows[MROW_ASSIST].value, sizeof rows[0].value, "%s", m->assist ? "on" : "off");
    snprintf(rows[MROW_ATELIER].label, sizeof rows[0].label, "Skip Atelier games");
    snprintf(rows[MROW_ATELIER].value, sizeof rows[0].value, "%s", m->atelier ? "on" : "off");
    snprintf(rows[MROW_MAYA].label, sizeof rows[0].label, "Maya on the select screen");
    snprintf(rows[MROW_MAYA].value, sizeof rows[0].value, "%s", m->maya ? "on" : "off");
    snprintf(rows[MROW_COSTUME].label, sizeof rows[0].label, "Rue's costume");
    snprintf(rows[MROW_COSTUME].value, sizeof rows[0].value, "%s",
             m->costume == 3 ? "Christmas" : m->costume == 2 ? "Ask" : m->costume ? "B (no hat)" : "A");
    snprintf(rows[MROW_MINT].label, sizeof rows[0].label, "Mint's costume");
    snprintf(rows[MROW_MINT].value, sizeof rows[0].value, "%s", m->mint ? "Christmas" : "A");
    snprintf(rows[MROW_AIRFORM].label, sizeof rows[0].label, "Mid-air transform");
    snprintf(rows[MROW_AIRFORM].value, sizeof rows[0].value, "%s", m->airform ? "on" : "off");
    for (int r = 0; r < GFX_GAME_ROWS; r++) {
        rows[r].selectable = !resume;
        if (resume) snprintf(rows[r].value, sizeof rows[0].value, "as recorded"); /* the stored values stay */
    }
}

int gfx_modscreen_press(GfxMenu *m, GfxMods *mods, unsigned b, int *fx) {
    int np = mods ? mods->n : 0, n = GFX_GAME_ROWS + np, r = m->mcursor;
    *fx = GFXO_NONE;
    if (b & (GFXB_BACK | GFXB_START)) return 1;
    if (b & (GFXB_UP | GFXB_DOWN)) { /* n >= GFX_GAME_ROWS > 1, so the cursor always moves */
        m->mcursor = (r + (b & GFXB_UP ? n - 1 : 1)) % n;
        *fx = GFXO_MOVED;
        return 0;
    }
    if (!(b & (GFXB_LEFT | GFXB_RIGHT | GFXB_CONFIRM))) return 0;
    if (r < GFX_GAME_ROWS) {
        if (gfx_menu_is_resume(m)) return 0; /* a crash resume replays the session's own settings */
        if (r == MROW_ASSIST) m->assist = !m->assist;
        else if (r == MROW_ATELIER) m->atelier = !m->atelier;
        else if (r == MROW_MAYA) m->maya = !m->maya;
        else if (r == MROW_MINT) m->mint = !m->mint;
        else if (r == MROW_COSTUME) m->costume = (m->costume + 1) % 4; /* A, B, Ask, Christmas */
        else m->airform = !m->airform;
        *fx = GFXO_CHANGED;
        return 0;
    }
    if (r - GFX_GAME_ROWS >= np) return 0; /* no such project (never reached: the cursor wraps at n) */
    mods->cursor = r - GFX_GAME_ROWS;
    if (b & GFXB_CONFIRM) {
        gfx_mods_press(mods, GFXB_CONFIRM);
        *fx = GFXO_CHANGED;
    } else {
        gfx_mods_press(mods, b & GFXB_LEFT ? GFXB_LEFT : GFXB_RIGHT);
        if (mods->cursor != r - GFX_GAME_ROWS) *fx = GFXO_CHANGED; /* moved in the order; the first/last stays: nothing */
        m->mcursor = GFX_GAME_ROWS + mods->cursor;
    }
    return 0;
}
