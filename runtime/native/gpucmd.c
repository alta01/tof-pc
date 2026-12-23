/* GPU command recorder (gpucmd.h). Two per-frame logs: `cur` is being recorded, `last` is the one gpucmd_frame_end
 * closed most recently; frame_end swaps them, so the consumer can read `last` while the game records the next frame.
 * Buffers grow by doubling; a frame that would pass GPUCMD_CAP_BYTES stops recording and is flagged. No rt_abort
 * here: an allocation failure is treated as the cap. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpucmd.h"
#include "pgxp.h"

typedef struct Log {
    GcCmd *cmd;
    u32 n, ncap;
    RVert *vert;
    u32 nv, vcap;
    float *vxy;         /* 3 floats per vertex, grown with vert while pgxp_on */
    u32 xcap;
    u16 *pix;
    size_t np, pcap;
    int overflow;
    GcFrame view;
} Log;

int gpucmd_active;
static int snapshots;
static int fault_drop_fill, fault_drop_poly;
static Log logs[2];
static int cur_i;       /* logs[cur_i] records, logs[cur_i ^ 1] is `last` */
static int have_last;
static GcStats stats;
static u32 pgxp_polys;  /* polygons recorded with pgxp_on since the epoch last advanced */

static size_t log_bytes(const Log *l) {
    return (size_t)l->n * sizeof(GcCmd) + (size_t)l->nv * (sizeof(RVert) + (pgxp_on ? 3 * sizeof(float) : 0)) +
           l->np * sizeof(u16);
}

static void log_clear(Log *l) {
    l->n = l->nv = 0;
    l->np = 0;
    l->overflow = 0;
}

/* Make room for need elements of elem bytes in *p (capacity *cap); 0 on failure (the log is then flagged). */
static int grow(Log *l, void **p, size_t *cap, size_t need, size_t elem) {
    size_t ncap;
    void *np;
    if (need <= *cap) return 1;
    ncap = *cap ? *cap : 256;
    while (ncap < need) ncap *= 2;
    np = realloc(*p, ncap * elem);
    if (!np) {
        l->overflow = 1;
        return 0;
    }
    *p = np;
    *cap = ncap;
    return 1;
}

/* Reserve one command plus nvert vertices and npix pixels; returns the new command (zeroed, state copied) or NULL
 * (the log is then flagged overflow and records nothing more this frame). The cap counts used bytes, not capacity. */
static GcCmd *reserve(GcKind kind, u32 nvert, size_t npix) {
    Log *l = &logs[cur_i];
    GcCmd *c;
    size_t cap;
    void *p;
    size_t add = sizeof(GcCmd) + (size_t)nvert * sizeof(RVert) + npix * sizeof(u16);
    if (l->overflow) return NULL;
    if (log_bytes(l) + add > GPUCMD_CAP_BYTES) {
        l->overflow = 1;
        return NULL;
    }
    cap = l->ncap;
    p = l->cmd;
    if (!grow(l, &p, &cap, (size_t)l->n + 1, sizeof(GcCmd))) return NULL;
    l->cmd = (GcCmd *)p;
    l->ncap = (u32)cap;
    if (nvert) {
        cap = l->vcap;
        p = l->vert;
        if (!grow(l, &p, &cap, (size_t)l->nv + nvert, sizeof(RVert))) return NULL;
        l->vert = (RVert *)p;
        l->vcap = (u32)cap;
        if (pgxp_on) {
            cap = l->xcap;
            p = l->vxy;
            if (!grow(l, &p, &cap, ((size_t)l->nv + nvert) * 3, sizeof(float))) return NULL;
            l->vxy = (float *)p;
            l->xcap = (u32)cap;
        }
    }
    if (npix) {
        cap = l->pcap;
        p = l->pix;
        if (!grow(l, &p, &cap, l->np + npix, sizeof(u16))) return NULL;
        l->pix = (u16 *)p;
        l->pcap = cap;
    }
    c = &l->cmd[l->n++];
    memset(c, 0, sizeof *c);
    c->kind = kind;
    c->st = gpu_state;
    c->hud = gp0_hud && gpu_state.clip_x1 - gpu_state.clip_x0 + 1 == gpu_display.w; /* not a picture made for a texture */
    c->hud_x = (gpu_state.clip_x0 + gpu_state.clip_x1 + 1) / 2;
    c->vert_off = l->nv;
    c->nvert = nvert;
    l->nv += nvert;
    c->pix_off = (u32)l->np;
    c->npix = (u32)npix;
    l->np += npix;
    return c;
}

