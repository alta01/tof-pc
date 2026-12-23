/* Display-only PGXP: the shadow table of sub-pixel vertex positions (pgxp.h). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgxp.h"

/* Set-associative: PGXP_SETS sets of PGXP_WAYS entries. A store never evicts an entry of the current epoch while the
 * set still holds an empty, stale or previous-epoch one (stats.evicted counts the rest). The first table was
 * direct-mapped (16384 slots), so any two values on one slot evicted each other; which values collided changed from frame
 * to frame, and a triangle that lost one vertex's depth fell back to affine UVs for that frame: textures swung between
 * the two mappings (playtest 2026-12-16: "textures warp back-and-forth"). */
#define PGXP_SET_BITS 12
#define PGXP_SETS (1u << PGXP_SET_BITS)
#define PGXP_WAYS 8u

typedef struct Entry {
    u32 key, epoch;               /* epoch 0 = empty */
    u32 ambiguous;                /* stored twice this epoch with different positions: position lookups miss */
    float x, y, w;                /* w stays usable on an ambiguous entry while every store agreed on it (DEPTH_TOL) */
} Entry;

/* Two vertices on one whole pixel whose depths differ by at most w / DEPTH_TOL keep that depth for perspective UVs: the
 * position must miss (seams), but a dense mesh (a face, a hand) would otherwise flip its triangles to affine. */
#define DEPTH_TOL 64.0f

/* The depths of three vertices projected one after another (pgxp_lookup_tri), in the same kind of table. */
typedef struct Tri3 {
    u32 key[3], epoch;            /* epoch 0 = empty */
    float w[3];                   /* w[0] = 0: stored twice this epoch with different depths */
} Tri3;
static Tri3 tris[PGXP_SETS * PGXP_WAYS];
static u32 last_key[3];           /* the last three projections, oldest first; depth 0: refused */
static float last_w[3];

int pgxp_on;
static Entry table[PGXP_SETS * PGXP_WAYS];
static u32 epoch = 1;
static int fault_floor, fault_drop, fault_seam;
static int persp = 1;          /* perspective-correct UVs (stage B); TOF_PGXP_NOPERSP=1 turns them off (TEST ONLY) */
static unsigned fault_seam_n;

/* TEST ONLY audit (TOF_PGXP_AUDIT=1): the position each vertex value was drawn at this epoch; a second use at another
 * position is a seam (stats.conflicts). Direct-mapped and larger than the table: a collision forgets, so it can
 * undercount, never invent one. */
#define AUDIT_BITS 16
typedef struct Use {
    u32 key, epoch;
    float x, y;
} Use;
static Use *audit;
static PgxpStats stats;

static Entry *set_of(u32 key) { return &table[((key * 0x9E3779B1u) >> (32 - PGXP_SET_BITS)) * PGXP_WAYS]; }

/* The entry for key in its set (any epoch), or NULL. */
static Entry *find(u32 key) {
    Entry *s = set_of(key);
    for (u32 i = 0; i < PGXP_WAYS; i++)
        if (s[i].epoch && s[i].key == key) return &s[i];
    return NULL;
}

/* Where a new key goes: an empty or stale way first, then a previous-epoch one; with every way current, one of them is
 * evicted, in rotation (stats.evicted). */
static Entry *victim(u32 key) {
    Entry *s = set_of(key), *prev = NULL;
    for (u32 i = 0; i < PGXP_WAYS; i++) {
        if (!s[i].epoch || epoch - s[i].epoch > 1u) return &s[i];
        if (s[i].epoch != epoch && !prev) prev = &s[i];
    }
    if (prev) return prev;
    stats.evicted++;
    return &s[stats.evicted % PGXP_WAYS];
}

void pgxp_clear(void) {
    memset(table, 0, sizeof table);
    memset(tris, 0, sizeof tris);
    memset(last_w, 0, sizeof last_w);
}

static Tri3 *tri_set(const u32 key[3]) {
    u32 h = ((key[0] * 0x9E3779B1u ^ key[1]) * 0x9E3779B1u ^ key[2]) * 0x9E3779B1u;
    return &tris[(h >> (32 - PGXP_SET_BITS)) * PGXP_WAYS];
}

static int depth_agrees(float a, float b) { return fabsf(a - b) <= a / DEPTH_TOL; }

