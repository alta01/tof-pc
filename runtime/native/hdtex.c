/* HD texture replacement: model index, key cache, worker threads (keys and PNG decoding), GPU texture cache, miss dump
 * (hdtex.h). r3.exe only. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hdkey.h"
#include "hdtex.h"

/* ---- the model: sorted (key, stem) from keys.json ---- */
enum { P_NONE, P_QUEUED, P_READY, P_FAILED };
typedef struct Pk {
    u64 key;
    char stem[72];   /* read by the workers; never changed after hdtex_open */
    int state;
    SDL_GPUTexture *tex;
    u32 k;           /* HD pixels per 1x texel */
    u64 last;        /* the consume counter of its last HD draw (LRU) */
    u64 bytes;
} Pk;

static SDL_GPUDevice *dev;
static int on, sync_load;
static char model[1024], dump[1024];
static Pk *pack;
static size_t npack;
static u64 budget, resident, peak;
static u64 fno; /* consumed frames */

/* ---- the key cache per (tpage, clut) ---- */
enum { E_PENDING, E_VALID, E_REFUSED };
typedef struct Ent {
    u32 tpage, clut;
    int state;
    int want;  /* drawn while pending this frame: compute its key at frame end */
    u32 kid;   /* E_PENDING: the key job in flight (0 = none); a result for another id is stale and dropped */
    int hd;    /* E_VALID: index in pack, or -1 (a miss) */
    int miss;  /* E_VALID and a miss with --hd-dump-misses: index in misses, else -1 */
} Ent;
#define ENT_MAX 4096
#define HASH_N 8192
static Ent ents[ENT_MAX];
static int nent;
static int hidx[HASH_N]; /* index + 1, 0 = empty */
static u32 next_kid = 1;
/* Key work per frame: synchronous (TOF_HD_SYNC) on the render thread, so bounded; on the workers, from one VRAM snapshot. */
#define KEYS_PER_FRAME_SYNC 16
#define KEYS_PER_FRAME 64
#define UPLOADS_PER_FRAME 1 /* 4 MB at k = 4 (copy and texture creation, about 2.5 ms on the render thread) */

/* ---- misses ---- */
typedef struct Miss { u64 key; u32 tpage, clut, first; unsigned long long draws; } Miss;
static Miss *misses;
static size_t nmiss, capmiss;

/* ---- counters ---- */
typedef struct Cnt { unsigned long long hit, written, pending, loading, miss, refused, failed; } Cnt;
static Cnt tot, fr;
static unsigned long long keys_done, loaded, evicted, load_fail, frames_hd;
static u64 t_keys, t_up, t_keys_max, t_up_max; /* render-thread time (performance counter ticks): keys, uploads; per-frame max */

/* ---- worker threads: J_LOAD decodes pack[idx]'s PNG; J_KEY keys ents[idx]'s page from a frame-end VRAM snapshot ---- */
#define NWORK 2
enum { J_LOAD, J_KEY };
typedef struct Snap { u16 *vram; int refs; } Snap;
typedef struct Job { int kind, idx; u32 kid, tpage, clut, frame; Snap *snap; } Job;
typedef struct Done {
    int kind, idx;
    u32 kid, frame;
    SDL_Surface *s; /* J_LOAD: RGBA32, or NULL (failed) */
    int refused;    /* J_KEY: hdkey_decode refused the page */
    u64 key;
    u8 *rgba;       /* J_KEY, a miss with --hd-dump-misses: the decoded page (malloc) */
} Done;
static SDL_Thread *workers[NWORK];
static SDL_Mutex *mu;
static SDL_Condition *cv;
static Job *jobs;
static size_t njobs, capjobs;
static Done *dones;
static size_t ndones, capdones;
static int quit;
static SDL_GPUTransferBuffer *up;
static u32 up_cap;

static int cmp_pk(const void *a, const void *b) {
    u64 x = ((const Pk *)a)->key, y = ((const Pk *)b)->key;
    return x < y ? -1 : x > y;
}

