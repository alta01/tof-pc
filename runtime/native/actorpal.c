/* Actor palettes: see actorpal.h. */
#define _USE_MATH_DEFINES
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actorpal.h"
#include "gpucmd.h"
#include "rtx.h" /* gpu_vram */

#define MAX_RULES 8u           /* saved in full by actorpal_ss: keep the state size in mind */
#define CUR_MAP 0x800a7e10u    /* the current map id */
#define SCENE_PTR 0x800a7c6cu  /* the scene: +0x20 entity count, +0x28 the entity array (tools/idhunt/ram.py) */
#define ENT_STRIDE 0x9cu
#define ENT_ACTOR 0x48u        /* entity -> its model actor (one of 16 at ACTORS) */
#define ACTORS 0x800a8b38u
#define ACTOR_SIZE 0x50cu
#define N_ACTORS 16u
#define A_TABLE 0x180u         /* the texture table 8002b534 built for this actor: 6 bytes per texture */
#define A_MODEL 0xf0u          /* +0x14 of what this points to is the bundle's texture section (u16 count at +4) */
#define A_PARTS_HDR 0x174u     /* byte +4 of what this points to: the number of model parts */
#define A_PARTS 0x17cu         /* the actor's part entries, 0x2c each: +0 the part (u16 face count at +2), +0x10 and
                                * +0x14 the two primitive buffers (one per frame buffer) built for this actor, +0x18
                                * the size of each buffer in bytes */
#define PART_STRIDE 0x2cu
#define PART_BUF_SIZE 0x18u
#define MAX_TEX 64u
#define MAX_CLUTS 16u
#define MAX_PARTS 64u
#define MAX_BUF 0x10000u       /* bytes per primitive buffer (the Purrel's largest is 0x8a0) */

typedef struct {
    u32 map, entity, hue;
    u16 clut[MAX_CLUTS];       /* per CLUT id seen: the colours the game uploaded, and what we wrote over them */
    u16 orig[MAX_CLUTS][16];
    u16 done[MAX_CLUTS][16];
    u32 nclut;
    double delta;              /* the rotation chosen from the CLUTs (degrees); valid when have_delta */
    int have_delta;
    u32 gen;                   /* bumped whenever delta changes (0: no rotation yet) */
    u32 *made;                 /* vertex colours we wrote: MADE_SLOTS x {colour + 1, source colour, gen} */
} Rule;

static Rule rules[MAX_RULES];
static u32 n_rules;

int actorpal_add(u32 map, u32 entity, u32 hue) {
    if (n_rules == MAX_RULES || hue > 359u) return -1;
    memset(&rules[n_rules], 0, sizeof rules[n_rules]);
    rules[n_rules].map = map;
    rules[n_rules].entity = entity;
    rules[n_rules].hue = hue;
    n_rules++;
    fprintf(stderr, "r3: actor palette: map 0x%x entity %u hue %u\n", map, entity, hue);
    return 0;
}

/* ---------------------------------------------------------------- colour */

static double hue2rgb(double p, double q, double t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6) return p + (q - p) * 6 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
    return p;
}

/* r, g, b in 0..1 -> hue (degrees), saturation, lightness (HSL). */
static void to_hsl(double r, double g, double b, double *h, double *sat, double *l) {
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn;
    *l = (mx + mn) / 2;
    *h = *sat = 0;
    if (d == 0) return;
    *sat = *l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
    if (mx == r) *h = fmod((g - b) / d + 6, 6);
    else if (mx == g) *h = (b - r) / d + 2;
    else *h = (r - g) / d + 4;
    *h *= 60;
}

/* Turn (r, g, b) in 0..1 by delta degrees, keeping saturation and lightness. Greys are unchanged. */
static void rotate(double *r, double *g, double *b, double delta) {
    double h, sat, l, q, p;
    to_hsl(*r, *g, *b, &h, &sat, &l);
    if (sat == 0) return;
    h = fmod(h + delta + 720, 360) / 360;
    q = l < 0.5 ? l * (1 + sat) : l + sat - l * sat;
    p = 2 * l - q;
    *r = hue2rgb(p, q, h + 1.0 / 3);
    *g = hue2rgb(p, q, h);
    *b = hue2rgb(p, q, h - 1.0 / 3);
}

static void hsl15(u16 c, double *h, double *sat, double *l) {
    to_hsl((c & 31u) / 31.0, (c >> 5 & 31u) / 31.0, (c >> 10 & 31u) / 31.0, h, sat, l);
}

