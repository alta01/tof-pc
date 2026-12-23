/* Polygons and lines (R3, Track C).
 *
 * Fill rule (psx-spx "GPU Render Polygon Commands": integer vertices, no subpixel precision;
 * a polygon is drawn from its top-left, the right and bottom edges are not part of it): pixel
 * (x, y) is sampled at its integer coordinate. With the triangle wound so that its cross
 * product is positive (swap two vertices otherwise), the edge function of a->b at p is
 *     E = (bx-ax)*(py-ay) - (by-ay)*(px-ax)
 * and p is covered when all three E > 0, or E == 0 on a top edge (dy == 0 and dx > 0: interior
 * below) or a left edge (dy < 0: interior to the right). So an axis-aligned rectangle covers
 * [x0, x1) x [y0, y1), and two triangles sharing an edge (opposite directions once wound) never
 * draw a pixel twice or miss one. A quad is the triangles v0-v1-v2 and v1-v2-v3 (psx-spx: "quads
 * are two triangles"). A triangle whose vertices are more than 1023 apart in x or 511 in y is
 * not drawn (psx-spx: "polygons with a distance between vertices larger than 1023 horizontally
 * or 511 vertically are not rendered"); a zero-area triangle draws nothing.
 *
 * Texture coordinates are interpolated affinely and exactly: with weights w_i = E of the edge
 * opposite vertex i (w0+w1+w2 = area2), u = floor((w0*u0 + w1*u1 + w2*u2) / area2), same for v.
 * Barycentric values of integer samples are exact, so a 1:1 axis-aligned quad hits exactly
 * texel (u0 + x - x0, v0 + y - y0). Lines: see raster_line below.
 *
 * Gouraud (R_GOURAUD): each channel is interpolated the same way as u/v, c = floor((w0*c0 + w1*c1 +
 * w2*c2) / area) per 8-bit channel (the weights are non-negative and sum to area, so c stays in
 * 0..255). PINNED ONLY: psx-spx gives no arithmetic for the hardware interpolation ("the brightness
 * between these points is automatically interpolated"), whose fixed-point plane step can differ by
 * one level from the exact barycentric value. A quad is the two triangles v0-v1-v2 and v1-v2-v3,
 * each interpolating from its own three vertex colours (as the hardware does). Dithering is the
 * pixel stage's (R_DITHER). */
#include "raster.h"

typedef long long i64;

static i64 floordiv(i64 a, i64 b) { /* b > 0 */
    i64 q = a / b;
    if (a % b < 0) q--;
    return q;
}

static i64 edge(const RVert *a, const RVert *b, i64 px, i64 py) {
    return (i64)(b->x - a->x) * (py - a->y) - (i64)(b->y - a->y) * (px - a->x);
}

/* Is a zero edge function ON the edge a->b a covered pixel (top or left edge)? */
static int owns(const RVert *a, const RVert *b) {
    i64 dx = (i64)b->x - a->x, dy = (i64)b->y - a->y;
    return dy < 0 || (dy == 0 && dx > 0);
}

static void tri(RVert a, RVert b, RVert c, u32 flags, const RTex *t) {
    i64 area = edge(&a, &b, c.x, c.y);
    if (area == 0) return;
    if (area < 0) {
        RVert tmp = b;
        b = c;
        c = tmp;
        area = -area;
    }
    s32 minx = a.x, maxx = a.x, miny = a.y, maxy = a.y;
    const RVert *vs[2] = {&b, &c};
    for (int i = 0; i < 2; i++) {
        if (vs[i]->x < minx) minx = vs[i]->x;
        if (vs[i]->x > maxx) maxx = vs[i]->x;
        if (vs[i]->y < miny) miny = vs[i]->y;
        if (vs[i]->y > maxy) maxy = vs[i]->y;
    }
    if ((i64)maxx - minx > 1023 || (i64)maxy - miny > 511) return;
    /* pre-clip to the drawing area (pix_plot clips too; this only saves work) */
    if (minx < gpu_state.clip_x0) minx = gpu_state.clip_x0;
    if (maxx > gpu_state.clip_x1) maxx = gpu_state.clip_x1;
    if (miny < gpu_state.clip_y0) miny = gpu_state.clip_y0;
    if (maxy > gpu_state.clip_y1) maxy = gpu_state.clip_y1;
    if (minx > maxx || miny > maxy) return;

    /* the edge opposite each vertex: w0 on b->c, w1 on c->a, w2 on a->b */
    int own0 = owns(&b, &c), own1 = owns(&c, &a), own2 = owns(&a, &b);
    i64 step0 = -((i64)c.y - b.y), step1 = -((i64)a.y - c.y), step2 = -((i64)b.y - a.y);
    for (s32 y = miny; y <= maxy; y++) {
        i64 w0 = edge(&b, &c, minx, y), w1 = edge(&c, &a, minx, y), w2 = edge(&a, &b, minx, y);
        for (s32 x = minx; x <= maxx; x++, w0 += step0, w1 += step1, w2 += step2) {
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if ((w0 == 0 && !own0) || (w1 == 0 && !own1) || (w2 == 0 && !own2)) continue;
            u16 texel = 0;
            if (flags & R_TEX) {
                u32 u = (u32)floordiv(w0 * a.u + w1 * b.u + w2 * c.u, area);
                u32 v = (u32)floordiv(w0 * a.v + w1 * b.v + w2 * c.v, area);
                texel = pix_texel(t, u, v);
            }
            u32 rgb = a.rgb;
            if (flags & R_GOURAUD) {
                rgb = 0;
                for (int sh = 0; sh < 24; sh += 8) {
                    i64 num = w0 * ((a.rgb >> sh) & 0xFF) + w1 * ((b.rgb >> sh) & 0xFF) + w2 * ((c.rgb >> sh) & 0xFF);
                    rgb |= (u32)floordiv(num, area) << sh;
                }
            }
            pix_plot(x, y, rgb, texel, flags, t);
        }
    }
}

