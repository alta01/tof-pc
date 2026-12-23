/* HD texture keys and the hit-rate census (plan 007 items 3.1, 3.2). See hdkey.h. */
#include "hdkey.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FNV_OFFSET 14695981039346656037ull /* same as gp0.c */
#define FNV_PRIME 1099511628211ull

static u16 word(const u16 *vram, u32 x, u32 y) { return vram[(y % 512u) * 1024u + x % 1024u]; }

/* The colour expansion and alpha must equal tools/vram_texture.decode: 5 bits -> (c << 3) | (c >> 2), alpha 0 for the
 * word 0x0000 and 255 otherwise; texture addressing wraps at the VRAM edges. */
int hdkey_decode(const u16 *vram, u32 tpage, u32 clut, u8 *rgba) {
    u32 sel = (tpage >> 7) & 3u, depth = 16u; /* 0: 4-bit, 1: 8-bit, 2 and 3: 15-bit (as tools/rip/build.py) */
    if (sel == 0) depth = 4u;
    else if (sel == 1) depth = 8u;
    u32 px = (tpage & 0xFu) * 64u, py = ((tpage >> 4) & 1u) * 256u;
    u32 cx = (clut & 0x3Fu) * 16u, cy = (clut >> 6) & 0x1FFu;
    if (depth != 16 && cx + (1u << depth) > 1024u) return -1;
    for (u32 v = 0; v < 256; v++) {
        for (u32 u = 0; u < 256; u++) {
            u16 color;
            if (depth < 16) {
                u32 per = 16u / depth;
                u16 packed = word(vram, px + u / per, py + v);
                u32 index = (packed >> ((u % per) * depth)) & ((1u << depth) - 1u);
                color = word(vram, cx + index, cy);
            } else {
                color = word(vram, px + u, py + v);
            }
            u8 *o = rgba + ((size_t)v * 256 + u) * 4;
            for (int k = 0; k < 3; k++) {
                u32 c = (color >> (5 * k)) & 31u;
                o[k] = (u8)((c << 3) | (c >> 2));
            }
            o[3] = color == 0 ? 0 : 255;
        }
    }
    return 0;
}

u64 hdkey_fnv(const u8 *rgba) {
    u64 h = FNV_OFFSET;
    for (size_t i = 0; i < (size_t)HDKEY_PAGE_BYTES; i++) h = (h ^ rgba[i]) * FNV_PRIME;
    return h;
}

int hdkey_page(const u16 *vram, u32 tpage, u32 clut, u64 *key) {
    static u8 buf[HDKEY_PAGE_BYTES];
    if (hdkey_decode(vram, tpage, clut, buf)) return -1;
    *key = hdkey_fnv(buf);
    return 0;
}

u32 hdkey_tpage(u32 page_x, u32 page_y, u32 depth) { return (page_x / 64u) | ((page_y / 256u) << 4) | (depth << 7); }
u32 hdkey_clut(u32 clut_x, u32 clut_y) { return (clut_x / 16u) | (clut_y << 6); }

#ifndef HDKEY_NO_CENSUS
/* ---- census ----
 * Per presented frame: every textured GC_POLY / GC_RECT of the frame's log names a page by (tpage, clut) from its
 * RTex. The key is computed once per (tpage, clut) per frame on gpu_vram at frame END, not at draw time: a page that
 * was uploaded or overwritten after the draw within the same frame is keyed by its final contents. An approximation. */
typedef struct Seen { u32 tpage, clut; u64 key; int refused, hit; unsigned long long draws; } Seen;
typedef struct Miss { u32 tpage, clut; unsigned long long draws; } Miss;

static FILE *cf;
static u64 *keys; /* sorted */
static size_t nkeys;
static unsigned long long frames, tot_pages, tot_hit, tot_draws, tot_drawhit;
static Miss *miss; /* distinct (tpage, clut) that missed or were refused, all frames */
static size_t nmiss, capmiss;
typedef struct Dp { u32 tpage, clut; } Dp;
static Dp *distinct; /* every distinct (tpage, clut) seen, with hit flag */
static unsigned char *distinct_hit;
static size_t ndistinct, capdistinct;
static Seen *fr;
static size_t nfr, capfr;

static int cmp64(const void *a, const void *b) {
    u64 x = *(const u64 *)a, y = *(const u64 *)b;
    return x < y ? -1 : x > y;
}

int hdkey_census_open(const char *out_path, const char *model_dir, char *err, size_t errn) {
    char kp[1100], line[128];
    FILE *k;
    size_t cap = 0;
    snprintf(kp, sizeof kp, "%s/keys.txt", model_dir);
    if (!(k = fopen(kp, "rb"))) {
        snprintf(err, errn, "cannot open %s (run: py -3.14 -m tools.upscale keys --model NAME)", kp);
        return -1;
    }
    /* keys.txt, written by tools.upscale keys beside keys.json: one 16-hex-digit key per line ('#' lines ignored) */
    while (fgets(line, sizeof line, k)) {
        char *end;
        u64 v;
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        v = strtoull(line, &end, 16);
        if (end - line != 16) {
            snprintf(err, errn, "%s: bad line %.40s", kp, line);
            fclose(k);
            return -1;
        }
        if (nkeys == cap) {
            cap = cap ? cap * 2 : 2048;
            keys = (u64 *)realloc(keys, cap * sizeof *keys);
            if (!keys) { snprintf(err, errn, "out of memory"); fclose(k); return -1; }
        }
        keys[nkeys++] = v;
    }
    fclose(k);
    qsort(keys, nkeys, sizeof *keys, cmp64);
    if (!(cf = fopen(out_path, "wb"))) {
        snprintf(err, errn, "cannot write %s", out_path);
        return -1;
    }
    return 0;
}