u16 actorpal_rotate(u16 c, double delta) {
    double r = (c & 31u) / 31.0, g = (c >> 5 & 31u) / 31.0, b = (c >> 10 & 31u) / 31.0;
    if (!(c & 0x7fffu)) return c;
    rotate(&r, &g, &b, delta);
    u16 out = (u16)((c & 0x8000u) | (u32)lround(b * 31) << 10 | (u32)lround(g * 31) << 5 | (u32)lround(r * 31));
    /* a colour that rounds to 0x0000 would turn transparent: keep the darkest opaque value instead */
    return (out & 0x7fffu) ? out : (u16)(out | 0x0400u);
}

u32 actorpal_rotate24(u32 rgb, double delta) {
    double r = (rgb & 0xffu) / 255.0, g = (rgb >> 8 & 0xffu) / 255.0, b = (rgb >> 16 & 0xffu) / 255.0;
    rotate(&r, &g, &b, delta);
    return (u32)lround(r * 255) | (u32)lround(g * 255) << 8 | (u32)lround(b * 255) << 16;
}

/* The saturation-weighted circular mean hue (degrees) of the clearly coloured entries, or -1 when there are none. */
static double mean_hue(const u16 *c, u32 n) {
    double x = 0, y = 0, h, sat, l;
    for (u32 i = 0; i < n; i++) {
        hsl15(c[i], &h, &sat, &l);
        if (!(c[i] & 0x7fffu) || sat < 0.2 || l < 0.1 || l > 0.9) continue;
        x += sat * cos(h * M_PI / 180);
        y += sat * sin(h * M_PI / 180);
    }
    if (x == 0 && y == 0) return -1;
    return fmod(atan2(y, x) * 180 / M_PI + 360, 360);
}

/* ---------------------------------------------------------------- guest reads */

static int in_ram(u32 a, u32 n) { return a >= 0x80000000u && a + n <= 0x80000000u + RT_RAM_SIZE && a + n > a; }

static u32 r32(u32 a) { return in_ram(a, 4) ? mem_r32(a) : 0u; }
static u16 r16(u32 a) { return in_ram(a, 2) ? mem_r16(a) : 0u; }
static u8 r8(u32 a) { return in_ram(a, 1) ? mem_r8(a) : 0u; }

/* The CLUT ids of `actor`'s texture table -> count (distinct, at most max), 0 when it has none yet. */
static u32 actor_cluts(u32 actor, u16 *out, u32 max) {
    u32 table = r32(actor + A_TABLE), tex = r32(r32(actor + A_MODEL) + 0x14u), n = 0, ntex;
    if (!in_ram(table, 6) || !in_ram(tex, 8)) return 0;
    ntex = r16(tex + 4u);
    if (!ntex || ntex > MAX_TEX) return 0;
    for (u32 i = 0; i < ntex; i++) {
        u16 id = r16(table + 6u * i + 2u);
        u32 k = 0;
        while (k < n && out[k] != id) k++;
        if (k == n && n < max) out[n++] = id;
    }
    return n;
}

static int is_actor(u32 a) { return a >= ACTORS && a < ACTORS + N_ACTORS * ACTOR_SIZE && (a - ACTORS) % ACTOR_SIZE == 0; }

/* 1 when a live actor other than `self` names CLUT `id` in its table. */
static int shared(u32 self, u16 id) {
    for (u32 k = 0; k < N_ACTORS; k++) {
        u32 a = ACTORS + k * ACTOR_SIZE;
        u16 ids[MAX_CLUTS];
        if (a == self) continue;
        u32 n = actor_cluts(a, ids, MAX_CLUTS);
        for (u32 i = 0; i < n; i++)
            if (ids[i] == id) return 1;
    }
    return 0;
}

/* GP0 polygon size in words after the tag, from its command byte (0x20..0x3f): 1 for colour + command, then per
 * vertex an XY word, a UV word when textured, and a colour word for every vertex but the first when gouraud. */
static u32 poly_words(u8 code) {
    u32 nv = (code & 8u) ? 4u : 3u;
    if (code < 0x20u || code > 0x3fu) return 0;
    return 1u + nv * ((code & 4u) ? 2u : 1u) + ((code & 0x10u) ? nv - 1u : 0u);
}

/* ---------------------------------------------------------------- per frame */