static int pack_find(u64 key) {
    size_t lo = 0, hi = npack;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (pack[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < npack && pack[lo].key == key ? (int)lo : -1;
}

static int is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int is_stem(char c) { return is_hex(c) || (c >= 'g' && c <= 'z') || (c >= 'G' && c <= 'Z') || c == '_' || c == '-' || c == '.'; }

/* keys.json (tools/upscale/keys.py): {"version": 1, "key": "fnv1a64-rgba256", "entries": {"<16 hex>": "<stem>", ...}}.
 * Every "<16 hex>": "<stem>" pair in the text is an entry; no general JSON parser. */
static int load_keys(const char *dir, char *err, size_t errn) {
    char path[1100];
    FILE *f;
    long n;
    char *t;
    size_t cap = 0;
    snprintf(path, sizeof path, "%s/keys.json", dir);
    if (!(f = fopen(path, "rb"))) {
        snprintf(err, errn, "cannot open %s (run: py -3.14 -m tools.upscale keys --model NAME)", path);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    t = (char *)malloc((size_t)n + 1);
    if (!t || fread(t, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(t);
        snprintf(err, errn, "cannot read %s", path);
        return -1;
    }
    fclose(f);
    t[n] = 0;
    if (!strstr(t, "\"fnv1a64-rgba256\"")) {
        free(t);
        snprintf(err, errn, "%s: not a fnv1a64-rgba256 key index", path);
        return -1;
    }
    for (char *p = t; (p = strchr(p, '"')) != NULL;) {
        char *q = p + 1, *s;
        int i = 0;
        while (i < 16 && is_hex(q[i])) i++;
        if (i != 16 || q[16] != '"') {
            p++;
            continue;
        }
        s = q + 17;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (*s != ':') {
            p = q + 17;
            continue;
        }
        s++;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (*s == '"') {
            char *e = s + 1;
            while (is_stem(*e)) e++;
            if (*e == '"' && e - s - 1 > 0 && e - s - 1 < 72) {
                if (npack == cap) {
                    Pk *np;
                    cap = cap ? cap * 2 : 1024;
                    np = (Pk *)realloc(pack, cap * sizeof *pack);
                    if (!np) {
                        free(t);
                        snprintf(err, errn, "out of memory");
                        return -1;
                    }
                    pack = np;
                }
                memset(&pack[npack], 0, sizeof *pack);
                pack[npack].key = strtoull(q, NULL, 16);
                memcpy(pack[npack].stem, s + 1, (size_t)(e - s - 1));
                npack++;
                p = e + 1;
                continue;
            }
        }
        p = q + 17;
    }
    free(t);
    qsort(pack, npack, sizeof *pack, cmp_pk);
    return 0;
}

/* ---- decode (any thread) ---- */
static SDL_Surface *decode(const Pk *p) {
    char path[1200];
    SDL_Surface *s, *c;
    snprintf(path, sizeof path, "%s/%s.png", model, p->stem);
    if (!(s = SDL_LoadPNG(path))) return NULL;
    c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(s);
    if (c && (c->w != c->h || c->w % 256 || c->w / 256 < 1 || c->w / 256 > 16)) {
        SDL_SetError("%s is %dx%d, not square with a side of 256 k (k = 1..16)", path, c->w, c->h);
        SDL_DestroySurface(c);
        return NULL;
    }
    return c;
}

/* with mu held */
static void snap_drop(Snap *s) {
    if (s && --s->refs <= 0) {
        free(s->vram);
        free(s);
    }
}

static void done_free(Done *d) {
    if (d->s) SDL_DestroySurface(d->s);
    free(d->rgba);
    d->s = NULL;
    d->rgba = NULL;
}

/* with mu held; 0 ok */
static int push_done(const Done *d) {
    if (ndones == capdones) {
        size_t nc = capdones ? capdones * 2 : 64;
        Done *nd = (Done *)realloc(dones, nc * sizeof *dones);
        if (!nd) return -1;
        dones = nd;
        capdones = nc;
    }
    dones[ndones++] = *d;
    return 0;
}

static int push_job(const Job *j) {
    if (njobs == capjobs) {
        size_t nc = capjobs ? capjobs * 2 : 64;
        Job *nj = (Job *)realloc(jobs, nc * sizeof *jobs);
        if (!nj) return -1;
        jobs = nj;
        capjobs = nc;
    }
    jobs[njobs++] = *j;
    return 0;
}

static int worker(void *arg) {
    (void)arg;
    SDL_LockMutex(mu);
    for (;;) {
        Job j;
        Done d;
        while (!quit && !njobs) SDL_WaitCondition(cv, mu);
        if (quit) break;
        j = jobs[--njobs];
        SDL_UnlockMutex(mu);
        memset(&d, 0, sizeof d);
        d.kind = j.kind;
        d.idx = j.idx;
        d.kid = j.kid;
        d.frame = j.frame;
        if (j.kind == J_LOAD) {
            if (!(d.s = decode(&pack[j.idx]))) fprintf(stderr, "hd: cannot load %s: %s\n", pack[j.idx].stem, SDL_GetError());
        } else {
            u8 *rgba = (u8 *)malloc(HDKEY_PAGE_BYTES);
            if (!rgba || hdkey_decode(j.snap->vram, j.tpage, j.clut, rgba)) d.refused = 1;
            else {
                d.key = hdkey_fnv(rgba);
                if (dump[0] && pack_find(d.key) < 0) { /* a miss to dump: the render thread writes it */
                    d.rgba = rgba;
                    rgba = NULL;
                }
            }
            free(rgba);
        }
        SDL_LockMutex(mu);
        if (j.kind == J_KEY) snap_drop(j.snap);
        if (push_done(&d)) done_free(&d); /* out of memory: a load stays queued, a key pending (never HD) */
    }
    SDL_UnlockMutex(mu);
    return 0;
}

/* ---- GPU upload (render thread) ---- */
static void release(Pk *p) {
    if (p->tex) SDL_ReleaseGPUTexture(dev, p->tex); /* SDL defers the destruction until the GPU is done with it */
    p->tex = NULL;
    resident -= p->bytes;
    p->bytes = 0;
}

static int upload(Pk *p, SDL_Surface *s) {
    SDL_GPUTextureCreateInfo ti;
    SDL_GPUCommandBuffer *cmd;
    SDL_GPUCopyPass *cp;
    SDL_GPUTextureTransferInfo src;
    SDL_GPUTextureRegion dst;
    u32 w = (u32)s->w, h = (u32)s->h, need = w * h * 4u;
    u8 *m;
    if (need > up_cap) {
        SDL_GPUTransferBufferCreateInfo bi;
        if (up) SDL_ReleaseGPUTransferBuffer(dev, up);
        SDL_zero(bi);
        bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        bi.size = need;
        up = SDL_CreateGPUTransferBuffer(dev, &bi);
        up_cap = up ? need : 0;
        if (!up) return -1;
    }
    SDL_zero(ti);
    ti.type = SDL_GPU_TEXTURETYPE_2D;
    ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    ti.usage = SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ;
    ti.width = w;
    ti.height = h;
    ti.layer_count_or_depth = 1;
    ti.num_levels = 1;
    if (!(p->tex = SDL_CreateGPUTexture(dev, &ti))) return -1;
    if (!(m = (u8 *)SDL_MapGPUTransferBuffer(dev, up, true))) return -1; /* cycled: no wait for an upload in flight */
    for (u32 y = 0; y < h; y++) memcpy(m + (size_t)y * w * 4u, (const u8 *)s->pixels + (size_t)y * (size_t)s->pitch, (size_t)w * 4u);
    SDL_UnmapGPUTransferBuffer(dev, up);
    if (!(cmd = SDL_AcquireGPUCommandBuffer(dev))) return -1;
    SDL_zero(src);
    SDL_zero(dst);
    src.transfer_buffer = up;
    src.pixels_per_row = w;
    src.rows_per_layer = h;
    dst.texture = p->tex;
    dst.w = w;
    dst.h = h;
    dst.d = 1;
    cp = SDL_BeginGPUCopyPass(cmd);
    SDL_UploadToGPUTexture(cp, &src, &dst, false);
    SDL_EndGPUCopyPass(cp);
    if (!SDL_SubmitGPUCommandBuffer(cmd)) return -1; /* one queue: it runs before the frame's draws, submitted later */
    p->k = w / 256u;
    p->bytes = need;
    resident += need;
    if (resident > peak) peak = resident;
    loaded++;
    return 0;
}

static void finish(Pk *p, SDL_Surface *s) {
    if (s && upload(p, s) == 0) p->state = P_READY;
    else {
        if (s) fprintf(stderr, "hd: cannot upload %s: %s\n", p->stem, SDL_GetError());
        if (p->tex) release(p);
        p->state = P_FAILED;
        load_fail++;
    }
    if (s) SDL_DestroySurface(s);
}

static void request(Pk *p) {
    Job j;
    if (sync_load) {
        finish(p, decode(p));
        if (p->state == P_FAILED) fprintf(stderr, "hd: cannot load %s: %s\n", p->stem, SDL_GetError());
        return;
    }
    memset(&j, 0, sizeof j);
    j.kind = J_LOAD;
    j.idx = (int)(p - pack);
    SDL_LockMutex(mu);
    if (push_job(&j) == 0) {
        p->state = P_QUEUED;
        SDL_SignalCondition(cv);
    } /* else stays P_NONE: asked again at the next draw */
    SDL_UnlockMutex(mu);
}

/* ---- the key cache ---- */
static u32 hslot(u32 tpage, u32 clut) { return ((tpage * 2654435761u) ^ (clut * 40503u)) & (HASH_N - 1); }

static void cache_clear(void) { /* key jobs in flight find no entry with their id and are dropped */
    nent = 0;
    memset(hidx, 0, sizeof hidx);
}

static Ent *ent_get(u32 tpage, u32 clut) {
    u32 h = hslot(tpage, clut);
    for (;; h = (h + 1) & (HASH_N - 1)) {
        int i = hidx[h];
        if (!i) break;
        if (ents[i - 1].tpage == tpage && ents[i - 1].clut == clut) return &ents[i - 1];
    }
    if (nent == ENT_MAX) { /* thousands of distinct pages: start over */
        cache_clear();
        h = hslot(tpage, clut);
    }
    memset(&ents[nent], 0, sizeof ents[nent]);
    ents[nent].tpage = tpage;
    ents[nent].clut = clut;
    ents[nent].state = E_PENDING;
    ents[nent].hd = ents[nent].miss = -1;
    hidx[h] = ++nent;
    return &ents[nent - 1];
}

/* rows: VRAM rect (x, y, w <= 1024, h) with x wrapping at 1024 (pages at x = 960 do), y inside VRAM */
static int rect_touched(const u64 *rows, u32 x, u32 y, u32 w, u32 h) {
    u64 m0 = 0, m1 = 0;
    u32 x1 = x + w - 1;
    if (x1 >= 1024u) { /* wraps: [x, 1023] and [0, x1 - 1024] */
        m0 = ~0ull << (x / 16u);
        m1 = (x1 - 1024u) / 16u >= 63u ? ~0ull : (2ull << ((x1 - 1024u) / 16u)) - 1ull;
    } else {
        u64 hi = x1 / 16u >= 63u ? ~0ull : (2ull << (x1 / 16u)) - 1ull;
        m0 = hi & (~0ull << (x / 16u));
    }
    m0 |= m1;
    for (u32 j = 0; j < h; j++)
        if (rows[(y + j) & 511u] & m0) return 1;
    return 0;
}

int hdtex_touched(const u64 *rows, u32 tpage, u32 clut) {
    u32 sel = (tpage >> 7) & 3u, px = (tpage & 0xFu) * 64u, py = ((tpage >> 4) & 1u) * 256u;
    u32 w = 256u; /* the page's width in VRAM pixels: 4-bit 64, 8-bit 128, 15-bit 256 */
    if (sel == 0) w = 64u;
    else if (sel == 1) w = 128u;
    if (rect_touched(rows, px, py, w, 256u)) return 1;
    if (sel < 2) {
        u32 cx = (clut & 0x3Fu) * 16u, cy = (clut >> 6) & 0x1FFu;
        if (rect_touched(rows, cx, cy, sel == 0 ? 16u : 256u, 1u)) return 1;
    }
    return 0;
}

int hdtex_draw(u32 tpage, u32 clut, int written_before, void **tex, u32 *k) {
    Ent *e;
    Pk *p;
    if (!on) return 0;
    e = ent_get(tpage, clut);
    if (written_before) {
        fr.written++;
        return 0;
    }
    if (e->state == E_PENDING) {
        e->want = 1;
        fr.pending++;
        return 0;
    }
    if (e->state == E_REFUSED) {
        fr.refused++;
        return 0;
    }
    if (e->hd < 0) {
        fr.miss++;
        if (e->miss >= 0) misses[e->miss].draws++;
        return 0;
    }
    p = &pack[e->hd];
    p->last = fno;
    if (p->state == P_NONE) request(p);
    if (p->state == P_READY) {
        *tex = p->tex;
        *k = p->k;
        fr.hit++;
        return 1;
    }
    if (p->state == P_FAILED) fr.failed++;
    else fr.loading++;
    return 0;
}

static void dump_miss(Ent *e, u64 key, const u8 *rgba, u32 frame) {
    char path[1100];
    SDL_Surface *s;
    for (size_t i = 0; i < nmiss; i++)
        if (misses[i].key == key) {
            e->miss = (int)i;
            return;
        }
    if (!rgba) return;
    if (nmiss == capmiss) {
        size_t nc = capmiss ? capmiss * 2 : 64;
        Miss *nm = (Miss *)realloc(misses, nc * sizeof *misses);
        if (!nm) return;
        misses = nm;
        capmiss = nc;
    }
    misses[nmiss].key = key;
    misses[nmiss].tpage = e->tpage;
    misses[nmiss].clut = e->clut;
    misses[nmiss].first = frame;
    misses[nmiss].draws = 0;
    e->miss = (int)nmiss++;
    snprintf(path, sizeof path, "%s/%016llx.png", dump, (unsigned long long)key);
    s = SDL_CreateSurfaceFrom(256, 256, SDL_PIXELFORMAT_RGBA32, (void *)rgba, 256 * 4);
    if (!s || !SDL_SavePNG(s, path)) fprintf(stderr, "hd: cannot write %s: %s\n", path, SDL_GetError());
    if (s) SDL_DestroySurface(s);
}

/* A computed key (frame: the frame whose end the page was read at). rgba: the decoded page when it may be dumped. */
static void set_key(Ent *e, int refused, u64 key, const u8 *rgba, u32 frame) {
    keys_done++;
    e->kid = 0;
    if (refused) {
        e->state = E_REFUSED;
        return;
    }
    e->state = E_VALID;
    e->hd = pack_find(key);
    e->miss = -1;
    if (e->hd < 0 && dump[0]) dump_miss(e, key, rgba, frame);
}

void hdtex_frame_begin(void) {
    static Done *got;
    static size_t capgot;
    size_t ngot = 0, nload = 0, keep = 0;
    u64 t0, dt;
    if (!on) return;
    fno++;
    memset(&fr, 0, sizeof fr);
    if (sync_load) return;
    SDL_LockMutex(mu); /* every finished key, and the oldest UPLOADS_PER_FRAME finished loads */
    if (capgot < ndones) {
        Done *ng = (Done *)realloc(got, ndones * sizeof *got);
        if (ng) {
            got = ng;
            capgot = ndones;
        }
    }
    for (size_t i = 0; i < ndones; i++) {
        int take = dones[i].kind == J_KEY || nload < UPLOADS_PER_FRAME;
        if (take && ngot < capgot) {
            nload += dones[i].kind == J_LOAD;
            got[ngot++] = dones[i];
        } else dones[keep++] = dones[i];
    }
    ndones = keep;
    SDL_UnlockMutex(mu);
    t0 = SDL_GetPerformanceCounter();
    for (size_t i = 0; i < ngot; i++) {
        Done *d = &got[i];
        if (d->kind == J_KEY) {
            if (d->idx < nent && ents[d->idx].kid == d->kid && ents[d->idx].state == E_PENDING)
                set_key(&ents[d->idx], d->refused, d->key, d->rgba, d->frame);
            free(d->rgba); /* a stale result (the page was written since, or the cache was cleared) is dropped */
        }
    }
    dt = SDL_GetPerformanceCounter() - t0;
    t_keys += dt;
    t0 = SDL_GetPerformanceCounter();
    for (size_t i = 0; i < ngot; i++)
        if (got[i].kind == J_LOAD) finish(&pack[got[i].idx], got[i].s);
    dt = SDL_GetPerformanceCounter() - t0;
    t_up += dt;
    if (dt > t_up_max) t_up_max = dt;
}

void hdtex_frame_end(const u64 *rows, const u16 *vram, u32 frame) {
    static u8 rgba[HDKEY_PAGE_BYTES];
    int want[KEYS_PER_FRAME], nwant = 0, cap = sync_load ? KEYS_PER_FRAME_SYNC : KEYS_PER_FRAME;
    u64 t0 = SDL_GetPerformanceCounter(), dt;
    if (!on) return;
    for (int i = 0; i < nent; i++) {
        Ent *e = &ents[i];
        int touched = hdtex_touched(rows, e->tpage, e->clut);
        if (e->state != E_PENDING) {
            if (touched) { /* the frame wrote the page or its CLUT: the cached key may be stale */
                e->state = E_PENDING;
                e->hd = e->miss = -1;
            }
        } else if (touched) e->kid = 0; /* a key in flight read older contents: drop it */
        else if (e->want && !e->kid && nwant < cap) { /* frame-end VRAM is what every draw of this frame saw */
            if (sync_load) {
                int refused = hdkey_decode(vram, e->tpage, e->clut, rgba) != 0;
                set_key(e, refused, refused ? 0 : hdkey_fnv(rgba), rgba, frame);
            } else want[nwant] = i;
            nwant++;
        }
        e->want = 0;
    }
    if (!sync_load && nwant) { /* one snapshot of VRAM for this frame's key jobs */
        Snap *sn = (Snap *)malloc(sizeof *sn);
        u16 *v = (u16 *)malloc(1024u * 512u * sizeof(u16));
        if (sn && v) {
            memcpy(v, vram, 1024u * 512u * sizeof(u16));
            sn->vram = v;
            sn->refs = 0;
            SDL_LockMutex(mu);
            for (int k = 0; k < nwant; k++) {
                Ent *e = &ents[want[k]];
                Job j;
                memset(&j, 0, sizeof j);
                j.kind = J_KEY;
                j.idx = want[k];
                if (!next_kid) next_kid = 1; /* 0 means none */
                j.kid = next_kid++;
                j.tpage = e->tpage;
                j.clut = e->clut;
                j.frame = frame;
                j.snap = sn;
                if (push_job(&j) == 0) {
                    e->kid = j.kid;
                    sn->refs++;
                }
            }
            if (!sn->refs) {
                free(v);
                free(sn);
            }
            SDL_BroadcastCondition(cv);
            SDL_UnlockMutex(mu);
        } else {
            free(sn);
            free(v);
        }
    }
    dt = SDL_GetPerformanceCounter() - t0;
    t_keys += dt;
    if (dt > t_keys_max) t_keys_max = dt;
    tot.hit += fr.hit;
    tot.written += fr.written;
    tot.pending += fr.pending;
    tot.loading += fr.loading;
    tot.miss += fr.miss;
    tot.refused += fr.refused;
    tot.failed += fr.failed;
    frames_hd += fr.hit != 0;
    while (resident > budget) { /* LRU: the least recently drawn texture not drawn this frame */
        Pk *old = NULL;
        for (size_t i = 0; i < npack; i++)
            if (pack[i].state == P_READY && pack[i].last < fno && (!old || pack[i].last < old->last)) old = &pack[i];
        if (!old) break; /* everything resident was drawn this frame: over budget until the next frame */
        release(old);
        old->state = P_NONE;
        evicted++;
    }
}

void hdtex_frame_abort(void) {
    if (!on) return;
    memset(&fr, 0, sizeof fr);
    cache_clear();
}

int hdtex_on(void) { return on; }

int hdtex_open(void *device, const char *model_dir, const char *dump_dir, char *err, size_t errn) {
    const char *b = getenv("TOF_HD_BUDGET_MB"), *sy = getenv("TOF_HD_SYNC");
    hdtex_close();
    if (!device) {
        snprintf(err, errn, "no GPU device");
        return -1;
    }
    if (strlen(model_dir) >= sizeof model || (dump_dir && strlen(dump_dir) >= sizeof dump)) {
        snprintf(err, errn, "path too long");
        return -1;
    }
    dev = (SDL_GPUDevice *)device;
    if (!SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                      SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ)) {
        snprintf(err, errn, "the device cannot read RGBA8 storage textures");
        dev = NULL;
        return -1;
    }
    strcpy(model, model_dir);
    dump[0] = 0;
    if (dump_dir) {
        strcpy(dump, dump_dir);
        SDL_CreateDirectory(dump);
    }
    if (load_keys(model, err, errn)) {
        hdtex_close();
        return -1;
    }
    budget = (u64)(b && atoi(b) > 0 ? atoi(b) : 1024) << 20;
    sync_load = sy && strcmp(sy, "0") && sy[0];
    if (sync_load) fprintf(stderr, "hd: TEST ONLY synchronous loading and keys (TOF_HD_SYNC)\n");
    else {
        quit = 0;
        if (!(mu = SDL_CreateMutex()) || !(cv = SDL_CreateCondition())) {
            snprintf(err, errn, "SDL_CreateMutex: %s", SDL_GetError());
            hdtex_close();
            return -1;
        }
        for (int i = 0; i < NWORK; i++)
            if (!(workers[i] = SDL_CreateThread(worker, "hdtex", NULL))) {
                snprintf(err, errn, "SDL_CreateThread: %s", SDL_GetError());
                hdtex_close();
                return -1;
            }
    }
    cache_clear();
    memset(&tot, 0, sizeof tot);
    memset(&fr, 0, sizeof fr);
    keys_done = loaded = evicted = load_fail = frames_hd = 0;
    t_keys = t_up = t_keys_max = t_up_max = 0;
    resident = peak = 0;
    fno = 0;
    on = 1;
    return 0;
}

static void write_misses(void) {
    char path[1100];
    FILE *f;
    if (!dump[0] || !on) return;
    snprintf(path, sizeof path, "%s/misses.txt", dump);
    if (!(f = fopen(path, "wb"))) {
        fprintf(stderr, "hd: cannot write %s\n", path);
        return;
    }
    fprintf(f, "# key tpage clut first_frame draws (r3 --hd-dump-misses; ingest: py -3.14 -m tools.upscale collect --misses DIR)\n");
    for (size_t i = 0; i < nmiss; i++)
        fprintf(f, "%016llx %04x %04x %u %llu\n", (unsigned long long)misses[i].key, misses[i].tpage, misses[i].clut,
                misses[i].first, misses[i].draws);
    fclose(f);
}

void hdtex_close(void) {
    write_misses();
    if (mu) {
        SDL_LockMutex(mu);
        quit = 1;
        SDL_BroadcastCondition(cv);
        SDL_UnlockMutex(mu);
    }
    for (int i = 0; i < NWORK; i++)
        if (workers[i]) SDL_WaitThread(workers[i], NULL);
    memset(workers, 0, sizeof workers);
    for (size_t i = 0; i < njobs; i++)
        if (jobs[i].kind == J_KEY) snap_drop(jobs[i].snap); /* the threads are gone: no lock needed */
    for (size_t i = 0; i < ndones; i++) done_free(&dones[i]);
    if (dev) {
        for (size_t i = 0; i < npack; i++)
            if (pack[i].tex) SDL_ReleaseGPUTexture(dev, pack[i].tex);
        if (up) SDL_ReleaseGPUTransferBuffer(dev, up);
    }
    if (cv) SDL_DestroyCondition(cv);
    if (mu) SDL_DestroyMutex(mu);
    free(pack);
    free(jobs);
    free(dones);
    free(misses);
    pack = NULL;
    jobs = NULL;
    dones = NULL;
    misses = NULL;
    npack = njobs = capjobs = ndones = capdones = nmiss = capmiss = 0;
    mu = NULL;
    cv = NULL;
    up = NULL;
    up_cap = 0;
    dev = NULL;
    on = 0;
    cache_clear();
}

void hdtex_report(FILE *fo) {
    double f = (double)SDL_GetPerformanceFrequency() / 1e3; /* ticks per ms */
    if (!on) return;
    fprintf(fo, "hd: %zu keys, %llu frames with HD; draws hd %llu, written-this-frame %llu, key pending %llu, loading %llu, "
               "miss %llu, refused %llu, failed %llu; keys computed %llu; loaded %llu, evicted %llu, load failures %llu, "
               "peak %.1f MB (budget %llu MB); misses dumped %zu; render thread ms: keys %.1f (frame max %.1f), uploads %.1f "
               "(frame max %.1f)\n",
            npack, frames_hd, tot.hit, tot.written, tot.pending, tot.loading, tot.miss, tot.refused, tot.failed, keys_done,
            loaded, evicted, load_fail, (double)peak / 1048576.0, (unsigned long long)(budget >> 20), nmiss,
            (double)t_keys / f, (double)t_keys_max / f, (double)t_up / f, (double)t_up_max / f);
}