void gpucmd_enable(int on) {
    if (on) {
        const char *f = getenv("TOF_GPUCMD_FAULT");
        fault_drop_fill = fault_drop_poly = 0;
        if (f && f[0]) {
            if (!strcmp(f, "drop-fill")) {
                fault_drop_fill = 1;
                fprintf(stderr, "gpucmd: TEST ONLY fault drop-fill (GC_FILL records are skipped)\n");
            } else if (!strcmp(f, "drop-poly")) {
                fault_drop_poly = 1;
                fprintf(stderr, "gpucmd: TEST ONLY fault drop-poly (GC_POLY records are skipped)\n");
            } else {
                fprintf(stderr, "gpucmd: TOF_GPUCMD_FAULT=%s is not a known fault (drop-fill, drop-poly)\n", f);
                exit(2);
            }
        }
        memset(&stats, 0, sizeof stats);
        log_clear(&logs[0]);
        log_clear(&logs[1]);
        cur_i = 0;
        have_last = 0;
    }
    gpucmd_active = on ? 1 : 0;
}

int gpucmd_on(void) { return gpucmd_active; }

void gpucmd_resync_snapshots(int on) { snapshots = on ? 1 : 0; }

/* One letter follows another in a string: on the same line, touching it on the left (text is sent right to left) or on
 * the right (damage digits, one pixel apart). */
static int next_letter(const RVert *a, const RVert *b) {
    return a[0].y == b[0].y && (b[1].x == a[0].x || b[0].x == a[1].x || b[0].x == a[1].x + 1);
}

/* 16:9: gives the flat interface quads the left edge of their string (GcCmd.hud_x). */
static void hud_strings(Log *l) {
    for (u32 i = 0, j; i < l->n; i = j) {
        const RVert *prev;
        s32 left;
        j = i + 1;
        if (l->cmd[i].kind != GC_POLY || !l->cmd[i].hud) continue;
        prev = &l->vert[l->cmd[i].vert_off];
        left = prev[0].x;
        for (; j < l->n && l->cmd[j].kind == GC_POLY && l->cmd[j].hud; j++) {
            const RVert *v = &l->vert[l->cmd[j].vert_off];
            if (!next_letter(prev, v)) break;
            if (v[0].x < left) left = v[0].x;
            prev = v;
        }
        for (u32 k = i; k < j; k++) l->cmd[k].hud_x = left;
    }
}

void gpucmd_frame_end(u32 frame) {
    Log *l = &logs[cur_i];
    if (pgxp_on && pgxp_polys) { /* the epoch counts frames that drew polygons, not VSyncs (pgxp.h, steadiness) */
        pgxp_frame();
        pgxp_polys = 0;
    }
    if (!gpucmd_active) return;
    if (rt_wide) hud_strings(l);
    l->view.cmd = l->cmd;
    l->view.n = l->n;
    l->view.vert = l->vert;
    l->view.vxy = l->vxy;
    l->view.pix = l->pix;
    l->view.overflow = l->overflow;
    l->view.frame = frame;
    stats.frames++;
    stats.cmds += l->n;
    if (l->overflow) stats.overflows++;
    for (u32 i = 0; i < l->n; i++) {
        stats.kind[l->cmd[i].kind]++;
        if (l->cmd[i].kind == GC_RESYNC) stats.resyncs++;
    }
    have_last = 1;
    cur_i ^= 1;
    log_clear(&logs[cur_i]);
}

const GcFrame *gpucmd_last(void) { return have_last ? &logs[cur_i ^ 1].view : NULL; }

GcStats gpucmd_stats(void) { return stats; }