/* The actor's CLUTs (VRAM): pick one rotation from their colours and apply it. */
static void apply_cluts(Rule *ru, u32 actor) {
    u32 n, slot[MAX_CLUTS], changed = 0, m = 0;
    u16 ids[MAX_CLUTS], src[MAX_CLUTS * 16];
    double mean;
    if (!(n = actor_cluts(actor, ids, MAX_CLUTS))) return;
    /* Find each CLUT's source colours: our cached original while the row still holds what we wrote, else what the
     * game has (re)uploaded. CLUTs another live actor also names are left out (never recoloured). */
    for (u32 i = 0; i < n; i++) {
        u32 x = (ids[i] & 63u) * 16u, y = ids[i] >> 6, k = 0;
        if (x + 16u > GPU_VRAM_W || y >= GPU_VRAM_H || shared(actor, ids[i])) continue;
        const u16 *row = &gpu_vram[y * GPU_VRAM_W + x];
        while (k < ru->nclut && ru->clut[k] != ids[i]) k++;
        if (k == ru->nclut) {
            if (k == MAX_CLUTS) continue;
            ru->clut[ru->nclut++] = ids[i];
        } else if (!memcmp(row, ru->done[k], sizeof ru->done[k])) {
            memcpy(&src[16u * m], ru->orig[k], sizeof ru->orig[k]);
            slot[m++] = k;
            continue;
        }
        memcpy(ru->orig[k], row, sizeof ru->orig[k]);
        memcpy(&src[16u * m], row, sizeof ru->orig[k]);
        slot[m++] = k;
        changed = 1;
    }
    if (!changed || (mean = mean_hue(src, 16u * m)) < 0) return;
    /* One rotation for the whole actor: its mean hue lands on the rule's hue, neighbouring shades stay apart. */
    if (!ru->have_delta || ru->delta != (double)ru->hue - mean) {
        ru->gen++;
        fprintf(stderr, "r3: actor palette: entity %u, %u CLUT(s), mean hue %.1f, turned by %.1f degrees\n", ru->entity,
                m, mean, (double)ru->hue - mean);
    }
    ru->delta = (double)ru->hue - mean;
    ru->have_delta = 1;
    for (u32 j = 0; j < m; j++) {
        u32 k = slot[j], x = (ru->clut[k] & 63u) * 16u, y = ru->clut[k] >> 6;
        u16 *row = &gpu_vram[y * GPU_VRAM_W + x], *want = ru->done[k];
        want[0] = ru->orig[k][0];
        for (u32 i = 1; i < 16; i++) want[i] = actorpal_rotate(ru->orig[k][i], ru->delta);
        if (!memcmp(row, want, 16 * sizeof *want)) continue;
        if (gpucmd_active) gpucmd_rec_upload((s32)x, (s32)y, 16, 1, want);
        memcpy(row, want, 16 * sizeof *want);
    }
}

/* What a vertex colour we wrote was made from: key = our colour + 1 (0 = empty), so a colour met again is known to be
 * ours whichever buffer, part or frame it turns up in (the game refills one frame buffer from the other). */
#define MADE_SLOTS 2048u        /* x 12 bytes x MAX_RULES in every save state */

static u32 *made_slot(Rule *ru, u32 colour) {
    u32 i = (colour * 2654435761u) % MADE_SLOTS;
    if (!ru->made && !(ru->made = calloc(MADE_SLOTS, 3u * sizeof(u32)))) return NULL;
    for (u32 n = 0; n < MADE_SLOTS; n++, i = (i + 1u) % MADE_SLOTS) {
        u32 *s = &ru->made[3u * i]; /* key, source colour, gen */
        if (!s[0] || s[0] == colour + 1u) return s;
    }
    return NULL; /* full */
}

/* One vertex colour (the low 24 bits of the word at addr). */
static void vertex(Rule *ru, u32 addr) {
    u32 word = mem_r32(addr), cur = word & 0xffffffu, src = cur, done, *s = made_slot(ru, cur);
    if (s && s[0]) {
        if (s[2] == ru->gen) return; /* ours, with the current rotation */
        src = s[1];                  /* ours with an older rotation: redo it from the game's colour */
    }
    done = actorpal_rotate24(src, ru->delta);
    if (!(s = made_slot(ru, done))) return; /* table full: leave the game's colour, never turn one twice */
    s[0] = done + 1u;
    s[1] = src;
    s[2] = ru->gen;
    if (done != cur) mem_w32(addr, (word & 0xff000000u) | done);
}

/* The actor's untextured faces carry their colour in the primitives it owns (two buffers per model part, built for
 * this actor; the face handlers rewrite XY and the ordering-table link), so they take the same rotation as its CLUTs.
 * Textured faces are left alone: their colour is the texture's (already turned) times a grey shade.
 * A buffer is walked to its byte size, not the part's face count: some faces build more than one primitive (the
 * Purrel's head part has 58 faces and 64 primitives; the 6 past the count include the orange top of its hood). */