static int has_key(u64 key) { return bsearch(&key, keys, nkeys, sizeof *keys, cmp64) != NULL; }

static void note_distinct(u32 tpage, u32 clut, int hit) {
    for (size_t i = 0; i < ndistinct; i++)
        if (distinct[i].tpage == tpage && distinct[i].clut == clut) {
            if (hit) distinct_hit[i] = 1;
            return;
        }
    if (ndistinct == capdistinct) {
        capdistinct = capdistinct ? capdistinct * 2 : 256;
        distinct = (Dp *)realloc(distinct, capdistinct * sizeof *distinct);
        distinct_hit = (unsigned char *)realloc(distinct_hit, capdistinct);
        if (!distinct || !distinct_hit) { fprintf(stderr, "hdkey census: out of memory\n"); exit(1); }
    }
    distinct[ndistinct].tpage = tpage;
    distinct[ndistinct].clut = clut;
    distinct_hit[ndistinct++] = (unsigned char)hit;
}

static void note_miss(u32 tpage, u32 clut, unsigned long long draws) {
    for (size_t i = 0; i < nmiss; i++)
        if (miss[i].tpage == tpage && miss[i].clut == clut) { miss[i].draws += draws; return; }
    if (nmiss == capmiss) {
        capmiss = capmiss ? capmiss * 2 : 256;
        miss = (Miss *)realloc(miss, capmiss * sizeof *miss);
        if (!miss) { fprintf(stderr, "hdkey census: out of memory\n"); exit(1); }
    }
    miss[nmiss].tpage = tpage;
    miss[nmiss].clut = clut;
    miss[nmiss++].draws = draws;
}

void hdkey_census_frame(const GcFrame *f, const u16 *vram, u32 frame) {
    unsigned long long draws = 0, drawhit = 0, pages = 0, hit = 0;
    if (!cf) return;
    nfr = 0;
    if (f) {
        for (u32 i = 0; i < f->n; i++) {
            const GcCmd *c = &f->cmd[i];
            u32 tp, cl;
            size_t j;
            if ((c->kind != GC_POLY && c->kind != GC_RECT) || !(c->flags & R_TEX)) continue;
            tp = hdkey_tpage(c->tex.page_x, c->tex.page_y, c->tex.depth);
            cl = c->tex.depth == 2 ? 0 : hdkey_clut(c->tex.clut_x, c->tex.clut_y); /* a 15-bit page has no CLUT */
            for (j = 0; j < nfr; j++)
                if (fr[j].tpage == tp && fr[j].clut == cl) break;
            if (j == nfr) {
                u64 key = 0;
                if (nfr == capfr) {
                    capfr = capfr ? capfr * 2 : 64;
                    fr = (Seen *)realloc(fr, capfr * sizeof *fr);
                    if (!fr) { fprintf(stderr, "hdkey census: out of memory\n"); exit(1); }
                }
                fr[j].tpage = tp;
                fr[j].clut = cl;
                fr[j].draws = 0;
                fr[j].refused = hdkey_page(vram, tp, cl, &key) != 0;
                fr[j].key = key;
                fr[j].hit = !fr[j].refused && has_key(key);
                nfr++;
            }
            fr[j].draws++;
        }
    }
    for (size_t j = 0; j < nfr; j++) {
        pages++;
        draws += fr[j].draws;
        if (fr[j].hit) { hit++; drawhit += fr[j].draws; }
        else note_miss(fr[j].tpage, fr[j].clut, fr[j].draws);
        note_distinct(fr[j].tpage, fr[j].clut, fr[j].hit);
    }
    fprintf(cf, "frame %u pages %llu hit %llu draws %llu drawhit %llu\n", frame, pages, hit, draws, drawhit);
    frames++;
    tot_pages += pages;
    tot_hit += hit;
    tot_draws += draws;
    tot_drawhit += drawhit;
}

static int by_draws(const void *a, const void *b) {
    const Miss *x = (const Miss *)a, *y = (const Miss *)b;
    if (x->draws != y->draws) return x->draws < y->draws ? 1 : -1;
    if (x->tpage != y->tpage) return x->tpage < y->tpage ? -1 : 1;
    return x->clut < y->clut ? -1 : x->clut > y->clut;
}

void hdkey_census_close(void) {
    size_t dh = 0, n;
    char line[160];
    if (!cf) return;
    for (size_t i = 0; i < ndistinct; i++) dh += distinct_hit[i];
    snprintf(line, sizeof line, "hd census: %llu frames, page-hit %.1f%%, draw-hit %.1f%%, distinct pages %zu, distinct hit %zu\n",
             frames, tot_pages ? 100.0 * (double)tot_hit / (double)tot_pages : 0.0,
             tot_draws ? 100.0 * (double)tot_drawhit / (double)tot_draws : 0.0, ndistinct, dh);
    fputs(line, cf);
    fputs(line, stderr);
    qsort(miss, nmiss, sizeof *miss, by_draws);
    n = nmiss < 20 ? nmiss : 20;
    fprintf(cf, "hd census: %zu most-drawn misses (tpage clut draws)\n", n);
    fprintf(stderr, "hd census: %zu most-drawn misses (tpage clut draws)\n", n);
    for (size_t i = 0; i < n; i++) {
        fprintf(cf, "miss tpage %04x clut %04x draws %llu\n", miss[i].tpage, miss[i].clut, miss[i].draws);
        fprintf(stderr, "miss tpage %04x clut %04x draws %llu\n", miss[i].tpage, miss[i].clut, miss[i].draws);
    }
    fclose(cf);
    cf = NULL;
}
#endif
