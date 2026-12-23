/* R3 contract: the rasteriser. Everything draws into gpu_vram (1024x512 x 16-bit, rtx.h) the way
 * the PS1 GPU does; nothing here touches SDL. gp0.c is the only caller of raster_*; poly.c and
 * rect.c are the only callers of pix_*.
 *
 * Coordinates passed to raster_* already include the E5 drawing offset; the drawing area (E3/E4)
 * and the E6 mask bits are read from gpu_state by the pixel pipeline. Colours are 24-bit
 * 0xBBGGRR as in GP0 command words. Owners: pixel.c = Track B, poly.c = C, rect.c = D. */
#ifndef TOF_RASTER_H
#define TOF_RASTER_H

#include "gp0.h"

enum {
    R_TEX = 1,      /* textured */
    R_GOURAUD = 2,  /* per-vertex colour */
    R_SEMI = 4,     /* semi-transparent command bit */
    R_RAW = 8,      /* raw texture (no modulation) */
    R_DITHER = 16   /* dither (E1 bit 9 and the command is one the hardware dithers) */
};

typedef struct RVert {
    s32 x, y;   /* VRAM coordinates, offset applied */
    u32 rgb;    /* 0xBBGGRR */
    u32 u, v;   /* texture coordinates 0..255 */
} RVert;

typedef struct RTex {
    u32 page_x, page_y; /* VRAM pixels */
    u32 depth;          /* 0 4-bit, 1 8-bit, 2 15-bit */
    u32 clut_x, clut_y; /* VRAM pixels (x = 16 * field) */
    u32 semi;           /* blend mode 0..3 for this primitive */
} RTex;

/* rect.c (Track D) */
void raster_fill(s32 x, s32 y, s32 w, s32 h, u32 rgb);        /* GP0 02: ignores area, offset, mask */
void raster_rect(const RVert *v, s32 w, s32 h, u32 flags, const RTex *t); /* GP0 60-7F, top-left v */
void raster_copy(s32 sx, s32 sy, s32 dx, s32 dy, s32 w, s32 h); /* GP0 80, honours E6 */
void raster_upload(s32 x, s32 y, s32 w, s32 h, const u16 *px); /* GP0 A0, honours E6 */

/* poly.c (Track C) */
void raster_poly(const RVert *v, int n, u32 flags, const RTex *t); /* GP0 20-3F, n = 3 or 4 */
void raster_line(const RVert *v, int n, u32 flags, const RTex *t); /* GP0 40-5F, n >= 2 (polyline); t: semi only */
/* One line segment's pixels in drawing order, before clipping; shared with hwr.c. */
typedef void (*LinePlot)(void *ctx, s32 x, s32 y, u32 rgb);
void line_walk(RVert a, RVert b, int gouraud, LinePlot plot, void *ctx);

/* pixel.c (Track B) */
u16 pix_texel(const RTex *t, u32 u, u32 v);   /* E2 window applied; returns the 16-bit texel (CLUT resolved) */
/* One pixel at VRAM (x, y): area clip, texel 0 transparency, modulation (unless R_RAW), semi
 * transparency (R_SEMI; for textures only when texel bit 15), dither (R_DITHER), mask check/set. */
void pix_plot(s32 x, s32 y, u32 rgb, u16 texel, u32 flags, const RTex *t);

#endif