void raster_poly(const RVert *v, int n, u32 flags, const RTex *t) {
    if (n != 3 && n != 4) rt_abort("poly: %d vertices (want 3 or 4)", n);
    /* flat colour is v[0].rgb whatever the other vertices carry */
    RVert w[4];
    for (int i = 0; i < n; i++) {
        w[i] = v[i];
        if (!(flags & R_GOURAUD)) w[i].rgb = v[0].rgb;
    }
    tri(w[0], w[1], w[2], flags, t);
    if (n == 4) tri(w[1], w[2], w[3], flags, t);
}

/* Lines (GP0 40-5F). First reached in R1a: the item pop-up after the Carona Inn hostess hands Rue
 * a milk draws flat, opaque, axis-aligned 0x40 lines and 0x48 polylines (2026-11-10).
 *
 * psx-spx ("GPU Render Line Commands"): both end points are drawn; a polyline is its segments
 * v0-v1, v1-v2, ... (a joint is plotted by both segments); a segment more than 1023 apart in x or
 * 511 in y is not drawn. Lines are never textured. Dithering and semi transparency are the pixel
 * stage's, as for polygons.
 *
 * The stepping is a DDA over k = max(|dx|, |dy|) steps with 32 fraction bits, the end points
 * swapped so that it runs left to right (and its colours with them), and each step rounded away
 * from zero (Mednafen's PS1 line setup, also DuckStation's). For an axis-aligned segment this is
 * exactly the pixels between the end points, inclusive, with no choice left to make; that case is
 * what tests/frame_oracle.py derives independently. PINNED ONLY: which pixels a diagonal segment
 * hits and the per-pixel gouraud colour (12 fraction bits per 8-bit channel) are not in psx-spx;
 * they follow those emulators and are covered by frame hashes, not by the oracle. */
static i64 line_step(i64 d, i64 k, int frac) { /* (d << frac) / k, rounded away from zero; k > 0 */
    i64 s = d * ((i64)1 << frac);
    if (s < 0) s -= k - 1;
    else if (s > 0) s += k - 1;
    return s / k;
}

static void segment(RVert a, RVert b, u32 flags, const RTex *t) {
    i64 dx = (i64)b.x - a.x, dy = (i64)b.y - a.y;
    i64 adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    i64 k = adx > ady ? adx : ady;
    if (adx >= 1024 || ady >= 512) return; /* "more than 1023 / 511 apart" */
    if (k && a.x >= b.x) { /* run left to right: swap the end points and their colours */
        RVert tmp = a;
        a = b;
        b = tmp;
        dx = -dx;
        dy = -dy;
    }
    const i64 half = (i64)1 << 31, chalf = (i64)1 << 11;
    i64 x = ((i64)a.x << 32) + half - 1024, y = ((i64)a.y << 32) + half - 1024;
    i64 sx = 0, sy = 0, c[3], sc[3] = {0, 0, 0};
    if (dy < 0) y -= 1024;
    for (int i = 0; i < 3; i++) c[i] = ((i64)((a.rgb >> (8 * i)) & 0xFFu) << 12) + chalf;
    if (k) {
        sx = line_step(dx, k, 32);
        sy = line_step(dy, k, 32);
        if (flags & R_GOURAUD)
            for (int i = 0; i < 3; i++)
                sc[i] = line_step((i64)((b.rgb >> (8 * i)) & 0xFFu) - (i64)((a.rgb >> (8 * i)) & 0xFFu), k, 12);
    }
    for (i64 i = 0; i <= k; i++) {
        u32 rgb = 0;
        for (int j = 0; j < 3; j++) rgb |= (u32)((c[j] >> 12) & 0xFF) << (8 * j);
        pix_plot((s32)(x >> 32), (s32)(y >> 32), rgb, 0, flags, t);
        x += sx;
        y += sy;
        for (int j = 0; j < 3; j++) c[j] += sc[j];
    }
}

void raster_line(const RVert *v, int n, u32 flags, const RTex *t) {
    if (n < 2) rt_abort("poly: line with %d vertices (want 2 or more)", n);
    for (int i = 0; i + 1 < n; i++) segment(v[i], v[i + 1], flags & ~(u32)R_TEX, t);
}