/* One more projection (w = 0: refused): the last three in a row are a candidate face. */
static void tri_push(u32 key, float w) {
    Tri3 *s, *e = NULL;
    last_key[0] = last_key[1]; last_key[1] = last_key[2]; last_key[2] = key;
    last_w[0] = last_w[1]; last_w[1] = last_w[2]; last_w[2] = w;
    if (!(last_w[0] > 0.0f && last_w[1] > 0.0f && last_w[2] > 0.0f)) return;
    s = tri_set(last_key);
    for (u32 i = 0; i < PGXP_WAYS; i++) {
        if (s[i].epoch && !memcmp(s[i].key, last_key, sizeof last_key)) {
            e = &s[i];
            break;
        }
        if (!e || s[i].epoch < e->epoch) e = &s[i]; /* else the oldest way */
    }
    if (e->epoch == epoch && !memcmp(e->key, last_key, sizeof last_key)) {
        for (int k = 0; k < 3; k++)
            if (!depth_agrees(e->w[k], last_w[k])) e->w[0] = 0.0f;
        return;
    }
    memcpy(e->key, last_key, sizeof last_key);
    memcpy(e->w, last_w, sizeof last_w);
    e->epoch = epoch;
}

int pgxp_lookup_tri(const u32 key[3], float w[3]) {
    const Tri3 *e = tri_set(key);
    for (u32 i = 0; i < PGXP_WAYS; i++, e++) {
        if (e->epoch == 0 || epoch - e->epoch > 1u || memcmp(e->key, key, sizeof e->key)) continue;
        if (!(e->w[0] > 0.0f)) return 0;
        memcpy(w, e->w, sizeof e->w);
        return 1;
    }
    return 0;
}

void pgxp_enable(int on) {
    if (on) {
        const char *f = getenv("TOF_PGXP_FAULT");
        const char *a = getenv("TOF_PGXP_AUDIT"), *np = getenv("TOF_PGXP_NOPERSP");
        persp = !(np && !strcmp(np, "1"));
        if (!persp) fprintf(stderr, "pgxp: TEST ONLY perspective-correct UVs off (TOF_PGXP_NOPERSP)\n");
        fault_floor = fault_drop = fault_seam = 0;
        fault_seam_n = 0;
        if (f && f[0]) {
            if (!strcmp(f, "floor")) {
                fault_floor = 1;
                fprintf(stderr, "pgxp: TEST ONLY fault floor (stored positions are whole pixels)\n");
            } else if (!strcmp(f, "drop")) {
                fault_drop = 1;
                fprintf(stderr, "pgxp: TEST ONLY fault drop (nothing is stored)\n");
            } else if (!strcmp(f, "seam")) {
                fault_seam = 1;
                fprintf(stderr, "pgxp: TEST ONLY fault seam (every other lookup misses)\n");
            } else {
                fprintf(stderr, "pgxp: TOF_PGXP_FAULT=%s is not a known fault (floor, drop, seam)\n", f);
                exit(2);
            }
        }
        free(audit);
        audit = NULL;
        if (a && !strcmp(a, "1")) {
            audit = calloc(1u << AUDIT_BITS, sizeof *audit);
            if (!audit) {
                fprintf(stderr, "pgxp: TOF_PGXP_AUDIT: out of memory\n");
                exit(2);
            }
            fprintf(stderr, "pgxp: TEST ONLY audit on (seams between polygons sharing a vertex value)\n");
        }
        memset(&stats, 0, sizeof stats);
        pgxp_clear();
        epoch = 1;
    }
    pgxp_on = on ? 1 : 0;
}

void pgxp_frame(void) {
    if (++epoch == 0) { /* wrapped: old stamps could look current */
        pgxp_clear();
        epoch = 1;
    }
}