/* ---- record hooks ---- */
void gpucmd_rec_fill(s32 x, s32 y, s32 w, s32 h, u32 rgb) {
    GcCmd *c;
    if (fault_drop_fill) return;
    if (!(c = reserve(GC_FILL, 0, 0))) return;
    c->x = x; c->y = y; c->w = w; c->h = h; c->rgb = rgb;
}

void gpucmd_rec_poly(const RVert *v, int n, u32 flags, const RTex *t) {
    GcCmd *c;
    if (fault_drop_poly) return;
    c = reserve(GC_POLY, (u32)n, 0);
    if (!c) return;
    memcpy(&logs[cur_i].vert[c->vert_off], v, (size_t)n * sizeof(RVert));
    c->flags = flags;
    c->tex = *t;
    if (pgxp_on) { /* per vertex: a value gets the same position in every polygon that carries it, so no seams (pgxp.h) */
        float *o = &logs[cur_i].vxy[3u * c->vert_off], tw[3];
        u32 keys[4];
        int hits = 0, depths = 0;
        pgxp_polys++;
        for (int i = 0; i < n; i++) {
            u32 key = ((u32)(v[i].y - c->st.off_y) << 16) | ((u32)(v[i].x - c->st.off_x) & 0xFFFFu);
            keys[i] = key;
            if (pgxp_lookup(key, &o[3 * i], &o[3 * i + 1], &o[3 * i + 2])) {
                o[3 * i] += (float)c->st.off_x;
                o[3 * i + 1] += (float)c->st.off_y;
                hits++;
            } else { /* the integer vertex, exactly; o[3 * i + 2] keeps the depth the lookup gave (0: none) */
                o[3 * i] = (float)v[i].x;
                o[3 * i + 1] = (float)v[i].y;
                if (o[3 * i + 2] > 0.0f) depths++;
            }
            if (pgxp_audit_on()) /* before the offset: two buffers drawn at different offsets are not a seam */
                pgxp_audit_use(key, o[3 * i] - (float)c->st.off_x, o[3 * i + 1] - (float)c->st.off_y);
        }
        for (int t = 0; t + 3 <= n; t++) /* a value that vertices at different depths share: this face's own depth */
            if (!(o[3 * t + 2] > 0.0f && o[3 * t + 5] > 0.0f && o[3 * t + 8] > 0.0f) && pgxp_lookup_tri(&keys[t], tw))
                for (int k = 0; k < 3; k++)
                    if (!(o[3 * (t + k) + 2] > 0.0f)) {
                        o[3 * (t + k) + 2] = tw[k];
                        depths++;
                    }
        c->pgxp = hits > 0;
        if (depths) c->pgxp = 1; /* integer positions with a known depth: perspective-correct UVs still apply */
        if (c->hud) { /* menu panels are projected, their small text is not; one corner may match a projected point by chance */
            c->pgxp = 2 * (hits + depths) > n;
            c->hud = !c->pgxp;
        }
    }
}

void gpucmd_rec_line(const RVert *v, int n, u32 flags, const RTex *t) {
    GcCmd *c = reserve(GC_LINE, (u32)n, 0);
    if (!c) return;
    memcpy(&logs[cur_i].vert[c->vert_off], v, (size_t)n * sizeof(RVert));
    c->flags = flags;
    c->tex = *t;
}

void gpucmd_rec_rect(const RVert *v, s32 w, s32 h, u32 flags, const RTex *t) {
    GcCmd *c = reserve(GC_RECT, 1, 0);
    if (!c) return;
    logs[cur_i].vert[c->vert_off] = *v;
    c->w = w;
    c->h = h;
    c->flags = flags;
    c->tex = *t;
}

void gpucmd_rec_copy(s32 sx, s32 sy, s32 dx, s32 dy, s32 w, s32 h) {
    GcCmd *c = reserve(GC_COPY, 0, 0);
    if (!c) return;
    c->x = sx; c->y = sy; c->dx = dx; c->dy = dy; c->w = w; c->h = h;
}

