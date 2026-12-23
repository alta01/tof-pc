/* Display-only PGXP (plan 007 item 3b.1, ENHANCEMENTS E4). SDL-free.
 *
 * The GTE rounds each projected vertex to a whole pixel (SXY), which makes 3D geometry wobble as the camera moves.
 * When pgxp_on, every RTPS/RTPT pass (cpu.c gte_rtp) also computes the vertex's screen position from the unrounded
 * products and stores it here, keyed by the packed SXY value it pushed. The GP0 stream later carries that same value
 * (stored by swc2, sometimes through a register); the recorder (gpucmd.c) looks each polygon vertex up and the
 * hardware renderer draws with the sub-pixel position.
 *
 * Nothing here is guest-visible: GTE registers, FLAG and the software GPU are untouched (plan 007 invariants I1, I4).
 * A missing, stale, saturated or disagreeing entry falls back to the integer vertex.
 *
 * Precise position (psx-spx RTPS/RTPT, without the roundings): A = TR*1000h + RT*V per row (s64, exact), so
 *   IR1..2 = A1..2 / 1000h^sf, SZ = A3 / 1000h, SX = H * IR1 / SZ + OFX / 10000h (and SY with OFY), w = SZ.
 * No entry when the hardware clamped anything this formula assumes unclamped (IR1/IR2 per lm, SZ outside 0..FFFFh,
 * the H >= 2*SZ division overflow) or when the result is not within 1 pixel of the hardware's own pixel
 * (|SXr - (SX + 0.5)| > 1): a disagreeing value would leave a crack beside an integer neighbour.
 *
 * Entries carry the epoch (pgxp_frame increments it once per video frame that recorded polygons); a lookup accepts the
 * current and the previous epoch, so a frame's draws see the projections made for it, never a stale one from long ago.
 *
 * Seams: every polygon that carries a vertex value must draw it at the same position, or a gap opens along the shared
 * edge. So the recorder decides per vertex (a hit uses the stored position, a miss the integer one, for every polygon
 * alike), and a value stored twice in one epoch with different positions (two vertices on one whole pixel) becomes
 * ambiguous: its position misses for the rest of the epoch. Its depth is still given while every store agreed on it
 * (within 1/64), so the triangles of a dense mesh keep perspective-correct UVs.
 *
 * Steadiness: a textured triangle is drawn perspective-correct only when all three vertices have a depth, else affine.
 * Anything that makes a vertex hit in one frame and miss in the next flips its triangles between the two mappings, and
 * the texture visibly swings (playtest 2026-12-16). So the table is set-associative (a live value is not evicted by
 * another one on the same slot) and the epoch advances only on frames that recorded polygons (gpucmd.c), not on every
 * VSync: an extra VSync between the projections and the draws no longer makes the whole frame miss.
 *
 * TEST ONLY: env TOF_PGXP_FAULT=floor stores floor(SXr), floor(SYr) (the integer picture again, so the smoothness
 * check must fail); =drop stores nothing; =seam makes every other lookup miss (a value then gets two positions in one
 * frame, which the audit must count). Read by pgxp_enable(1); any other value is refused (exit 2). */
#ifndef TOF_PGXP_H
#define TOF_PGXP_H

#include "rt.h"

extern int pgxp_on;                     /* 1 while enabled; cpu.c tests this */

void pgxp_enable(int on);               /* clears the table and the counters */
void pgxp_frame(void);                  /* once per video frame that recorded polygons (gpucmd_frame_end) */
void pgxp_clear(void);                  /* drop every entry (a save-state load replaced the world) */

/* cpu.c gte_rtp, after the SXY push: v = the source vertex V<n>, c = the GTE control registers, sf/lm from the
 * command, sxy = the pushed SXY2 value, sz = the pushed SZ3 value. */
void pgxp_rtp(const s64 v[3], const u32 *c, int sf, int lm, u32 sxy, u32 sz);

/* The precise position for the raw GP0 vertex value key ((y << 16) | (x & FFFFh), before the E5 offset);
 * 1 on a hit (x, y in pixels, w = SZ), 0 to use the integer vertex. On 0, *w is the depth of an ambiguous value whose
 * stores agreed on one (x, y untouched), else 0. */
int pgxp_lookup(u32 key, float *x, float *y, float *w);

/* The depths of the triangle whose raw vertex values are key[0..2], from three projections made in a row in this order
 * (the game projects a face's corners together: RTPT, then RTPS for a quad's fourth, so its triangles 0-1-2 and 1-2-3
 * are both such runs). 1 when known. It settles a value several vertices share: which of them this face has. Depths
 * only: a position must not depend on the polygon (seams). 0 when no such run was projected, or two with different
 * depths. */
int pgxp_lookup_tri(const u32 key[3], float w[3]);

typedef struct PgxpStats {
    unsigned long long stored, sat, disagree, ambiguous, hits, misses; /* stored: every store, re-stores included */
    unsigned long long evicted;            /* stores that pushed out a value of the current epoch (a full set) */
    unsigned long long depth_only;         /* misses that still gave a depth (an ambiguous value, depths agreeing) */
    unsigned long long audited, conflicts; /* TOF_PGXP_AUDIT: vertex values drawn; second uses at another position */
    unsigned long long decoy_hits;         /* TOF_PGXP_AUDIT: shifted values that would hit (chance matches) */
} PgxpStats;
PgxpStats pgxp_stats(void);

/* TEST ONLY (TOF_PGXP_AUDIT=1): the recorder reports each vertex value it drew and where (gpucmd.c); a value drawn at two
 * positions in one epoch is a seam and counts as a conflict. */
void pgxp_audit_use(u32 key, float x, float y);

/* 1 when textured PGXP polygons interpolate u, v perspective-correctly (by 1/w, w = SZ); TOF_PGXP_NOPERSP=1 (TEST ONLY)
 * keeps them affine, the stage A picture. */
int pgxp_persp(void);
int pgxp_audit_on(void);

#endif