static void apply_vertices(Rule *ru, u32 actor) {
    u32 hdr = r32(actor + A_PARTS_HDR), ents = r32(actor + A_PARTS), nparts = r8(hdr + 4u);
    if (!in_ram(hdr, 8) || !in_ram(ents, PART_STRIDE) || nparts > MAX_PARTS) return;
    for (u32 i = 0; i < nparts; i++) {
        u32 e = ents + PART_STRIDE * i, size = r32(e + PART_BUF_SIZE);
        if (size > MAX_BUF) return;
        for (u32 buf = 0x10u; buf <= 0x14u; buf += 4u) {
            u32 p = r32(e + buf), end = p + size;
            if (!in_ram(p, size)) continue;
            while (p < end) {
                u8 code = r8(p + 7u);
                u32 n = poly_words(code), nv = (code & 8u) ? 4u : 3u;
                if (!n || p + 4u * (n + 1u) > end) break; /* not a polygon, or one past the size: stop this buffer */
                if (!(code & 4u)) {
                    vertex(ru, p + 4u);
                    if (code & 0x10u)
                        for (u32 v = 1; v < nv; v++) vertex(ru, p + 4u + 8u * v);
                }
                p += 4u * (n + 1u);
            }
        }
    }
}

static void apply(Rule *ru) {
    u32 scene = r32(SCENE_PTR), arr, actor;
    if (!in_ram(scene, 0x2c) || ru->entity >= r32(scene + 0x20u)) return;
    arr = r32(scene + 0x28u);
    actor = r32(arr + ru->entity * ENT_STRIDE + ENT_ACTOR);
    if (!is_actor(actor)) return;
    apply_cluts(ru, actor);
    if (ru->have_delta) apply_vertices(ru, actor);
}

void actorpal_vsync(u32 frame) {
    (void)frame;
    if (!n_rules) return;
    u32 map = r32(CUR_MAP);
    for (u32 i = 0; i < n_rules; i++)
        if (rules[i].map == map) apply(&rules[i]);
}

/* ---------------------------------------------------------------- save states (actorpal.h) */

static u32 ss_made[MADE_SLOTS * 3u]; /* one slot's table, as saved */

size_t actorpal_ss_bytes(void) {
    Rule r;
    size_t slot = sizeof r.map + sizeof r.entity + sizeof r.hue + sizeof r.nclut + sizeof r.clut + sizeof r.orig +
                  sizeof r.done + sizeof r.delta + sizeof r.have_delta + sizeof r.gen + sizeof ss_made;
    return sizeof n_rules + MAX_RULES * slot;
}

void actorpal_ss(SsIo *io) {
    u32 n = n_rules, used[MAX_RULES] = {0};
    SS(io, n);
    ss_refuse(io, n > MAX_RULES, "actor palettes: %u rules saved, at most %u", n, MAX_RULES);
    for (u32 i = 0; i < MAX_RULES; i++) {
        Rule tmp, *ru = &tmp;
        memset(&tmp, 0, sizeof tmp);
        if (!io->load && i < n_rules) ru = &rules[i];
        SS(io, ru->map);
        SS(io, ru->entity);
        SS(io, ru->hue);
        SS(io, ru->nclut);
        SS_ARR(io, ru->clut);
        SS_ARR(io, ru->orig);
        SS_ARR(io, ru->done);
        SS(io, ru->delta);
        SS(io, ru->have_delta);
        SS(io, ru->gen);
        if (!io->load) {
            if (ru->made) memcpy(ss_made, ru->made, sizeof ss_made);
            else memset(ss_made, 0, sizeof ss_made);
        }
        SS_ARR(io, ss_made);
        if (!io->load || i >= n) continue;
        ss_refuse(io, tmp.nclut > MAX_CLUTS, "actor palette %u: %u CLUTs, at most %u", i, tmp.nclut, MAX_CLUTS);
        for (u32 j = 0; j < n_rules; j++) {
            Rule *r = &rules[j];
            if (used[j] || r->map != tmp.map || r->entity != tmp.entity || r->hue != tmp.hue) continue;
            used[j] = 1;
            r->nclut = tmp.nclut;
            memcpy(r->clut, tmp.clut, sizeof r->clut);
            memcpy(r->orig, tmp.orig, sizeof r->orig);
            memcpy(r->done, tmp.done, sizeof r->done);
            r->delta = tmp.delta;
            r->have_delta = tmp.have_delta;
            r->gen = tmp.gen;
            if (!r->made && !(r->made = calloc(MADE_SLOTS, 3u * sizeof(u32))))
                rt_abort("actorpal: out of memory loading a state");
            memcpy(r->made, ss_made, sizeof ss_made);
            break;
        }
    }
    if (!io->load) return;
    for (u32 j = 0; j < n_rules; j++) { /* no saved slot for this rule: start empty, as at boot */
        Rule *r = &rules[j];
        if (used[j]) continue;
        r->nclut = 0;
        r->delta = 0;
        r->have_delta = 0;
        r->gen = 0;
        if (r->made) memset(r->made, 0, sizeof ss_made);
    }
}