void gpucmd_rec_upload(s32 x, s32 y, s32 w, s32 h, const u16 *px) {
    size_t n = (size_t)w * (size_t)h;
    GcCmd *c = reserve(GC_UPLOAD, 0, n);
    if (!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h;
    memcpy(&logs[cur_i].pix[c->pix_off], px, n * sizeof(u16));
}

void gpucmd_rec_raw_fill(s32 x, s32 y, s32 w, s32 h, u16 px) {
    GcCmd *c = reserve(GC_RAW_FILL, 0, 0);
    if (!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h; c->rgb = px;
}

void gpucmd_rec_raw_upload(s32 x, s32 y, s32 w, s32 h, u32 src) {
    size_t n = (size_t)w * (size_t)h;
    GcCmd *c = reserve(GC_RAW_UPLOAD, 0, n);
    u16 *d;
    if (!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h;
    d = &logs[cur_i].pix[c->pix_off];
    for (size_t i = 0; i < n; i++) d[i] = mem_r16(src + 2u * (u32)i);
}

void gpucmd_rec_raw_move(s32 x, s32 y, s32 w, s32 h, s32 dx, s32 dy) {
    GcCmd *c = reserve(GC_RAW_MOVE, 0, 0);
    if (!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h; c->dx = dx; c->dy = dy;
}

void gpucmd_rec_resync(void) {
    if (pgxp_on) pgxp_clear(); /* a save-state load: the old projections belong to another scene */
    GcCmd *c = reserve(GC_RESYNC, 0, snapshots ? GPU_VRAM_W * GPU_VRAM_H : 0);
    if (!c) return;
    if (snapshots) memcpy(&logs[cur_i].pix[c->pix_off], gpu_vram, sizeof gpu_vram);
}

/* ---- replay ---- */
/* VRAM index of pixel (x + i, y + j), wrapping at the VRAM edges (gpu.c vidx). */
static u32 vidx(s32 x, s32 y, s32 i, s32 j) {
    return (((u32)(y + j)) & (GPU_VRAM_H - 1)) * GPU_VRAM_W + (((u32)(x + i)) & (GPU_VRAM_W - 1));
}

void gpucmd_replay(const GcFrame *f) {
    static u16 tmp[GPU_VRAM_W * GPU_VRAM_H];
    for (u32 k = 0; k < f->n; k++) {
        const GcCmd *c = &f->cmd[k];
        gpu_state = c->st;
        switch (c->kind) {
        case GC_FILL: raster_fill(c->x, c->y, c->w, c->h, c->rgb); break;
        case GC_POLY: raster_poly(&f->vert[c->vert_off], (int)c->nvert, c->flags, &c->tex); break;
        case GC_LINE: raster_line(&f->vert[c->vert_off], (int)c->nvert, c->flags, &c->tex); break;
        case GC_RECT: raster_rect(&f->vert[c->vert_off], c->w, c->h, c->flags, &c->tex); break;
        case GC_COPY: raster_copy(c->x, c->y, c->dx, c->dy, c->w, c->h); break;
        case GC_UPLOAD: raster_upload(c->x, c->y, c->w, c->h, &f->pix[c->pix_off]); break;
        case GC_RAW_FILL:
            for (s32 j = 0; j < c->h; j++)
                for (s32 i = 0; i < c->w; i++) gpu_vram[vidx(c->x, c->y, i, j)] = (u16)c->rgb;
            break;
        case GC_RAW_UPLOAD:
            for (s32 j = 0; j < c->h; j++)
                for (s32 i = 0; i < c->w; i++) gpu_vram[vidx(c->x, c->y, i, j)] = f->pix[c->pix_off + (u32)(j * c->w + i)];
            break;
        case GC_RAW_MOVE:
            for (s32 j = 0; j < c->h; j++)
                for (s32 i = 0; i < c->w; i++) tmp[j * c->w + i] = gpu_vram[vidx(c->x, c->y, i, j)];
            for (s32 j = 0; j < c->h; j++)
                for (s32 i = 0; i < c->w; i++) gpu_vram[vidx(c->dx, c->dy, i, j)] = tmp[j * c->w + i];
            break;
        case GC_RESYNC:
            if (c->npix == GPU_VRAM_W * GPU_VRAM_H) memcpy(gpu_vram, &f->pix[c->pix_off], sizeof gpu_vram);
            break;
        }
    }
}