void pgxp_rtp(const s64 v[3], const u32 *c, int sf, int lm, u32 sxy, u32 sz) {
    s64 a[3];
    s64 mac1, mac2, lo = lm ? 0 : -0x8000;
    u32 h = c[26] & 0xFFFFu;
    double ir1, ir2, szr, sx, sy;
    s32 isx = (s16)(sxy & 0xFFFFu), isy = (s16)(sxy >> 16);
    Entry *e;
    for (int r = 0; r < 3; r++) { /* gte_mulmat with base 0 (RT) and TR, unshifted; the GTE already range-checked it */
        a[r] = (s64)(s32)c[5 + r] * 0x1000;
        for (int col = 0; col < 3; col++) {
            u32 k = (u32)(3 * r + col);
            a[r] += (s64)(s16)(c[k / 2] >> (16 * (k & 1))) * v[col];
        }
    }
    mac1 = sf ? a[0] >> 12 : a[0];
    mac2 = sf ? a[1] >> 12 : a[1];
    if (mac1 > 0x7FFF || mac1 < lo || mac2 > 0x7FFF || mac2 < lo || (a[2] >> 12) != (s64)sz || a[2] <= 0 ||
        sz > 0xFFFFu || h >= sz * 2u) {
        stats.sat++;
        tri_push(sxy, 0.0f);
        return;
    }
    ir1 = sf ? (double)a[0] / 4096.0 : (double)a[0];
    ir2 = sf ? (double)a[1] / 4096.0 : (double)a[1];
    szr = (double)a[2] / 4096.0;
    sx = (double)h * ir1 / szr * (rt_wide ? 0.75 : 1.0) + (double)(s32)c[24] / 65536.0;
    sy = (double)h * ir2 / szr + (double)(s32)c[25] / 65536.0;
    if (fabs(sx - (isx + 0.5)) > 1.0 || fabs(sy - (isy + 0.5)) > 1.0) {
        stats.disagree++;
        tri_push(sxy, 0.0f);
        return;
    }
    if (fault_drop) return;
    if (fault_floor) {
        sx = floor(sx);
        sy = floor(sy);
    }
    tri_push(sxy, (float)szr);
    e = find(sxy);
    stats.stored++;
    if (e && e->epoch == epoch) {
        /* Two vertices on the same whole pixel in one frame (or one vertex projected again). Every polygon that
         * carries this value must get the same answer or a seam opens, so differing positions make the key miss for
         * the rest of the frame; an identical re-projection keeps it. */
        if (e->x != (float)sx || e->y != (float)sy) {
            if (!e->ambiguous) stats.ambiguous++;
            e->ambiguous = 1;
        }
        if (e->w > 0.0f && fabsf(e->w - (float)szr) > e->w / DEPTH_TOL) e->w = 0.0f; /* depths disagree: no depth */
        return;
    }
    if (!e) e = victim(sxy);
    e->key = sxy;
    e->epoch = epoch;
    e->ambiguous = 0;
    e->x = (float)sx;
    e->y = (float)sy;
    e->w = (float)szr;
}

int pgxp_lookup(u32 key, float *x, float *y, float *w) {
    const Entry *e = set_of(key);
    u32 i = 0;
    *w = 0.0f;
    if (fault_seam && (++fault_seam_n & 1u)) {
        stats.misses++;
        return 0;
    }
    for (; i < PGXP_WAYS; i++, e++) {
        if (e->epoch == 0 || e->key != key || epoch - e->epoch > 1u) continue;
        if (e->ambiguous) { /* the position misses; a depth every store agreed on is still given */
            *w = e->w;
            if (e->w > 0.0f) stats.depth_only++;
            break;
        }
        *x = e->x;
        *y = e->y;
        *w = e->w;
        stats.hits++;
        return 1;
    }
    stats.misses++;
    return 0;
}

void pgxp_audit_use(u32 key, float x, float y) {
    Use *u;
    if (!audit) return;
    u = &audit[(key * 0x9E3779B1u) >> (32 - AUDIT_BITS)];
    if (u->epoch == epoch && u->key == key) {
        if (u->x != x || u->y != y) stats.conflicts++;
        return;
    }
    u->key = key;
    u->epoch = epoch;
    u->x = x;
    u->y = y;
    stats.audited++;
    { /* decoy: the same value moved by (+37, +23) pixels is never a projection of this vertex, so a hit there measures
       * how often a vertex the GTE did not project (2D) would match a stored value by chance */
        u32 dk = ((((key >> 16) + 23u) & 0xFFFFu) << 16) | ((key + 37u) & 0xFFFFu);
        const Entry *e = find(dk);
        if (e && epoch - e->epoch <= 1u && !e->ambiguous) stats.decoy_hits++;
    }
}

int pgxp_audit_on(void) { return audit != NULL; }

int pgxp_persp(void) { return persp; }

PgxpStats pgxp_stats(void) { return stats; }
